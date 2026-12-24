#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "shader/module_hash.h"
#include "variants.h"
#include "depth_cutout.h"
#include "shader/discard.h"
#include "shader/camera_fade.h"
#include "shader/postfx.h"
#include "variant_build.h"
#include "hdr_twin.h"
#include "vulkan/frame/hdr_output.h"
#include <algorithm>

namespace ef::vk {
VkResult VKAPI_CALL onCreateShaderModule(VkDevice d,const VkShaderModuleCreateInfo *ci,const VkAllocationCallbacks *a,VkShaderModule *out) {
    // Fix the proven screen-door operation at its source. Unmodified game
    // draws, vertex-only overrides and material variants must all agree.
    VisibleShader visible;
    if (d==active.load() && !ci->flags && !ci->pNext && !(ci->codeSize%4)) {
        try {visible=visible_shader({ci->pCode,ci->codeSize/4});}
        catch (...) {visible={};}
    }
    auto effective=*ci;
    if (!visible.words.empty()) effective.pCode=visible.words.data();
    auto result=api.CreateShaderModule(d,&effective,a,out);
    if (result!=VK_SUCCESS && !visible.words.empty()) {
        visible={};
        result=api.CreateShaderModule(d,ci,a,out);
    }
    if (result==VK_SUCCESS && d==active.load()) {
        try {
            ef::PostfxEdit post;
            ef::PostfxScene scene,unblurred;
            if (!ci->flags && !ci->pNext && !(ci->codeSize%4))
                post=visible.words.empty()?ef::postfx_edit({ci->pCode,ci->codeSize/4}):ef::postfx_edit(visible.words);
            // Only the final pass carries both LogC constants; others return at once.
            if (hdr_wanted() && !ci->flags && !ci->pNext && !(ci->codeSize%4)) {
                scene=visible.words.empty()?ef::postfx_scene({ci->pCode,ci->codeSize/4}):ef::postfx_scene(visible.words);
                if (!scene.words.empty() && !post.words.empty()) unblurred=ef::postfx_scene(post.words);
            }
            auto reflected=ef::reflect({ci->pCode,ci->codeSize/4});
            reflected.fingerprint=ef::crc32c(ci->pCode,ci->codeSize);
            if (reflected.stage==VK_SHADER_STAGE_VERTEX_BIT || reflected.stage==VK_SHADER_STAGE_FRAGMENT_BIT ||
                reflected.stage==VK_SHADER_STAGE_COMPUTE_BIT)
                reflected.moduleHash=module_hash({ci->pCode,ci->codeSize/4});
            std::unique_lock lock(rt->guard);
            if (reflected.stage==VK_SHADER_STAGE_COMPUTE_BIT && rt->hunting.saves_shaders())
                rt->desc.computeShaders[*out]=std::make_shared<const std::vector<u32>>(ci->pCode,ci->pCode+ci->codeSize/4);
            if (visible.modes&VisibleShader::Distance) {
                reflected.cameraFade=true;
                ++rt->metrics.screenFade;
            }
            if (visible.modes&VisibleShader::Opacity) ++rt->metrics.screenOpacity;
            if (visible.modes&VisibleShader::Coverage) ++rt->metrics.screenCoverage;
            const bool legacy=reflected.stage==VK_SHADER_STAGE_FRAGMENT_BIT &&
                (((reflected.outputs==3 || reflected.outputs==31) && !rt->scripts.shader_rules().empty()) ||
                 rt->scripts.stats().maskRules);
            const auto &features=rt->scripts.stats().features;
            if (features.discard && reflected.outputs==31)
                reflected.discardSlot=discard_texture({ci->pCode,ci->codeSize/4},reflected);
            const bool native=reflected.uv0 && (features.cutout || (reflected.outputs==3 && reflected.color0 && features.glow));
            std::optional<RainSample> rain;
            if (features.rain && reflected.outputs==3) {
                const auto words=std::span(ci->pCode,ci->codeSize/4);
                rain=rain_sample(words,reflected);
                reflected.rainSlot=rain?rain->texture:rain_texture(words,reflected);
                reflected.singleRainSample=rain.has_value();
            }
            const bool effects=(legacy || native || rain) && rt->fxLayout;
            const bool replayable=!ci->flags && !ci->pNext &&
                (reflected.stage==VK_SHADER_STAGE_VERTEX_BIT || reflected.stage==VK_SHADER_STAGE_FRAGMENT_BIT);
            if (effects || replayable) {
                auto source=std::make_shared<GraphicsShader>();
                source->device=d;
                source->effects=effects;
                source->replayable=replayable;
                if (visible.words.empty()) source->original.assign(ci->pCode,ci->pCode+ci->codeSize/4);
                else {
                    source->original=std::move(visible.words);
                    source->visibilityEdit=true;
                    source->fadeOperand=0; // Already visible. Do not build duplicate pipelines.
                }
                source->rain=rain;
                if (!post.words.empty()) source->postfx=std::make_shared<const ef::PostfxEdit>(std::move(post));
                source->sceneRejected=scene.rejected;
                if (!scene.words.empty()) source->scene=std::make_shared<const ef::PostfxScene>(std::move(scene));
                if (!unblurred.words.empty()) source->sceneUnblurred=std::make_shared<const ef::PostfxScene>(std::move(unblurred));
                rt->desc.graphicsShaders[*out]=std::move(source);
            }
            rt->desc.shaders[*out]=std::move(reflected);
        } catch (...) { ++rt->metrics.unavailable; }
    }
    return result;
}
void VKAPI_CALL onDestroyShaderModule(VkDevice d,VkShaderModule m,const VkAllocationCallbacks *a) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        rt->desc.graphicsShaders.erase(m);
        rt->desc.computeShaders.erase(m);
        rt->desc.shaders.erase(m);
    }
    api.DestroyShaderModule(d,m,a);
}
VkResult VKAPI_CALL onCreatePipelineLayout(VkDevice d,const VkPipelineLayoutCreateInfo *ci,const VkAllocationCallbacks *a,VkPipelineLayout *out) {
    auto result=api.CreatePipelineLayout(d,ci,a,out);
    if (result==VK_SUCCESS && d==active.load()) {
        auto clone=std::make_shared<PipelineLayout>();
        clone->d=d;
        if (api.CreatePipelineLayout(d,ci,nullptr,&clone->layout)==VK_SUCCESS) {
            if (rt->fxLayout && !ci->flags && ci->setLayoutCount && ci->setLayoutCount<rt->maxSets) {
                auto more=*ci;
                std::vector<VkDescriptorSetLayout> sets(ci->pSetLayouts,ci->pSetLayouts+ci->setLayoutCount);
                sets.push_back(rt->fxLayout);
                more.setLayoutCount=u32(sets.size());more.pSetLayouts=sets.data();
                clone->extras=ci->setLayoutCount;
                if (api.CreatePipelineLayout(d,&more,nullptr,&clone->extended)!=VK_SUCCESS) clone->extended=nullptr;
            }
            std::unique_lock lock(rt->guard);
            if (!ci->flags && !ci->pNext && ci->setLayoutCount<=clone->replayShapes.size()) {
                for (u32 i=0;i<ci->setLayoutCount;++i) {
                    auto shape=rt->desc.shapes.find(ci->pSetLayouts[i]);
                    if (shape!=rt->desc.shapes.end()) clone->replayShapes[i]=shape->second;
                }
                if (!ci->pushConstantRangeCount && ci->setLayoutCount) {
                    clone->restoreId=++rt->nextResource;
                    clone->restoreSets=ci->setLayoutCount;
                }
            }
            rt->layouts[*out]=clone;
        }
    }
    return result;
}
void VKAPI_CALL onDestroyPipelineLayout(VkDevice d,VkPipelineLayout layout,const VkAllocationCallbacks *a) {
    if (d==active.load()) {std::unique_lock lock(rt->guard);rt->layouts.erase(layout);}
    api.DestroyPipelineLayout(d,layout,a);
}

