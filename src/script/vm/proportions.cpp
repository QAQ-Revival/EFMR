#include "machine.h"
#include "efmi/small_kernels.h"
#include "efmi/head_field.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ef::script {
namespace {
// Everything that the head kernels read. Only vertex streams with known
// contents qualify, and a rejected input still reaches the kernel's checks.
std::optional<FrameStreams::Head> head_inputs(const View &vertices,const Compute &cs,
                                              std::span<const unsigned char> config) {
    const auto &field=cs.inputs[2],&palette=cs.inputs[0];
    if (!vertices.data->content || config.empty() || !field.data || field.data->mapped) return {};
    FrameStreams::Head key;
    key.vertices=vertices.data->content;
    key.offset=vertices.offset;key.length=vertices.size();key.stride=vertices.data->stride;
    key.field=field.data;key.revision=field.data->revision;
    key.fieldOffset=field.offset;key.fieldLength=field.length;
    key.scale=cs.params[0];key.weight=cs.params[1];
    u32 flags;
    std::memcpy(&flags,config.data()+76,sizeof(flags));
    key.posed=head_posed(flags);
    if (key.posed) {
        const auto bones=palette.read();
        const auto at=size_t(cs.params[2])*16;
        if (!palette.data || palette.data->stride!=16 || at+key.pose.size()>bones.size()) return {};
        copy_mapped(key.pose.data(),bones.data()+at,key.pose.size());
    }
    return key;
}
}

void Machine::apply_proportions(Id id) {
    const auto &op=program.proportions[id];
    const auto scale=eval(op.scale);
    if (!(scale>0 && std::isfinite(scale))) throw Fault{"invalid pose scale"};
    const auto config=source(op.config);
    if (!config.data || config.data->image) throw Fault{"missing pose config"};
    // Resolving an operand can run other native commands. Bind the shared
    // operand block only after the last one, and leave it empty.
    auto &local=kernel;
    struct Operands {
        Compute &cs;
        ~Operands() {cs.cb[0]={};cs.inputs[0]={};cs.inputs[2]={};cs.uav[0]={};cs.uav[5]={};}
    };
    View output;
    if (op.weight) {
        const auto weight=eval(op.weight);
        auto vertices=source(op.vertices);
        if (!std::isfinite(weight) || !vertices.data || vertices.data->image ||
            (vertices.data->stride!=16 && vertices.data->stride!=40)) throw Fault{"invalid head input"};
        auto stride=vertices.data->stride;
        output=vertices.copy();
        if (!output || !output.size() || output.size()%stride) throw Fault{"invalid head stream"};
        if (weight!=0) {
            auto palette=source(op.palette),field=source(op.field);
            const auto row=eval(op.bone);
            if (std::signbit(row) || !(row<16777216.f && row==std::trunc(row))) throw Fault{"invalid head bone"};
            Operands scope{local};
            local.cb[0]=config;
            local.inputs[0]=std::move(palette);
            local.inputs[2]=std::move(field);
            local.params[0]=scale;
            local.params[1]=weight;
            local.params[2]=row;
            local.params[3]=1;
            const auto shared=head_inputs(output,local,record_bytes(config));
            if (const auto *known=shared?streams.find(*shared,frameNo,program.stats):nullptr) {
                auto &data=*output.data;
                data.bytes=known->bytes;
                data.content=known->content;
                data.revision=known->revision;
                data.zeroFrom=known->zeroFrom;
            } else {
                VertexTimer timer{program.stats};
                const auto kind=stride==16?SmallKernel::Head16:SmallKernel::Head40;
                const auto count=output.size()/stride;
                for (size_t first=0;first<count;first+=4096) {
                    const auto n=std::min<size_t>(4096,count-first);
                    local.groups={u32((n+63)/64),1,1};
                    auto &part=local.uav[5];
                    part=output;
                    part.offset+=first*stride;
                    part.length=n*stride;
                    if (!run_small(kind,local)) throw Fault{"invalid head field or pose"};
                }
                if (shared) streams.remember(*shared,output);
            }
        }
    } else {
        const auto count=eval(op.count);
        if (!(count>=1 && count<=256 && count==std::trunc(count)) ||
            config.size()<size_t(count)*InstanceWindow::size) throw Fault{"invalid height range"};
        output=copy_input(config);
        if (!output) throw Fault{"unreadable height input"};
        if (scale!=1.f) {
            Operands scope{local};
            // The copy already holds these rows. Do not read the game's again.
            local.cb[0]=output;
            local.uav[0]=output;
            local.params[0]=scale;
            local.params[1]=count*16;
            local.groups={u32(count),1,1};
            if (!run_small(SmallKernel::HeightRows,local)) throw Fault{"height transform"};
        }
    }
    auto &dst=view(op.output,0,Access::Replace);
    assign_binding(op.output,dst,std::move(output));
}
} // namespace ef::script
