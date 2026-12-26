#include "machine.h"
#include <algorithm>
#include <cstring>

namespace ef::script {
// Resolve bracketed pipeline operands at execution time. Pool indices
// retain their own allocation, wrapping and expiration rules.
Id Machine::indexed_slot(Id id,Id index) {
    if (!index) return id;
    const auto &family=program.symbols[id];
    if (family.kind!=Name::SlotArray) return id;
    auto value=eval(index);
    if (!(value>=0 && value<family.slot)) return none;
    return program.element(id,unsigned(value));
}

View &Machine::view(Id id,Id index,Access access) {
    const bool assign=access!=Access::Read;
    id=target(id);
    auto &symbol=program.symbols[id];
    if (!id) return symbol.resource;
    switch (symbol.kind) {
    case Name::Palette:
        if (assign || !input || !palette) throw Fault{"missing native palette"};
        return palette;
    case Name::PoseConfig:
        if (assign || !input || !palette) throw Fault{"missing native instance"};
        return skeleton_config();
    case Name::Material:
        if (assign || !input) throw Fault{"invalid material read"};
        if (!native) native.emplace();
        return native->texture(SV(symbol.name).substr(materialPrefix.size()));
    default: break;
    }
    if (index) {
        auto resolved=indexed_slot(id,index);
        if (resolved!=id) return view(resolved,0,access);
        return pool_item(id,pool_index(id,eval(index),assign));
    }
    View *result=nullptr;
    const size_t i=symbol.slot;
    switch (symbol.kind) {
    case Name::Resource:
        if (!symbol.assigned) init_view(id);
        return symbol.resource;
    case Name::This:
        if (!checkedTexture.id) return symbol.resource;
        if (checkedTexture.element) return pool_item(checkedTexture.id,*checkedTexture.element);
        return view(checkedTexture.id,0,access);
    case Name::ComputeViews: computeTouched=true;return cs.inputs[i];
    case Name::ComputeOutputs: computeTouched=true;return cs.uav[i];
    case Name::ComputeConstants: computeTouched=true;return cs.cb[i];
    case Name::ComputeOther: computeTouched=true;return symbol.resource;
    case Name::Indices: result=&slots.ib;break;
    case Name::Vertices: result=&slots.vb[i];break;
    case Name::VertexConstants: result=&slots.vsCB[i];break;
    case Name::PixelConstants: result=&slots.psCB[i];break;
    case Name::VertexViews: result=&slots.vs[i];break;
    case Name::PixelViews: result=&slots.ps[i];break;
    case Name::Output: case Name::Depth: result=&targets[i];break;
    default: return symbol.resource;
    }
    // A whole-slot assignment overwrites the old game view immediately.
    // Region writes and reads still need the currently bound resource.
    if (access!=Access::Replace && result->original==-1 && !result->data) {
        if (input && input->resolve) *result=input->resolve(symbol.name);
        if (!*result) result->original=-2;
    }
    return *result;
}
View Machine::original_view(const Address &a) {
    auto v=view(a.name,a.index);
    if (v.data && v.data->image)
        for (const auto &copy:imageCopies) if (copy.missing && copy.target==v.data) return {};
    return v;
}

bool Machine::select_region(View &v,const Address &a,bool copying) {
    if (!a.offset || !v || (v.data && v.data->image)) return true;
    const auto offset=eval(a.offset),count=eval(a.length);
    if (!(offset>=0 && offset<4294967296.f && count>=1 && count<=4294967296.f)) return false;
    const auto pos=size_t(offset),size=size_t(count);
    const auto available=v.size();
    if (!size || pos<v.offset || pos-v.offset>=available) return false;
    const auto length=std::min<size_t>(size,available-(pos-v.offset));
    if (copying && v.data && v.data->structured && v.data->stride &&
        (pos%v.data->stride || length%v.data->stride)) return false;
    v.length=length;
    v.offset=pos;
    return true;
}

View Machine::source(const Address &a) {
    auto v=original_view(a);
    return select_region(v,a,false)?v:View{};
}

void Machine::bind(const Transfer &transfer) {
    if (transfer.to.last) return bind_range(transfer);
    // Native command lists clear their temporary resources after each
    // part. Skip resolving a null source, but keep first-use initialization
    // and aliases on the normal path, and journal the clear for rollback.
    const auto &to=transfer.to;
    if (!transfer.from.name && !to.index && !to.offset) {
        auto &s=program.symbols[to.name];
        if (s.kind==Name::Resource && s.assigned && !s.alias) {
            if (!transfer.unlessNull) assign_binding(to.name,s.resource,View{nullptr,0,0,-2});
            return;
        }
    }
    auto value=original_view(transfer.from);
    const bool copying=transfer.copy || transfer.description;
    if (!select_region(value,transfer.from,copying)) {
        // An invalid buffer copy leaves the previous destination intact.
        // This differs from explicitly clearing a binding with a null source.
        if (copying) return;
        value={};
    }
    // A direct REF to a geometry slot replaces the entire binding. These
    // slots have no declaration or saved symbol state. Preserve the slow
    // path for missing geometry, limits, aliases and partial assignments.
    if (!copying && value && !to.index && !to.offset && program.copyLimits.empty()) {
        const auto &s=program.symbols[to.name];
        if (!s.alias) {
            if (s.kind==Name::Vertices) {slots.vb[s.slot]=std::move(value);return;}
            if (s.kind==Name::Indices) {slots.ib=std::move(value);return;}
        }
    }
    assign(transfer,std::move(value));
}

std::span<const unsigned char> Machine::record_bytes(View window,size_t record) {
    const auto size=window.size();
    if (record>=size/InstanceWindow::size) return {};
    window.offset+=record*InstanceWindow::size;
    window.length=InstanceWindow::size;
    return instance.read(window);
}

View Machine::copy_input(const View &v) {
    if (!out || !v.data || !v.data->mapped) return v.copy();
    if (v.size()==InstanceWindow::size) {
        const auto bytes=instance.read(v);
        if (bytes.empty()) return {};
        return v.copy(std::make_shared<Bytes>(bytes.begin(),bytes.end()));
    }
    if (v.size()<FrameStreams::minimum) return v.copy();
    VertexTimer timer{program.stats};
    auto shared=streams.copy(v,frameNo,program.stats);
    return shared?shared:v.copy();
}

void Machine::assign(const Transfer &transfer,View value,std::optional<int> element) {
    auto to=transfer.to;
    if (!value && transfer.unlessNull) return;
    if (checkedTexture.id && program.symbols[to.name].kind==Name::This) {
        to.name=checkedTexture.id;
        if (checkedTexture.element) element=write_element(to.name,*checkedTexture.element,false);
    }
    // Resource assignments share the destination's budget across commands.
    // Clearing a binding or skipping a missing source never consumes a copy.
    if (value && !program.copyLimits.empty()) {
        auto limit=program.copyLimits.find(target(to.name));
        if (limit!=program.copyLimits.end() && !limit->second.acquire(frameNo)) return;
    }
    if (transfer.description && value.data) {
        auto d=std::make_shared<Data>();
        auto &src=*value.data;
        src.dimensions();
        d->width=src.width;d->height=src.height;d->image=src.image;
        d->stride=src.stride;d->sourceStride=src.sourceStride?src.sourceStride:src.stride;
        d->structured=src.structured;
        d->format=src.format;d->mips=src.mips;d->layers=src.layers;
        auto decl=program.declarations.find(target(to.name));
        if (decl!=program.declarations.end()) {
            if (d->image) texture_desc(*d,decl->second);
            if (decl->second.structured || !decl->second.fmt.empty()) d->structured=decl->second.structured;
            if (!decl->second.fmt.empty()) d->format=decl->second.fmt;
            if (decl->second.stride) d->stride=positive(eval(decl->second.stride));
        }
        if (!d->image) {
            auto size=value.size();
            if (!size || size>256ull*1024*1024) throw Fault{"copy_desc bounds"};
            d->bytes=std::make_shared<Bytes>(size);
            d->zeroFrom=0;
        }
        if (out && d->image && src.gamePixels) imageCopies.push_back({value.data,d});
        value=View{std::move(d)};
    }
    if (!value && transfer.from.name && (program.symbols[to.name].kind==Name::Indices ||
        program.symbols[to.name].name.starts_with("vb")) && program.symbols[transfer.from.name].kind==Name::Resource &&
        !program.declarations.contains(transfer.from.name)) throw Fault{"unknown geometry resource"};
    View &dst=element?pool_item(to.name,*element):view(to.name,to.index,to.offset?Access::Update:Access::Replace);
    if (&dst==&program.symbols[none].resource) return;
    // REF aliases storage, but each declared resource may have its
    // own interpretation of those bytes, including a sampled sRGB view
    // or a differently formatted texel buffer over the same window.
    if (value.data && (value.data->image || (!transfer.copy && (value.data->texelViewSerial ||
        program.symbols[to.name].kind==Name::Resource || program.symbols[to.name].name.starts_with("pool"))))) {
        auto it=program.declarations.find(target(to.name));
        if (it!=program.declarations.end() && it->second.viewFormat)
            value.viewFormat=it->second.viewFormat;
    }
    if (transfer.copy && value) {
        value=copy_input(value);
        if (!value) throw Fault{"unreadable copy"};
        auto it=program.declarations.find(target(to.name));
        if (it!=program.declarations.end()) {
            if (it->second.structured || !it->second.fmt.empty()) value.data->structured=it->second.structured;
            if (!it->second.fmt.empty()) value.data->format=it->second.fmt;
            if (it->second.stride) value.data->stride=positive(eval(it->second.stride));
        }
    }
    if (to.offset) {
        size_t start=positive(eval(to.offset)), count=positive(eval(to.length));
        const auto src=value.read();
        if (!dst.data || dst.data->mapped || start>dst.size() || count>dst.size()-start || count>src.size()) throw Fault{"copy range"};
        auto bytes=dst.write();
        if (bytes.size()<start+count) throw Fault{"copy destination"};
        memmove(bytes.data()+start,src.data(),count);
    } else {
        if (!value) value.original=-2;
        if (element || to.index) dst=std::move(value);
        else assign_binding(to.name,dst,std::move(value));
    }
}
void Machine::assign_binding(Id id,View &dst,View value) {
    if (out) {
        auto &s=program.symbols[target(id)];
        if (&s.resource==&dst && !s.savedBinding) {
            savedBindings.push_back({&s,std::move(dst),s.assigned});
            s.savedBinding=true;
        }
    }
    dst=std::move(value);
    if (auto &named=program.symbols[id];named.kind==Name::Resource) named.assigned=true;
}
} // namespace ef::script
