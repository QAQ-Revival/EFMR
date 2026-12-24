#include "weighted_bones.h"
#include "core_kernels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace ef {
namespace {
using Matrix=std::array<float,12>;
constexpr size_t row=4*sizeof(float);

bool integer(float f) {
    return f>=0 && f<4294967296.f && std::trunc(f)==f;
}
}

bool BoneWeights::prepare(const View &view,u32 rows,u32 sources,u32 bones) {
    if (!view.data || view.data->image || view.data->mapped || view.data->format!="r32_float" ||
        !sources || !rows || rows>bones) return false;
    const auto table=view.read();
    const size_t stride=size_t(sources)+1;
    if (rows>table.size()/sizeof(float)/stride) return false;
    const auto value=[&](size_t i) {
        float f;
        std::memcpy(&f,table.data()+i*sizeof(float),sizeof(f));
        return f;
    };
    std::vector<bool> seen(bones);
    targets.clear();
    terms.clear();
    columns=sources;
    for (u32 i=0;i<rows;++i) {
        const auto offset=i*stride;
        const auto bone=value(offset);
        if (!integer(bone) || u32(bone)>=bones || seen[u32(bone)]) return false;
        seen[u32(bone)]=true;
        const auto start=terms.size();
        for (u32 j=0;j<sources;++j) {
            const float weight=value(offset+1+j);
            if (!std::isfinite(weight)) return false;
            if (weight>0) terms.push_back({j,weight});
        }
        targets.push_back({u32(bone),start,terms.size()-start});
    }
    return true;
}

// Read only the two rolling pose windows. The compatibility kernel gets
// live script tables. A native palette owns validated, immutable weights.
bool weighted_bones(Compute &cs,WeightedImport *selection) {
    const auto &p=cs.params;
    if (cs.groups[1]!=1 || cs.groups[2]!=1 || !integer(p[0]) || !integer(p[1]) ||
        !integer(p[2]) || !integer(p[4]) || !std::isfinite(p[3]) || !std::isfinite(p[5])) return false;
    const size_t count=u32(p[0]),columns=u32(p[1]),start=u32(p[2]),span=u32(p[4]);
    const float body=p[5]>0?p[5]:1.f;
    if (!count || !columns || span%3 || count>span/3 || count>size_t(cs.groups[0])*64) return false;
    const auto &src=cs.inputs[0],&map=cs.inputs[1],&dst=cs.uav[0];
    if (!src.data || !dst.data || dst.data->mapped || dst.data==src.data || dst.data==map.data ||
        (src.data->stride && src.data->stride!=row) || (dst.data->stride && dst.data->stride!=row)) return false;
    const auto &window=cs.cb[0];
    const auto config=selection && selection->window?selection->window->read(window):window.read();
    if (config.size()<88) return false;
    u32 base[2];
    copy_mapped(base,config.data()+80,sizeof(base));
    BoneWeights dynamic;
    if (selection) {
        selection->written=0;
        if (selection->winners[0].size()!=span/3 || selection->winners[1].size()!=span/3 ||
            selection->table.targets.size()!=count || selection->table.columns!=columns) return false;
    } else {
        if (!map.data || map.data->mapped || map.data->format!="r32_float" ||
            count>map.read().size()/sizeof(float)/(columns+1)) return false;
        if (base[0]<1536 && base[1]<1536) return true;
    }
    const auto capacity=dst.read().size()/row;
    if (start>capacity || span>capacity-start) return false;
    if (!selection && !dynamic.prepare(map,u32(count),u32(columns),u32(span/3))) return false;
    const auto &table=selection?selection->table:dynamic;
    const auto needed=[&](size_t side,const auto &target) {
        return !selection || selection->winners[side][target.bone]>selection->lod;
    };
    // Validate every required source and destination before detaching a
    // snapshot or changing the first winner. LOD can change bone ownership.
    size_t last=0;
    bool write[2]{};
    for (size_t side=0;side<2;++side) if (base[side]>=1536) {
        for (const auto &target:table.targets) {
            if (target.bone>=span/3) return false;
            if (needed(side,target)) write[side]=true;
        }
        if (!write[side]) continue;
        last=start+(side+1)*span;
        if (last>capacity) return false;
    }
    if (!last) return true;
    const auto source=src.read();
    for (size_t side=0;side<2;++side)
        if (write[side] && size_t(base[side])+3+3*columns>source.size()/row) return false;
    auto pose=std::make_unique_for_overwrite<Matrix[]>(columns);
    const auto written=std::max(dst.data->zeroFrom,dst.offset+last*row);
    if (selection && !dst.offset && !dst.length) recycle_palette(*dst.data,selection->spare);
    auto output=dst.write();
    if (output.empty()) return false;
    for (size_t side=0;side<2;++side) if (write[side]) {
        copy_mapped(pose.get(),source.data()+(size_t(base[side])+3)*row,columns*sizeof(Matrix));
        for (const auto &target:table.targets) {
            if (!needed(side,target)) continue;
            Matrix sum{};
            for (size_t i=target.first;i<target.first+target.count;++i) {
                const auto &term=table.terms[i];
                for (size_t k=0;k<sum.size();++k) sum[k]+=pose[term.source][k]*term.weight;
            }
            // Mesh scale affects the basis. Body scale also affects translation.
            for (size_t k=0;k<sum.size();++k) {
                if (k%4!=3) sum[k]*=p[3];
                sum[k]*=body;
            }
            const size_t dest=start+side*span+3*target.bone;
            std::memcpy(output.data()+dest*row,sum.data(),sizeof(sum));
            if (selection) selection->winners[side][target.bone]=selection->lod;
        }
        if (selection) selection->written|=1u<<side;
    }
    dst.data->zeroFrom=written;
    return true;
}
} // namespace ef
