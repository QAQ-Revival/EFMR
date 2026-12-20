#include "rolling_draw.h"
#include "rig/pose_links.h"
#include "rig/skeleton.h"
#include "script/scripts.h"
#include <algorithm>
#include <cstring>

namespace ef::script {
namespace {
constexpr size_t row=16,header=3*row,implicit=1536*row;
constexpr size_t flagsAt=76,basesAt=80;
constexpr u32 direction=16;

u32 word(std::span<const unsigned char> bytes,size_t offset) {
    u32 value;
    std::memcpy(&value,bytes.data()+offset,sizeof(value));
    return value;
}
bool whole(const View &v) {
    return v.data && v.data->bytes && !v.offset && !v.data->mapped &&
           (!v.length || v.length==v.data->bytes->size());
}
View buffer(size_t size) {
    auto data=std::make_shared<Data>();
    data->stride=row;
    data->bytes=std::make_shared<Bytes>(size);
    return {std::move(data)};
}
}

void RollingDraws::remember(const View &source,const View &matrices,const View &config,
                            const View &palette,const rig::Selection &pose) {
    if (!(word(config.read(),flagsAt)&direction)) return;
    // Freeze just the original rows, including on a reused slot or a
    // bind-only weighted component. Never keep a borrowed mapping here.
    auto &entry=records.emplace_back();
    entry.config=config.data->bytes;
    entry.palette=palette.data->bytes;
    entry.first=pose.currentRow;
    entry.rows=pose.historyRow-pose.currentRow;
    auto input=source.read();
    if (input.size()<basesAt+sizeof(entry.original)) return;
    copy_mapped(entry.original.data(),input.data()+basesAt,sizeof(entry.original));
    auto values=matrices.read();
    for (u32 i=0;i<2;++i) {
        const auto start=size_t(entry.original[i])*row;
        if (start>values.size() || header>values.size()-start) continue;
        copy_mapped(entry.headers[i].data(),values.data()+start,header);
        entry.available|=1u<<i;
    }
}

bool RollingDraws::Record::prepare(const View &cb,const View &bones) {
    const auto configBytes=cb.read(),poseBytes=bones.read();
    const auto begin=size_t(first)*row,span=size_t(rows)*row;
    if (configBytes.size()!=InstanceWindow::size || !span || begin<implicit ||
        begin>poseBytes.size() || span>(poseBytes.size()-begin)/2) return false;
    // Compact one instance, preserving the implicit rows and both complete
    // pose spans. The original three rows are neither scaled nor remapped.
    auto projected=buffer(implicit+2*(header+span));
    auto copy=cb.copy();
    auto dst=projected.data->bytes->data();
    std::memcpy(dst,poseBytes.data(),implicit);
    for (u32 i=0;i<2;++i) {
        const auto at=basesAt+i*sizeof(u32);
        const auto old=word(configBytes,at);
        const size_t offset=implicit+i*(header+span);
        std::memcpy(dst+offset+header,poseBytes.data()+begin+i*span,span);
        if (old==original[i] && old<1536) continue; // The VM kept this lane implicit.
        if (old!=first+i*rows-3 || !(available&(1u<<i))) return false;
        std::memcpy(dst+offset,headers[i].data(),header);
        const auto base=u32(offset/row);
        std::memcpy(copy.write().data()+at,&base,sizeof(base));
    }
    boundConfig=std::move(copy);
    boundPalette=std::move(projected);
    return true;
}

// Late suppliers still publish canonical rows. Split a projected wait by
// lane so only the destination advances over the extra history header.
void RollingDraws::rebase_waits(Output &out) {
    std::vector<rig::PoseWait> updated;
    for (const auto &wait:out.poses->waits) {
        bool moved=false;
        for (const auto &entry:records) {
            if (!entry.boundPalette || entry.palette.lock()!=wait.target || wait.span!=entry.rows*row) continue;
            const auto begin=entry.first*row;
            if (wait.destination<begin || wait.destination-begin>=wait.span) continue;
            for (u32 lane=0;lane<2;++lane) if (wait.missing&(1u<<lane)) {
                auto &copy=updated.emplace_back(wait);
                copy.target=entry.boundPalette.data->bytes;
                copy.destination=implicit+header+wait.destination-begin+lane*header;
                copy.missing=1u<<lane;
            }
            moved=true;
        }
        if (!moved || std::any_of(out.draws.begin(),out.draws.end(),[&](const Packet &p) {
            for (const auto &b:p.slots.bindings) if (b.view.data && b.view.data->bytes==wait.target) return true;
            return false;
        })) updated.push_back(wait);
    }
    out.poses->waits=std::move(updated);
}

bool RollingDraws::bind(Output &out,u32 mask) {
    if (records.empty()) return true;
    for (auto &packet:out.draws) {
        if (packet.start || packet.instances!=1) continue;
        auto &slots=packet.slots;
        const auto &bones=slots.get(DrawSlots::VertexViews,0);
        if (!whole(bones)) continue;
        for (auto &binding:slots.bindings) {
            if (binding.stage!=DrawSlots::VertexConstants || !(mask&(1u<<binding.slot)) || !whole(binding.view))
                continue;
            auto it=std::find_if(records.begin(),records.end(),[&](const Record &r) {
                return r.config.lock()==binding.view.data->bytes && r.palette.lock()==bones.data->bytes;
            });
            if (it==records.end()) continue;
            if (!it->boundConfig && !it->prepare(binding.view,bones)) return false;
            slots.bind(DrawSlots::VertexConstants,binding.slot,it->boundConfig);
            slots.bind(DrawSlots::VertexViews,0,it->boundPalette);
            break;
        }
    }
    if (out.poses && !out.poses->waits.empty()) rebase_waits(out);
    return true;
}
} // namespace ef::script
