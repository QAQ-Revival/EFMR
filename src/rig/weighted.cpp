#include "weighted.h"
#include "efmi/core_kernels.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace ef::rig {
bool WeightedPalette::prepare(const Layout &layout) {
    if (!layout.components.empty() || !(layout.meshScale>0) || !std::isfinite(layout.meshScale)) return false;
    std::set<std::pair<u32,u32>> claimed;
    for (const auto &map:layout.weights) {
        const auto key=std::pair{map.component,map.lod};
        auto [it,added]=tables.try_emplace(key);
        if (!added || map.lod==UINT32_MAX) return false;
        if (!map.rows && !map.columns && !map.source) continue; // explicit bind-only entry
        auto &table=it->second;
        if (!table.prepare(map.source,map.rows,map.columns,layout.bones)) return false;
        for (const auto &target:table.targets)
            if (!claimed.emplace(map.lod,target.bone).second) return false;
    }
    slots.resize(layout.slots);
    return !claimed.empty();
}

Selection WeightedPalette::selected(uint64_t frame,u32 slot,u32 component) const {
    const auto &s=slots[slot];
    if (s.frame!=frame) return {};
    auto it=s.latest.find(component);
    if (it==s.latest.end()) return {};
    auto result=it->second;
    result.status=Status::Reused;
    result.written=0;
    return result;
}

Selection WeightedPalette::update(const Layout &layout,const Input &in,Compute &cs,PaletteSpare &spare) {
    auto it=tables.find({in.component,in.lod});
    if (it==tables.end()) return {Status::Fallback,"unknown-weight-table"};
    const auto &table=it->second;
    auto &slot=slots[*in.slot];
    const u32 span=layout.bones*3,base=1536+2*span*(*in.slot);
    const float scale=in.scale>0?in.scale:1.f;
    Selection result{Status::Reused,{},base,base+span,in.lod};
    // A non-supplier only needs the offsets and the existing palette.
    if (table.targets.empty()) return result;
    if (slot.frame!=in.frame || slot.winners.empty()) {
        slot.frame=in.frame;
        slot.scale=0;
        slot.latest.clear();
        slot.winners.assign(size_t(layout.bones)*2,UINT32_MAX);
    }
    if (slot.scale && slot.scale!=scale) return {Status::Fallback,"mixed-weight-scales"};
    auto all=std::span(slot.winners);
    WeightedImport selection{table,{all.first(layout.bones),all.last(layout.bones)},in.lod,0,spare,in.window};
    cs.groups={u32((table.targets.size()+63)/64),1,1};
    cs.params[0]=float(table.targets.size());
    cs.params[1]=float(table.columns);
    cs.params[2]=float(base);
    cs.params[3]=layout.meshScale;
    cs.params[4]=float(span);
    cs.params[5]=scale;
    if (!weighted_bones(cs,&selection)) return {Status::Fallback,"invalid-weight-source"};
    auto complete=[&](size_t side) {
        u32 worst=0;
        for (const auto &target:table.targets)
            worst=std::max(worst,selection.winners[side][target.bone]);
        return worst;
    };
    result.written=selection.written;
    if (result.written) {
        slot.scale=scale;
        result.status=Status::Imported;
    }
    result.currentLod=complete(0);
    result.historyLod=complete(1);
    result.currentScale=result.historyScale=scale;
    slot.latest[in.component]=result;
    return result;
}
} // namespace ef::rig