// The create info is still live here. One extra pipeline per recognised
// program lets a switch take effect at the next bind, including after F10.
static void build_postfx(const VkGraphicsPipelineCreateInfo &info,VkPipelineCache cache,GraphicsPipeline &layout) {
    const auto &edit=*layout.pixelSource->postfx;
    PipelineOverrides custom;
    custom.ps=variant_module(edit.words);
    if (!custom.ps) return;
    layout.postfx=build_variant(layout,info,cache,false,nullptr,false,false,&custom);
    if (!layout.postfx) {
        rt->log<<"Postfx "<<ef::postfx_name(edit.effect)<<" pipeline unavailable"<<std::endl;
        return;
    }
    layout.postfxEffect=edit.effect;
    if (!rt->postfxTwins.fetch_add(1,std::memory_order_relaxed) || ++rt->metrics.postfxBuilt<=4)
        rt->log<<"Postfx "<<ef::postfx_name(edit.effect)<<" ready"<<std::endl;
}

VkPipeline game_pipeline(VkPipeline p) {
    if (!rt || !rt->postfxTwins.load(std::memory_order_relaxed)) return p;
    const auto it=rt->pipelines.find(p);
    if (it==rt->pipelines.end() || !it->second.postfx) return p;
    const auto &options=rt->scripts.options();
    const bool keep=it->second.postfxEffect!=ef::Postfx::RadialBlur || options.radialBlur;
    return keep?p:it->second.postfx;
}

