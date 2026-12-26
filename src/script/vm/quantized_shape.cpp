#include "machine.h"
#include <cmath>

namespace ef::script {
void Machine::apply_quantized(const Shape &shape,ShapeResult &last) {
    const auto &batch=*shape.quantized;
    auto &pending=last.pending;
    pending.clear();
    bool active=false;
    for (auto [index,expr]:batch.weights) {
        const auto weight=eval(expr);
        if (!std::isfinite(weight)) throw Fault{"invalid quantized shape weight"};
        pending.push_back({index,weight});
        active|=weight!=0;
    }
    std::array<View,4> inputs{view(shape.base)};
    if (active) {
        inputs[1]=view(batch.config);
        inputs[2]=view(batch.vertices);
        inputs[3]=view(batch.offsets);
    }
    const size_t count=active?4:1;
    bool same=last.output.data && last.output.data->revision==last.revision &&
              pending==last.weights && last.sources.size()==count;
    for (size_t i=0;i<count;++i) {
        const auto &v=inputs[i];
        if (!v.data || v.data->image || v.data->mapped) throw Fault{"invalid quantized shape source"};
        if (same) {
            const auto &old=last.sources[i];
            same=old.offset==v.offset && old.length==v.length &&
                 old.data.lock()==v.data && old.revision==v.data->revision;
        }
    }
    if (same) ++program.stats.shapeReuses;
    else {
        auto result=quantized_shape(inputs[0],inputs[1],inputs[2],inputs[3],pending);
        if (!result.data) throw Fault{"invalid quantized shape batch"};
        last.sources.clear();
        for (size_t i=0;i<count;++i) {
            const auto &v=inputs[i];
            last.sources.push_back({v.data,v.data->revision,v.offset,v.length,0});
        }
        last.weights=pending;
        last.output=std::move(result);
        last.revision=last.output.data->revision;
        ++program.stats.shapeBuilds;
    }
    auto &dst=view(shape.destination,0,Access::Replace);
    assign_binding(shape.destination,dst,last.output);
}
} // namespace ef::script
