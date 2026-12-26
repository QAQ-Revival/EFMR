#include "variants.h"
#include "depth_cutout.h"
#include "pipeline_recipe.h"
#include "variant_build.h"
#include "variant_warmup.h"
#include "vulkan/runtime_state.h"
#include "shader/patch.h"
#include "shader/camera_fade.h"
#include "shader/fragment.h"
#include <algorithm>

namespace ef::vk {
VkShaderModule variant_module(std::span<const u32> words) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize=words.size_bytes();
    ci.pCode=words.data();
    VkShaderModule out{};
    if (api.CreateShaderModule(rt->device,&ci,nullptr,&out)!=VK_SUCCESS) return nullptr;
    return out;
}

namespace {
std::shared_ptr<GraphicsShader> source(VkShaderModule module) {
    auto it=rt->desc.graphicsShaders.find(module);
    return it==rt->desc.graphicsShaders.end()?nullptr:it->second;
}

VkShaderModule fragment_module(GraphicsShader &shader,const GraphicsPipeline &layout,FragmentMode mode,bool rain,bool noFade) {
    if ((!shader.effects && mode!=FragmentMode::NoFade && mode!=FragmentMode::Script &&
        mode!=FragmentMode::TranslucentShadow) || (rain && !shader.rain)) return nullptr;
    const auto set=mode==FragmentMode::NoFade?0:layout.layout->extras;
    auto [it,created]=shader.variants.try_emplace(std::tuple{set,mode,rain,noFade});
    if (!created) return it->second;
    std::string error;
    auto patch=[&] {
        Timing::Measure timer{layout.recipe?rt->metrics.variantPatch:rt->metrics.patchCost};
        if (noFade) {
            if (!shader.fadeOperand) shader.fadeOperand=camera_fade_operand(shader.original);
            const auto at=*shader.fadeOperand;
            if (!at) return Patched{};
            Patched edited{shader.original,1};
            edited.words[at]=edited.words[at+1];
            if (mode==FragmentMode::NoFade) return validate_fragment(shader.original,std::move(edited),error);
            if (mode==FragmentMode::Script)
                return ef::patch_fragment(edited.words,layout.ps,set,rt->scripts.shader_rules(),error);
            return material_fragment(edited.words,set,mode,error,rain?&*shader.rain:nullptr);
        }
        if (mode==FragmentMode::Script)
            return ef::patch_fragment(shader.original,layout.ps,set,rt->scripts.shader_rules(),error);
        return ef::material_fragment(shader.original,set,mode,error,rain?&*shader.rain:nullptr);
    }();
    if (patch.words.empty()) {
        if (!error.empty() && ++rt->metrics.patchFailed<=10)
            rt->log<<(mode==FragmentMode::Script?"ShaderRegex: ":"Native material: ")<<error.substr(0,220)<<std::endl;
        return nullptr;
    }
    if ((it->second=variant_module(patch.words))) ++rt->metrics.patched;
    return it->second;
}

// A recipe owns every pointer and uses a private layout and pass. Unsupported
// create chains take the immediate path while the original arguments are live.
std::shared_ptr<PipelineRecipe> capture(const VkGraphicsPipelineCreateInfo &info,
                                       const GraphicsPipeline &layout,const std::shared_ptr<RenderPass> &pass) {
    if (!layout.layout || !layout.layout->layout) return {};
    auto recipe=std::make_shared<PipelineRecipe>();
    recipe->pass=pass;
    if (!recipe->snapshot.capture(info,pass?pass->replica:nullptr,layout.targets.colors!=0,layout.targets.depth)) return {};
    for (u32 i=0;i<info.stageCount;++i) {
        auto shader=source(info.pStages[i].module);
        if (!shader || !shader->replayable) return {};
        recipe->sources[i]=std::move(shader);
    }
    return recipe;
}

}

void WideVertexInput::apply(VkGraphicsPipelineCreateInfo &info,u32 stride) {
    input=*info.pVertexInputState;
    attrs.assign(input.pVertexAttributeDescriptions,input.pVertexAttributeDescriptions+input.vertexAttributeDescriptionCount);
    for (auto &attr:attrs)
        if (attr.binding==2 && attr.format==VK_FORMAT_R8G8B8A8_UINT) attr.format=VK_FORMAT_R16G16B16A16_UINT;
    bindings.assign(input.pVertexBindingDescriptions,input.pVertexBindingDescriptions+input.vertexBindingDescriptionCount);
    for (auto &b:bindings) if (b.binding==2) b.stride=stride==4?8:16;
    input.pVertexBindingDescriptions=bindings.data();
    input.pVertexAttributeDescriptions=attrs.data();
    info.pVertexInputState=&input;
}

