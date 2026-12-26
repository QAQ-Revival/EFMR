#include "machine.h"
#include "script/functions.h"
#include "shader_query.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <random>

namespace ef::script {
// A resource in an expression reads as its filter index. The convention
// reserves negative zero for an unbound slot.
float Machine::read_filter(Id id) {
    auto &v=view(id);
    if (!v) return -0.f;
    if (v.data && v.data->filterLookup) {
        v.filter=v.data->filterLookup();
        v.data->filterLookup={};
    }
    if (input && v.data && !v.data->image && !program.bufferRules.empty())
        return program.buffer_filter(*v.data,input->arguments(),v.filter);
    return v.filter;
}

float Machine::read(Id id) {
    auto &s=program.symbols[id];
    switch (s.kind) {
    case Name::Scalar: return s.passId?pose_pass():s.val;
    case Name::Parameter: return cs.params[s.slot];
    case Name::DrawNumber: return float(serial);
    case Name::FrameNumber: return float(frameNo);
    case Name::DrawType: case Name::SourceDrawType:
        if (!input) return 0;
        return (input->vertices?3.f:4.f)+(s.kind==Name::SourceDrawType && input->indirect?2.f:0.f);
    case Name::VertexCount: return input?float(input->vertices):0;
    case Name::IndexCount: return input?float(input->count):0;
    case Name::FirstIndex: return input?float(input->first):0;
    case Name::FirstVertex: return input?float(input->base):0;
    case Name::InstanceCount: return input?float(input->instances):0;
    case Name::FirstInstance: return input?float(input->start):0;
    default: break;
    }
    if (names_view(s.kind)) return read_filter(id);
    const auto &n=s.name;
    // Numeric equality still treats both zeros as equal.
    if (n.empty() || n=="null") return -0.0f;
    if (n=="false" || n=="iniparams") return 0;
    if (n.starts_with("skeleton.")) {
        if (n=="skeleton.pass_id") return pose_pass();
        if (n=="skeleton.slot" && input && poseSlot) return float(*poseSlot);
        if (input && poseLayout && n=="skeleton.slot") return -1.f;
        if (pose_field(n)) return pose_status(n);
        if (!input || !palette) throw Fault{"missing native pose"};
        if (n=="skeleton.current") return float(pose.currentRow);
        if (n=="skeleton.history") return float(pose.historyRow);
        if (n=="skeleton.lod") return float(pose.lod);
        throw Fault{"expected native pose value"};
    }
    if (n.starts_with(materialPrefix)) {
        const auto field=SV(n).substr(materialPrefix.size());
        if (input && input->single && field=="shadow") return 1;
        if (field=="main" || field=="shadow")
            return input && input->materials[0]>=0 && input->outputs==(field=="main"?3u:31u);
        if (field.starts_with(activePrefix)) {
            const auto index=applied_index(field.substr(activePrefix.size()));
            if (index>=0) return native?native->controls[index]:0.f;
        }
        if (const auto index=parameter_index(field);index>=0)
            return native?native->parameters[index]:colorDefaults[index];
        return native && native->texture(field).data?0.f:-0.f;
    }
    if (n=="true") return 1;
    if (n=="vs" || n=="ps") {
        if (!input) return -0.f;
        const auto vertex=n=="vs";
        if (auto *hooks=input->overrides) {
            const auto &value=vertex?hooks->vertex:hooks->pixel;
            if (value) return *value;
        }
        const auto &stage=vertex?input->vertex:input->pixel;
        const auto filter=vertex?input->vertexFilter:input->pixelFilter;
        if (stage.filterSet || filter!=-1.f) return filter;
        return stage.bound?0.f:-0.f;
    }
    if (int i=n=="od"?8:slot(n,"o",8);i>=0) {
        if ((input && input->redirect) || (drawing && drawing->graphics &&
            (drawing->graphics->redirected || drawing->graphics->target.secondaryMask))) {
            if (targets[i]) return 0.f;
            if (targets[i].original==-2) return -0.f;
        }
        return input && (i==8?input->depth:bool(input->outputs&(1u<<i)))?0.f:-0.f;
    }
    if (n.starts_with("dxgi_format_")) return float(format_code(SV(n).substr(12)));
    if (n=="time") return frame.time;
    if (n=="effective_dpi") return frame.dpi;
    if ((n=="rt_width" || n=="rt_height") && drawing && drawing->graphics &&
        drawing->graphics->target.viewport && targets[0].data) {
        if (n=="rt_width") return float(targets[0].data->width);
        if (n=="rt_height") return float(targets[0].data->height);
    }
    if (n=="rt_width" && input && input->targetWidth) return float(input->targetWidth);
    if (n=="rt_height" && input && input->targetHeight) return float(input->targetHeight);
    if (n=="res_width" || n=="window_width" || n=="rt_width") return float(input?input->width:frame.width);
    if (n=="res_height" || n=="window_height" || n=="rt_height") return float(input?input->height:frame.height);
    if (n=="cursor_x") return frame.cursorX;
    if (n=="cursor_y") return frame.cursorY;
    if (n=="cursor_window_x" || n=="cursor_screen_x") return frame.cursorX*frame.width;
    if (n=="cursor_window_y" || n=="cursor_screen_y") return frame.cursorY*frame.height;
    if (n.starts_with("vb") || n.starts_with("ps-") || n.starts_with("vs-") || n.starts_with("cs-") || n.starts_with("gs-t"))
        return read_filter(id);
    if (n=="nan") return NAN;
    if (n=="inf") return INFINITY;
    throw Fault{"unknown operand "+n.substr(0,48)};
}
void Machine::set(Id id,float value) {
    if (menuTransaction && !std::isfinite(value)) throw Fault{"invalid menu value"};
    auto &s=program.symbols[id];
    if (s.passId) return;
    if (s.kind==Name::Parameter) {
        const auto k=s.slot;
        if (std::bit_cast<u32>(cs.params[k])==std::bit_cast<u32>(value)) return;
        if (out && !paramsSaved) {savedParams=cs.params;paramsSaved=true;}
        cs.params[k]=value;
    }
    else {
        if (std::bit_cast<u32>(s.val)==std::bit_cast<u32>(value)) return;
        remember_value(id);
        if (s.persist && loadedValues && s.val!=value) changedValues.insert(id);
        s.val=value;
    }
}

float Machine::query(const Expr &e) {
    auto &n=program.symbols[e.a].name;
    auto &a=program.args[e.c];
    auto arg=[&](int k){return eval(a[k]);};
    if (e.op==Code::Func) {
        const float v=arg(0);
        using enum Function;
        switch (Function(e.b)) {
        case Pose:
            if (!a[0] || a[1] || v!=std::trunc(v)) throw Fault{"expected one component index"};
            return pose_status(n,positive(v));
        case Min: return std::min(v,arg(1));
        case Max: return std::max(v,arg(1));
        case Clamp: return std::max(arg(1),std::min(v,arg(2)));
        case CountBits: return float(std::popcount(u32(integer(v))));
        case Sin: return std::sin(v);
        case Cos: return std::cos(v);
        case Tan: return std::tan(v);
        case Asin: return std::asin(v);
        case Acos: return std::acos(v);
        case Atan: return std::atan(v);
        case Abs: return std::fabs(v);
        case Sign: return float((v>0)-(v<0));
        case Ceil: return std::ceil(v);
        case Floor: return std::floor(v);
        case Trunc: return std::trunc(v);
        case Round: return std::round(v);
        case Frac: return v-std::floor(v);
        case Sqrt: return std::sqrt(v);
        case Rsqrt: return 1.f/std::sqrt(v);
        case Exp: return std::exp(v);
        case Exp2: return std::exp2(v);
        case Log: return std::log(v);
        case Log2: return std::log2(v);
        case Saturate: return std::max(0.f,std::min(v,1.f));
        case Random: {
            if (v==0.f) return 0.f;
            static thread_local std::minstd_rand generator{
                u32(std::chrono::steady_clock::now().time_since_epoch().count())};
            return v*(float(generator()&0xffffffu)/16777216.f);
        }
        case Unknown: break;
        }
        throw Fault{"function "+n};
    }
    auto &method=program.symbols[e.b].name;
    if (n=="vs" || n=="ps") return shader_query(*this,n,method,a[0]);
    if (method=="index" || (method=="size" && !e.value && n.starts_with("pool"))) {
        const bool current=program.symbols[e.a].kind==Name::This && checkedTexture.id;
        if (current && checkedTexture.element) return float(*checkedTexture.element);
        const auto id=target(current?checkedTexture.id:e.a);
        if (program.symbols[id].kind==Name::Resource) return -2.f;
        if (!program.symbols[id].name.starts_with("pool")) return -3.f;
        if (!e.value) return program.pools.contains(id)?float(pool_state(id).capacity):-1.f;
        return float(pool_index(id,eval(Id(e.value))));
    }
    if (method=="array") {
        // An explicit declaration belongs to the named resource. A slot
        // referring to it still sees the actual allocation's layer count.
        const auto decl=program.declarations.find(target(e.a));
        if (decl!=program.declarations.end() && decl->second.array) {
            const auto &count=program.exprs[decl->second.array];
            if (count.op==Code::Num && count.value==std::trunc(count.value))
                return float(positive(count.value));
        }
    }
    auto &v=view(e.a,Id(e.value));
    // The command-list property API distinguishes missing resources,
    // unknown metadata and requests for the wrong kind of resource.
    constexpr float unknown=-1,missing=-2,notBuffer=-3,notTexture=-4;
    const bool constant=n.starts_with("vs-cb") || n.starts_with("ps-cb") || n.starts_with("cs-cb");
    if (method=="size") {
        if (!v.data) return missing;
        if (v.data->image) return notBuffer;
        if (v.length) return float(v.length);
        const auto bytes=v.data->buffer_size();
        return bytes>v.offset?float(bytes-v.offset):unknown;
    }
    if (method=="stride") {
        if (constant) return 16;
        if (!v.data) return missing;
        if (v.data->image) return notBuffer;
        return v.data->stride?float(v.data->stride):unknown;
    }
    if (method=="sourcestride") return v.data?float(v.data->sourceStride?v.data->sourceStride:v.data->stride):-1.f;
    if (method=="array") {
        if (!v.data) return missing;
        if (!v.data->image || v.data->layers==Data::noArray) return notTexture;
        if (!v.data->layers) v.data->dimensions();
        return v.data->layers?float(v.data->layers):unknown;
    }
    if (method=="mips" || method=="width" || method=="height") {
        if (!v.data) return missing;
        if (!v.data->image) return notTexture;
        v.data->dimensions();
        const auto size=method=="width"?v.data->width:method=="height"?v.data->height:v.data->mips;
        return size?float(size):unknown;
    }
    if (method=="offset" || method=="hashregion") {
        // Both properties include the draw's first element. Keep byte
        // offsets integral even for buffers larger than 16 MiB.
        if (!v.data) return missing;
        if (v.data->image) return notBuffer;
        int64_t start{};
        if (input) {
            if (n=="ib") start=int64_t(input->first)*(method=="offset"?v.data->stride:v.index_width());
            if (n=="vb" || slot(n,"vb",16)>=0) start=int64_t(input->base)*v.data->stride;
        }
        if (method=="offset") return constant || n=="ib" || n.starts_with("vb")?
            float(int64_t(v.offset)+start):unknown;
        if (!a[0] || !a[1] || a[2]) throw Fault{"expected hashregion(offset, size)"};
        const auto offset=arg(0),size=arg(1);
        if (!(offset>=0 && offset<4294967296.f && size>=1 && size<4294967296.f)) return unknown;
        start+=int64_t(offset);
        if (start<0) return unknown;
        const auto bytes=v.read();
        if (size_t(start)>=bytes.size()) return unknown;
        const auto region=bytes.subspan(size_t(start),std::min(size_t(size),bytes.size()-size_t(start)));
        u32 hash=v.data->mapped?mapped_crc(region.data(),region.size()):crc32c(region.data(),region.size());
        if (!hash) return unknown;
        // XXMI's 30-bit float identifier reserves exponent zero.
        hash=(hash^(hash>>16))*0x85ebca6bu;
        hash^=hash>>13;
        return std::bit_cast<float>((hash&0x3fffffffu)+0x00800000u);
    }
    if (method=="format") {
        if (!v.data) {
            auto it=program.declarations.find(target(e.a));
            return it!=program.declarations.end() && it->second.viewFormat?float(it->second.viewFormat):missing;
        }
        if (v.viewFormat) return float(v.viewFormat);
        if (v.data->format.empty()) v.data->dimensions();
        const auto format=v.data->format.starts_with("dxgi")?number(SV(v.data->format).substr(4),0):format_code(v.data->format);
        return format?float(format):unknown;
    }
    if (method=="spatialhash") {
        const float scale=arg(3);
        std::array<int,3> cell{};
        if (!(scale>0)) throw Fault{"spatial scale"};
        std::array<size_t,3> at;
        for (int i=0;i<3;++i) at[i]=positive(arg(i))*4ull;
        auto region=v;
        const auto base=at[0]/InstanceWindow::size*InstanceWindow::size;
        if (input && v.data && v.data->mapped && base+InstanceWindow::size<=v.size() &&
            std::all_of(at.begin(),at.end(),[&](size_t p){return p>=base && p<base+InstanceWindow::size;})) {
            region.offset+=base;
            region.length=InstanceWindow::size;
            for (auto &pos:at) pos-=base;
        }
        auto bytes=input?instance.read(region):region.read();
        for (int i=0;i<3;++i) {
            const auto pos=at[i];
            if (pos+4>bytes.size()) throw Fault{"missing instance constants"};
            float coord;
            memcpy(&coord,bytes.data()+pos,4);
            cell[i]=integer(std::floor(coord/scale));
        }
        const auto key=((u32(cell[0])&4095)<<20)|((u32(cell[1])&255)<<12)|(u32(cell[2])&4095);
        return std::bit_cast<float>(key);
    }
    throw Fault{"query "+method};
}

// Outfit conditions repeatedly compare a live variable with a literal.
// Keep the symbol ID and literal together, without caching the result.
void Machine::specialize_comparisons() {
    for (auto &e:program.exprs) {
        Code op;
        switch (e.op) {
        case Code::Eq: op=Code::ScalarEq; break;
        case Code::Ne: op=Code::ScalarNe; break;
        case Code::Lt: op=Code::ScalarLt; break;
        case Code::Le: op=Code::ScalarLe; break;
        case Code::Gt: op=Code::ScalarGt; break;
        case Code::Ge: op=Code::ScalarGe; break;
        default: continue;
        }
        const auto &left=program.exprs[e.a],&right=program.exprs[e.b];
        if (left.op==Code::Scalar && right.op==Code::Num)
            e={op,left.a,0,0,right.value};
    }
}

float Machine::evaluate(const Expr &e) {
    switch(e.op) {
    case Code::Num: return e.value;
    case Code::Scalar: return program.symbols[e.a].val;
    case Code::ScalarEq: return program.symbols[e.a].val==e.value;
    case Code::ScalarNe: return program.symbols[e.a].val!=e.value;
    case Code::ScalarLt: return program.symbols[e.a].val<e.value;
    case Code::ScalarLe: return program.symbols[e.a].val<=e.value;
    case Code::ScalarGt: return program.symbols[e.a].val>e.value;
    case Code::ScalarGe: return program.symbols[e.a].val>=e.value;
    case Code::And: return eval(e.a) && eval(e.b);
    case Code::Or: return eval(e.a) || eval(e.b);
    case Code::Value: return read(e.a);
    case Code::Identity: {
        if (program.symbols[e.a].kind==Name::CommandList) return target(e.a)!=e.a || (program.lists.contains(e.a) && !program.lists.at(e.a).code.empty());
        if (!e.b && program.symbols[e.a].name.starts_with("pool")) {
            const auto id=target(e.a);
            // Use a disjoint range from the two resource ID ranges below.
            return program.pools.contains(id)?std::bit_cast<float>(0x40800000u+id):0.f;
        }
        auto &v=view(e.a,e.b);
        if (!v.data) return bool(v);
        // REF shares an identity. COPY gets a new one even when its bytes
        // are shared. Encode 30 bits as a positive, normal float for INIs.
        // Some scripts form cache keys from log2(@Resource). Permute the
        // low 29 bits so neighbouring IDs stay distinct after rounding.
        if (!v.data->identity) v.data->identity=(((nextResource++%0x1fffffffu)+1)*0x9e3779b1u)&0x1fffffffu;
        return std::bit_cast<float>(0x00800000u+v.data->identity);
    }
    case Code::Query: case Code::Func: return query(e);
    case Code::Index: {
        if (auto resolved=indexed_slot(e.a,e.b);resolved!=e.a) return read(resolved);
        Id pool=target(e.a); int i=pool_index(pool,eval(e.b));
        auto &p=program.pools[pool];
        auto it=p.values.find(i);
        return it==p.values.end()?p.initial:it->second;
    }
    default: break;
    }
    const auto x=eval(e.a);
    if (e.op==Code::Not) return !x;
    if (e.op==Code::Neg) return -x;
    if (e.op==Code::Inv) return float(~integer(x));
    const auto y=eval(e.b);
    switch(e.op) {
    case Code::Add: return x+y;
    case Code::Sub: return x-y;
    case Code::Mul: return x*y;
    case Code::Div: return x/y;
    case Code::FloorDiv: return std::floor(x/y);
    case Code::Rem: return std::fmod(x,y);
    case Code::Pow: return std::pow(x,y);
    case Code::Eq: return x==y;
    case Code::Ne: return x!=y;
    case Code::Identical: return std::bit_cast<u32>(x)==std::bit_cast<u32>(y);
    case Code::Different: return std::bit_cast<u32>(x)!=std::bit_cast<u32>(y);
    case Code::Le: return x<=y;
    case Code::Lt: return x<y;
    case Code::Ge: return x>=y;
    case Code::Gt: return x>y;
    case Code::Bor: return float(integer(x)|integer(y));
    case Code::Band: return float(integer(x)&integer(y));
    case Code::Bxor: return float(integer(x)^integer(y));
    case Code::Shl: return float(std::bit_cast<int32_t>(u32(integer(x))<<(integer(y)&31)));
    case Code::Shr: return float(integer(x)>>(integer(y)&31));
    default: throw Fault{"bad expression"};
    }
}
} // namespace ef::script
