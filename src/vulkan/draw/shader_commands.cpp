#include "vulkan/runtime_state.h"
#include "packet.h"
#include "shader/camera_fade.h"
#include <algorithm>

namespace ef::vk {
namespace {
u32 shared_pose_configs(const GraphicsPipeline &pipeline) {
    const auto &vs=pipeline.vs,&ps=pipeline.ps;
    if (vs.t.empty() || ps.t.empty() || ps.cb.empty()) return 0;
    auto shared=[](const Register &source,const std::vector<Register> &other) {
        return source.descriptors==1 && source.readOnly &&
            std::any_of(other.begin(),other.end(),[&](const Register &r) {
                return source.set==r.set && source.binding==r.binding && source.type==r.type &&
                    r.descriptors==1 && r.readOnly &&
                    (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? r.size>=InstanceWindow::size : r.stride==source.stride);
            });
    };
    const auto &rows=vs.t.front();
    if (rows.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || rows.stride!=16 || !shared(rows,ps.t)) return 0;
    u32 mask=0;
    for (u32 i=0;i<vs.cb.size() && i<16;++i) {
        const auto &cb=vs.cb[i];
        if (cb.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && cb.size>=InstanceWindow::size && shared(cb,ps.cb))
            mask|=1u<<i;
    }
    return mask;
}

ShaderMatches evaluate(GraphicsPipeline &pipeline,std::span<const ShaderPredicate> rules,bool material) {
    auto &ps=pipeline.ps;
    const auto &source=pipeline.pixelSource;
    const auto &stats=rt->scripts.stats();
    if (source && material && !ps.cameraFade && stats.fadeRules && ps.outputs<=1) {
        if (!source->fadeOperand) source->fadeOperand=camera_fade_operand(source->original);
        ps.cameraFade=*source->fadeOperand!=0;
    }
    std::span<const TextureSample> samples;
    if (source && !ps.sampled.empty() &&
        std::any_of(rules.begin(),rules.end(),[](const auto &r){return !r.samples.empty();})) {
        if (!source->samples) source->samples=direct_samples(source->original,ps);
        samples=*source->samples;
    }
    ShadowSample single;
    if (source && material && ps.outputs==1 && stats.singleRules) {
        single=single_shadow(source->original,ps);
        if (single.slot>=0) {
            const auto &image=ps.t[single.slot];
            for (const auto &b:pipeline.vs.bindings)
                if (b.binding==image.binding && b.set==image.set) {single={};break;}
        }
    }
    std::span<const u32> code;
    if (source) code=source->original;
    return match_declarations(pipeline.vs,ps,rules,samples,single,code);
}

// The same passes as the legacy switch. Material passes have two or five
// colour targets. Other passes need the proven instance fade.
bool fade_default(GraphicsPipeline &pipeline) {
    auto &ps=pipeline.ps;
    if (ps.outputs==3 || ps.outputs==31) return true;
    const auto &source=pipeline.pixelSource;
    if (!source || ps.outputs>1) return false;
    if (!ps.cameraFade) {
        if (!source->fadeOperand) source->fadeOperand=camera_fade_operand(source->original);
        ps.cameraFade=*source->fadeOperand!=0;
    }
    return fade_family(ps);
}
}

// Only a matching command list can request a draw without geometry
// selectors. A filter index alone is queried by other command lists.
void Runtime::link_shaders(GraphicsPipeline &pipeline) {
    pipeline.sharedPoseConfigs=shared_pose_configs(pipeline);
    pipeline.translucentLit=scripts.stats().features.translucentDraws &&
        translucent_lighting(pipeline.vs,pipeline.ps);
    pipeline.translucentShadow=scripts.stats().features.translucentDraws &&
        translucent_shadow(pipeline.vs,pipeline.ps);
    pipeline.overrides=scripts.shader_overrides(pipeline.vs.moduleHash,pipeline.ps.moduleHash);
    pipeline.regexCommands=false;
    const auto &rules=scripts.pipeline_predicates();
    if (!rules.empty()) {
        auto hits=evaluate(pipeline,rules,false);
        pipeline.regexCommands=!hits.commands.empty();
        // With no material-only rules the link already produced the
        // complete result, including stage filters and callback order.
        if (rules.size()==scripts.shader_predicates().size()) pipeline.shaderMatches=std::move(hits);
    }
    if (pipeline.shader_commands(false)) {
        watchShaderCommands=true;
        watchVertices.store(true,std::memory_order_relaxed);
    } else if (pipeline.shader_commands()) watchScaledCommands=true;
}

void bind_shader_commands(GraphicsPipeline &pipeline,Input &in) {
    in.sharedPoseConfigs=pipeline.sharedPoseConfigs;
    in.translucentLit=pipeline.translucentLit;
    in.translucentShadow=pipeline.translucentShadow && in.knownTargets && !in.outputs && in.depth;
    if (rt->scripts.options().noFade && rt->scripts.stats().nativeEntries) in.fadeFamily=fade_default(pipeline);
    if (!rt->scripts.stats().shaderPredicates) return;
    if (!pipeline.shaderMatches)
        pipeline.shaderMatches=evaluate(pipeline,rt->scripts.shader_predicates(),true);
    const auto &matched=*pipeline.shaderMatches;
    in.shaderCommands=matched.commands;
    in.normalChecks=matched.normalChecks;
    in.fade=matched.fade;
    if (matched.single) {
        in.single=matched.single;
        if (matched.single->role==SingleShadow::Diffuse) in.materials[0]=matched.shadowSlot;
        else in.discardSlot=matched.shadowSlot;
    }
    if (matched.vertex) {in.vertexFilter=*matched.vertex;in.vertex.filterSet=true;}
    if (matched.pixel && in.pixelFilter==-1.f) {in.pixelFilter=*matched.pixel;in.pixel.filterSet=true;}
}
} // namespace ef::vk