VkPipeline build_variant(GraphicsPipeline &layout,const VkGraphicsPipelineCreateInfo &original,VkPipelineCache cache,
                 bool wide,const GraphicsPipeline::Variant *effect,bool rain,bool noFade,const PipelineOverrides *custom) {
    auto info=original;
    std::vector<VkPipelineShaderStageCreateInfo> stages(original.pStages,original.pStages+original.stageCount);
    auto depth=(effect==&layout.masked || effect==&layout.shadow) && layout.recipe?
        layout.recipe->depthFragment.get():nullptr;
    if (depth && layout.recipe->depthVertex && custom && custom->vs) return nullptr;
    if (depth && stages.size()==1) {
        auto &fragment=stages.emplace_back();
        fragment.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        fragment.stage=VK_SHADER_STAGE_FRAGMENT_BIT;
        fragment.pName="main";
        info.stageCount=2;
    }
    info.pStages=stages.data();
    for (u32 i=0;i<stages.size();++i) {
        auto &stage=stages[i];
        const auto replacement=custom?(stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT?custom->ps:custom->vs):nullptr;
        if (replacement) {
            stage.module=replacement;
            stage.pName="main";
            stage.pSpecializationInfo=nullptr;
        } else if ((effect || noFade) && stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT) {
            auto shader=depth?layout.recipe->depthFragment:layout.recipe?layout.recipe->sources[i]:source(stage.module);
            if (!shader) return nullptr;
            stage.module=fragment_module(*shader,layout,effect?effect->mode:FragmentMode::NoFade,rain,noFade);
        } else if (layout.recipe) {
            auto &shader=depth && layout.recipe->depthVertex && stage.stage==VK_SHADER_STAGE_VERTEX_BIT?
                *layout.recipe->depthVertex:*layout.recipe->sources[i];
            if (!shader.replica) shader.replica=variant_module(shader.original);
            stage.module=shader.replica;
        }
        if (!stage.module) return nullptr;
    }
    if (effect || (custom && custom->extra)) info.layout=layout.layout->extended;
    else if (layout.recipe) info.layout=layout.layout->layout;
    WideVertexInput input;
    if (wide) input.apply(info,layout.stride[2]);
    VkPipeline out{};
    auto &m=rt->metrics;
    const auto start=std::chrono::steady_clock::now();
    auto selected=rt->graphicsCache.select(cache,{&info,1});
    auto result=api.CreateGraphicsPipelines(rt->device,selected,1,&info,nullptr,&out);
    const auto ns=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count());
    m.variantCost.ns+=ns;
    m.longestVariantNs=std::max(m.longestVariantNs,ns);
    if (result!=VK_SUCCESS || !out) {++m.failedVariants;return nullptr;}
    rt->graphicsCache.recorded(selected);
    if (custom) ++m.customBuilt;
    else ++m.builtVariants;
    return out;
}

namespace {
void enable_effects(const VkGraphicsPipelineCreateInfo &info,GraphicsPipeline &layout) {
    if (!layout.layout || !layout.layout->extended || !layout.perVertex[0] || !layout.perVertex[2]) return;
    for (u32 i=0;i<info.stageCount;++i) {
        if (info.pStages[i].stage!=VK_SHADER_STAGE_FRAGMENT_BIT) continue;
        auto shader=source(info.pStages[i].module);
        if (!shader || !shader->effects) return;
        const auto &ps=layout.ps;
        const auto &features=rt->scripts.stats().features;
        const bool rain=ps.singleRainSample && shader->rain.has_value();
        const bool emission=features.glow && ps.uv0 && ps.outputs==3 && ps.color0;
        layout.script.enabled[0]=((ps.outputs==3 || ps.outputs==31) && !rt->scripts.shader_rules().empty()) ||
            rt->scripts.stats().maskRules;
        layout.rain.enabled[1]=rain;
        layout.glow.enabled[0]=emission;
        layout.glow.enabled[1]=emission && rain;
        layout.masked.mode=emission?FragmentMode::MaskedGlow:FragmentMode::Cutout;
        layout.masked.enabled[0]=features.cutout && ps.uv0;
        layout.masked.enabled[1]=layout.masked.enabled[0] && rain;
        return;
    }
}
}