VkResult VKAPI_CALL onCreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, u32 count,
        const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *a, VkPipeline *out) {
    auto selected=cache;
    if (!a && d==active.load()) {
        if (!cache) selected=rt->graphicsCache.select(nullptr,{info,count});
        else {
            // Do not queue pipeline creation behind a busy recording
            // thread. Release the registry before entering the driver.
            std::shared_lock read(rt->guard,std::try_to_lock);
            if (read.owns_lock() && d==active.load())
                selected=rt->graphicsCache.edited(cache,{info,count},rt->desc);
        }
    }
    const auto start=std::chrono::steady_clock::now();
    auto r = api.CreateGraphicsPipelines(d, selected, count, info, a, out);
    if (!track_meshes.load() || d != active.load() || r != VK_SUCCESS) return r;
    const auto driver=std::chrono::steady_clock::now()-start;
    std::unique_lock lock(rt->guard);
    rt->graphicsCache.recorded(selected);
    auto &frame=rt->metrics.currentPipelines;
    const auto ns=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(driver).count());
    u32 edited=0;
    Timing::Measure setup{rt->metrics.graphicsSetup,&frame.setup};
    for (u32 i = 0; i < count; ++i) {
        if (!out[i] || !info[i].pVertexInputState) continue;
        auto &input = *info[i].pVertexInputState;
        GraphicsPipeline layout{};
        layout.restore=RestorePipeline::inspect(info[i],++rt->nextResource);
        std::shared_ptr<RenderPass> pass;
        auto found=rt->desc.passes.find(info[i].renderPass);
        if (found!=rt->desc.passes.end() && info[i].subpass<found->second->subpasses.size()) {
            pass=found->second;
            layout.targets=pass->subpasses[info[i].subpass];
        }
        layout.colour=ColourOutput::inspect(info[i],layout.targets.colors);
        if (const auto *depth=info[i].pDepthStencilState;depth && (!layout.targets.known || layout.targets.depth)) {
            layout.depthTest=depth->depthTestEnable;
            layout.depthWrite=depth->depthWriteEnable;
            layout.depthCompare=depth->depthCompareOp;
            layout.stencil=depth->stencilTestEnable;
        }
        auto li=rt->layouts.find(info[i].layout);
        if (li!=rt->layouts.end()) layout.layout=li->second;
        for (u32 stage=0;stage<info[i].stageCount;++stage) {
            auto &desc=info[i].pStages[stage];
            auto it=rt->desc.shaders.find(desc.module);
            if (it==rt->desc.shaders.end()) continue;
            if (desc.stage==VK_SHADER_STAGE_VERTEX_BIT) layout.vs=it->second;
            if (desc.stage==VK_SHADER_STAGE_FRAGMENT_BIT) {
                layout.ps=it->second;
                auto pixel=rt->desc.graphicsShaders.find(desc.module);
                if (pixel!=rt->desc.graphicsShaders.end()) layout.pixelSource=pixel->second;
            }
        }
        // A storage descriptor can be visible to both stages. A write in
        // either stage invalidates any CPU comparison with the last upload.
        auto check_shared=[](auto &stage,const auto &other) {
            for (auto &r:stage.t) if (r.readOnly)
                for (const auto &b:other.bindings)
                    if (b.set==r.set && b.binding==r.binding && !b.readOnly) r.readOnly=false;
        };
        check_shared(layout.vs,layout.ps);
        check_shared(layout.ps,layout.vs);
        auto sharedSlot=[&](int slot) {
            if (slot<0 || size_t(slot)>=layout.ps.t.size()) return false;
            const auto &r=layout.ps.t[slot];
            // A descriptor swap changes the vertex stage too when the
            // shaders share this binding. Only a single-load rewrite is safe there.
            return std::any_of(layout.vs.t.begin(),layout.vs.t.end(),[&](const auto &v) {
                return r.set==v.set && r.binding==v.binding;
            });
        };
        if (!layout.ps.singleRainSample && sharedSlot(layout.ps.rainSlot)) layout.ps.rainSlot=-1;
        if (sharedSlot(layout.ps.discardSlot)) layout.ps.discardSlot=-1;
        if (layout.pixelSource && layout.pixelSource->visibilityEdit) ++edited;
        if (auto *dynamic = info[i].pDynamicState) {
            for (u32 k = 0; k < dynamic->dynamicStateCount; ++k) {
                auto s = dynamic->pDynamicStates[k];
                const bool knownRaster=layout.raster.add(s);
                const u32 benign=benign_dynamic(s);
                layout.benignDynamic|=benign;
                if (!knownRaster && !benign && s!=VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) layout.otherDynamic=true;
                if (s==VK_DYNAMIC_STATE_BLEND_CONSTANTS) layout.dynamicBlend=true;
                if (s==VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE) layout.dynamicStride=true;
                if (s==VK_DYNAMIC_STATE_VERTEX_INPUT_EXT) layout.fixed=false;
                if (s==VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE) layout.dynamicDepth|=1u<<ef::SampledDepth::Test;
                if (s==VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE) layout.dynamicDepth|=1u<<ef::SampledDepth::Write;
                if (s==VK_DYNAMIC_STATE_DEPTH_COMPARE_OP) layout.dynamicDepth|=1u<<ef::SampledDepth::Compare;
                if (s==VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE) layout.dynamicDepth|=1u<<ef::SampledDepth::Stencil;
            }
        }
        for (u32 j = 0; j < input.vertexBindingDescriptionCount; ++j) {
            auto &b = input.pVertexBindingDescriptions[j];
            if (b.inputRate==VK_VERTEX_INPUT_RATE_INSTANCE) continue;
            if (b.binding>=layout.stride.size()) {layout.fixed=false;continue;}
            layout.perVertex[b.binding]=true;
            layout.stride[b.binding]=b.stride;
        }
        layout.historyStream=layout.perVertex[0] && layout.perVertex[3] && ef::HistoryStreams::mirrored(
            std::span(input.pVertexAttributeDescriptions,input.vertexAttributeDescriptionCount),3,0);
        rt->link_shaders(layout);
        if (layout.fixed) plan_variants(info[i],cache,layout,pass);
        if (layout.pixelSource && layout.pixelSource->postfx) build_postfx(info[i],cache,layout);
        if (layout.pixelSource && layout.pixelSource->scene && hdr_wanted()) build_scene_twins(info[i],cache,layout);
        rt->pipelines[out[i]] = std::move(layout);
    }
    frame.record_driver(ns,count,edited,cache!=nullptr,selected!=cache);
    return r;
}
// Capture rows name compute programs by their module hash and bindings.
VkResult VKAPI_CALL onCreateComputePipelines(VkDevice d,VkPipelineCache cache,u32 count,
        const VkComputePipelineCreateInfo *info,const VkAllocationCallbacks *a,VkPipeline *out) {
    const auto result=api.CreateComputePipelines(d,cache,count,info,a,out);
    if (d!=active.load() || !out) return result;
    try {
        std::unique_lock lock(rt->guard);
        for (u32 i=0;i<count;++i) {
            if (!out[i]) continue;
            auto &entry=rt->computePipelines[out[i]];
            entry={};
            const auto shader=rt->desc.shaders.find(info[i].stage.module);
            if (shader!=rt->desc.shaders.end() && shader->second.stage==VK_SHADER_STAGE_COMPUTE_BIT) entry.cs=shader->second;
            const auto words=rt->desc.computeShaders.find(info[i].stage.module);
            if (words!=rt->desc.computeShaders.end()) entry.words=words->second;
        }
    } catch (...) {}
    return result;
}
void VKAPI_CALL onDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    if (track_meshes.load() && d == active.load()) {
        std::unique_lock lock(rt->guard);
        auto it=rt->pipelines.find(p);
        if (it!=rt->pipelines.end()) {
            forget_uv_source(it->second);
            forget_capture(p);
            if (it->second.postfx) rt->postfxTwins.fetch_sub(1,std::memory_order_relaxed);
            forget_scene_twins(it->second);
            it->second.release_variants(d);
            rt->pipelines.erase(it);
        } else {
            rt->computePipelines.erase(p);
            // A destroyed compute program must not be bound again.
            if (rt->hunting.traces_compute())
                for (auto &[_,state]:rt->commands)
                    if (state.compute && state.compute->pipeline==p) state.compute->pipeline=nullptr;
        }
    }
    api.DestroyPipeline(d, p, a);
}
} // namespace ef::vk
