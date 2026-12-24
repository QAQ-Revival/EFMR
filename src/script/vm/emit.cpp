#include "machine.h"
#include "script/redirect.h"
#include <bit>

namespace ef::script {
void Machine::emit(const Instruction &cmd) {
    if ((cmd.op==Op::Caller || cmd.op==Op::AutoVertices) && !input) return;
    if (!out || !input) throw Fault{"draw outside a render pass"};
    if (out->draws.size()+(input->redirect?input->redirect->commands.size():0)>=1024) throw Fault{"draw count"};
    Draw d{};
    u32 instances=1,start=0;
    const bool nonIndexed=cmd.op==Op::Render || cmd.op==Op::RenderIndirect || cmd.op==Op::AutoVertices ||
                          (cmd.op==Op::Caller && input->vertices);
    if (cmd.op==Op::Caller) {
        d=nonIndexed?Draw{input->vertices,u32(input->base),0}:Draw{input->count,input->first,input->base};
        instances=input->instances;start=input->start;
        if (routedInstance) {instances=1;start+=routedInstance->ordinal;}
    } else if (cmd.op==Op::AutoVertices) {
        // Use the current VB0 window, not the caller's draw range. A range
        // bound from device-only storage already has an exact byte length.
        const auto &vb=view(program.intern("vb0"));
        const auto stride=vb.data?vb.data->stride:0;
        if (!stride || vb.data->image) throw Fault{"automatic vertex stride"};
        const auto vertices=vb.size()/stride;
        if (!vertices || vertices>UINT32_MAX) throw Fault{"automatic vertex count"};
        d.count=u32(vertices);
    } else if (cmd.op==Op::DrawIndirect || cmd.op==Op::RenderIndirect) {
        const auto a=indirect_arguments(cmd);
        d={a[0],a[2],nonIndexed?0:std::bit_cast<int>(a[3])};
        instances=a[1];start=a[nonIndexed?3:4];
    } else if (cmd.op==Op::Render) {
        const auto &a=program.args[cmd.a];
        d={positive(eval(a[0])),positive(eval(a[cmd.b?2:1])),0};
        if (cmd.b) {instances=positive(eval(a[1]));start=positive(eval(a[3]));}
    } else if (cmd.op==Op::AutoIndexed || cmd.op==Op::AutoInstanced) {
        const auto &ib=view(program.intern("ib"));
        const auto width=ib.index_width();
        if (!width || ib.size()/width>UINT32_MAX) throw Fault{"automatic index count"};
        d.count=u32(ib.size()/width);
        if (cmd.op==Op::AutoInstanced) {
            instances=routedInstance?1:input->instances;
            start=input->start+(routedInstance?routedInstance->ordinal:0);
        }
    } else {
        const auto &a=program.args[cmd.a];
        const bool instanced=cmd.op==Op::Instanced;
        d={positive(eval(a[0])),positive(eval(a[instanced?2:1])),integer(eval(a[instanced?3:2]))};
        if (instanced) {instances=positive(eval(a[1]));start=positive(eval(a[4]));}
    }
    if (instances && d.count) {
        float alpha=1;
        if (cmd.op==Op::NativeTranslucent) {
            alpha=eval(program.args[cmd.a][3]);
            if (!std::isfinite(alpha)) throw Fault{"invalid translucent alpha"};
            if (alpha<=0) return;
            alpha=std::min(alpha,1.f);
        }
        if (drawing && drawing->graphics && drawing->graphics->redirected && input->redirect &&
            (!input->redirect->privateOnly || targets[0].original<0)) {
            auto redirected=std::make_unique<Packet>(slots,d,instances,start);
            redirected->graphics=drawing->graphics;
            redirected->params=std::make_shared<std::array<float,1024>>(cs.params);
            redirected->nonIndexed=nonIndexed;
            if (!input->redirect->stage(out->draws.size(),targets,std::move(redirected))) throw KeepOriginal{};
            return;
        }
        // A legacy outline can discard every fragment when a mask exists.
        // This belongs to this one emitted draw, never the whole trigger.
        if (const auto &guard=input->fade;guard && !out->nativeOnly && !drawing &&
            guard->maskSwitch>=0 && guard->maskSlot>=0 && cs.params[guard->maskSwitch]!=0 &&
            slots.ps[guard->maskSlot].original<0 && slots.ps[guard->maskSlot].data && slots.ps[guard->maskSlot].data->image) return;
        // Packets are large, and most lists that draw at all draw several.
        if (out->draws.empty()) out->draws.reserve(8);
        auto &packet=out->draws.emplace_back(slots,d,instances,start);
        packet.nonIndexed=nonIndexed;
        capture(packet);
        if (cmd.op==Op::NativeTranslucent && options.translucency && input->depth && (alpha<1 || cmd.b) &&
            ((input->translucentLit && (input->outputs==1 || input->outputs==3)) ||
             (input->translucentShadow && !input->outputs))) {
            // A shadow consumes the mask immediately. A lit draw remains
            // opaque until the compositor verifies the matching depth copy.
            auto mask=cmd.b?source({cmd.b}):View{};
            if (!cmd.b || (mask.data && mask.data->image))
                packet.opacity=std::make_shared<Opacity>(Opacity{mask.record(),alpha,cmd.c&3u,bool(cmd.c&4u),input->outputs!=0});
        } else if (cmd.op==Op::Translucent && (input->outputs&1) && !(input->outputs&4)) {
            const auto &fields=program.translucency;
            auto mask=view(fields.mask);
            const float alpha=read(fields.alpha),channel=read(fields.channel);
            if (alpha>0 && std::isfinite(alpha) && std::isfinite(channel) && (alpha<1 || mask.data)) {
                packet.opacity=std::make_shared<Opacity>(Opacity{mask.record(),alpha,
                    unsigned(std::clamp(channel,0.f,3.f)),read(fields.invert)!=0,read(fields.kind)==1});
            }
        }
    }
}

} // namespace ef::script