void plan_variants(const VkGraphicsPipelineCreateInfo &info,VkPipelineCache cache,GraphicsPipeline &layout,
                   const std::shared_ptr<RenderPass> &pass) {
    if (info.flags&VK_PIPELINE_CREATE_DERIVATIVE_BIT) return;
    auto &input=*info.pVertexInputState;
    if (layout.perVertex[2]) for (u32 i=0;i<input.vertexAttributeDescriptionCount;++i) {
        const auto &attr=input.pVertexAttributeDescriptions[i];
        if (attr.binding==2 && attr.format==VK_FORMAT_R8G8B8A8_UINT) layout.blendOffset=attr.offset;
    }
    const bool wide=layout.blendOffset!=UINT32_MAX;
    enable_effects(info,layout);
    const std::array effects{&layout.script,&layout.glow,&layout.masked,&layout.rain};
    u32 candidates=wide?1:0;
    for (auto effect:effects) for (bool enabled:effect->enabled)
        if (enabled) candidates+=wide?2:1;
    const auto &scripts=rt->scripts.stats();
    const bool canFade=(scripts.nativeEntries || scripts.materialRules) && layout.perVertex[2] &&
        (layout.ps.outputs==3 || layout.ps.outputs==31);
    const bool legacyFade=(scripts.fadeRules || scripts.nativeEntries) && layout.perVertex[2] &&
        layout.ps.outputs<=1 && layout.pixelSource;
    const bool depthMask=scripts.features.cutout && layout.perVertex[2] && !layout.ps.outputs &&
        !layout.ps.inputFormat[0] && (layout.vs.outputFormat[0]==VK_FORMAT_R32G32_SFLOAT ||
            (!layout.vs.outputFormat[0] && layout.vs.inputFormat[1]==VK_FORMAT_R32G32_SFLOAT));
    if (!candidates && !((scripts.graphicsPasses || scripts.normalRules || canFade || depthMask || legacyFade ||
                         layout.translucentLit || layout.translucentShadow) &&
                         layout.perVertex[0])) return;
    rt->metrics.possibleVariants+=candidates;
    layout.recipe=capture(info,layout,pass);
    if (scripts.features.cutout && layout.recipe) remember_uv_source(layout);
    if (!candidates) return;
    if (layout.recipe) {
        ++rt->metrics.deferred;
        if (wide && scripts.nativeEntries) prewarm_variants(layout);
        return;
    }
    ++rt->metrics.immediate;
    if (wide) layout.wide=build_variant(layout,info,cache,true,nullptr,false);
    for (auto effect:effects) for (bool rain:{false,true}) if (effect->enabled[rain]) {
        effect->pipeline[0][rain]=build_variant(layout,info,cache,false,effect,rain);
        if (layout.wide) effect->pipeline[1][rain]=build_variant(layout,info,cache,true,effect,rain);
    }
}

VkPipeline wide_pipeline(GraphicsPipeline &layout) {
    if (layout.recipe && !layout.wideTried && layout.blendOffset!=UINT32_MAX) {
        Timing::Measure timer{rt->metrics.variantFirstUse,&rt->metrics.currentPipelines.firstUse};
        layout.wideTried=true;
        layout.wide=take_warmed(layout.warmWide);
        if (!layout.wide) layout.wide=build_variant(layout,layout.recipe->snapshot.info,nullptr,true,nullptr,false);
    }
    return layout.wide;
}

VkPipeline effect_pipeline(GraphicsPipeline &layout,GraphicsPipeline::Variant &effect,bool wide,bool rain) {
    if (layout.recipe && effect.enabled[rain] && !effect.tried[wide][rain]) {
        Timing::Measure timer{rt->metrics.variantFirstUse,&rt->metrics.currentPipelines.firstUse};
        effect.tried[wide][rain]=true;
        auto &pipeline=effect.pipeline[wide][rain];
        if (wide && !rain && &effect==&layout.glow) pipeline=take_warmed(layout.warmGlow);
        if (!pipeline) pipeline=build_variant(layout,layout.recipe->snapshot.info,nullptr,wide,&effect,rain);
    }
    return effect.get(wide,rain);
}

VkPipeline no_fade_pipeline(GraphicsPipeline &layout,const GraphicsPipeline::Variant *effect,bool wide,bool rain) {
    if (!layout.recipe || !layout.pixelSource || !layout.perVertex[0] || !layout.perVertex[2] ||
        (layout.ps.outputs!=3 && layout.ps.outputs!=31 && !layout.ps.cameraFade) ||
        (effect && (!effect->enabled[rain] || (effect->mode==FragmentMode::Script && !layout.ps.cameraFade)))) return nullptr;
    if (layout.pixelSource->fadeOperand==0) return nullptr;
    if (effect && effect->mode==FragmentMode::Script) {
        auto &owner=layout.visibleScripts[wide];
        if (!owner) {
            Timing::Measure timer{rt->metrics.variantFirstUse,&rt->metrics.currentPipelines.firstUse};
            owner=std::make_shared<CustomPipeline>();
            owner->device=rt->device;
            owner->pipeline=build_variant(layout,layout.recipe->snapshot.info,nullptr,wide,effect,false,true);
        }
        return owner->pipeline;
    }
    auto [it,created]=layout.noFade.try_emplace(std::tuple{effect?effect->mode:FragmentMode::NoFade,wide,rain});
    if (created) {
        Timing::Measure timer{rt->metrics.variantFirstUse,&rt->metrics.currentPipelines.firstUse};
        it->second=build_variant(layout,layout.recipe->snapshot.info,nullptr,wide,effect,rain,true);
    }
    return it->second;
}
} // namespace ef::vk
