#include "vulkan/runtime_state.h"
#include "uid/service.h"
#include "text_shader.h"
#include "overlay_bindings.h"
#include "overlay_targets.h"
#include "menu_shader.h"
#include "vulkan/draw/custom_state.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace ef::vk {
static const OverlayPipeline &menu_pipeline(Surface &sc,const OverlayItem &item,const OverlayLayer *layer) {
    const auto extent=layer?VkExtent2D{layer->color.width,layer->color.height}:sc.extent;
    const auto format=layer?layer->color.format:sc.format;
    auto [it,added]=sc.pipelines.try_emplace({item.vertex,item.pixel,item.widget,item.textInstances!=0,
        item.style,format,extent.width,extent.height});
    if (!added) return it->second;
    auto d=rt->device;
    Interface vsIO,psIO;
    auto make=[&](const fs::path &path,VkShaderStageFlagBits stage)->VkShaderModule {
        std::string src;
        if (item.widget) src=ef::menuShader;
        else if (item.textInstances) src=ef::textShader;
        else if (!include_file(path,src)) return nullptr;
        std::string error;
        auto words=ef::compile_hlsl(src,stage,error);
        if (words.empty()) {rt->log<<"Menu shader: "<<error.substr(0,240)<<std::endl;return nullptr;}
        auto &io=stage==VK_SHADER_STAGE_VERTEX_BIT?vsIO:psIO;
        io=ef::reflect(words);
        if (!link_overlay(it->second,io,words,item.widget || item.textInstances)) return nullptr;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize=words.size()*4;info.pCode=words.data();
        VkShaderModule m;
        return api.CreateShaderModule(d,&info,nullptr,&m)==VK_SUCCESS?m:nullptr;
    };
    VkPipelineShaderStageCreateInfo stages[]={
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,make(item.vertex,VK_SHADER_STAGE_VERTEX_BIT),"main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,make(item.pixel,VK_SHADER_STAGE_FRAGMENT_BIT),"main"}
    };
    if (stages[0].module && stages[1].module && graphics_varyings(vsIO,psIO)) {
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        VkViewport viewport{0,float(extent.height),float(extent.width),-float(extent.height),0,1};
        VkRect2D scissor{{0,0},extent};
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vs.viewportCount=1;vs.pViewports=&viewport;vs.scissorCount=1;vs.pScissors=&scissor;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable=!layer;
        blend.srcColorBlendFactor=item.textInstances?VK_BLEND_FACTOR_ONE:VK_BLEND_FACTOR_SRC_ALPHA;
        blend.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount=1;cb.pAttachments=&blend;
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pi.stageCount=2;pi.pStages=stages;pi.pVertexInputState=&vi;pi.pInputAssemblyState=&ia;pi.pViewportState=&vs;
        pi.pRasterizationState=&rs;pi.pMultisampleState=&ms;pi.pColorBlendState=&cb;pi.layout=sc.layout;
        pi.renderPass=layer?layer->load:sc.pass;
        auto cache=rt->graphicsCache.handle;
        CustomState state;
        if (!item.style || state.apply(pi,*item.style,psIO,true,true)) {
            if (api.CreateGraphicsPipelines(d,cache,1,&pi,nullptr,&it->second.handle)!=VK_SUCCESS)
                it->second.handle=nullptr;
            else rt->graphicsCache.recorded(cache);
        }
    }
    for (auto &s:stages) if (s.module) api.DestroyShaderModule(d,s.module,nullptr);
    return it->second;
}

static bool private_layers_present(const std::vector<OverlayItem> &items) {
    return std::any_of(items.begin(),items.end(),[](const auto &item){return bool(item.target);});
}

bool record_layers(Surface &sc,SurfaceSlot &slot,const std::vector<OverlayItem> &items,bool privateOnly,
                   VkFramebuffer framebuffer) {
    auto d=rt->device;
    auto cmd=slot.command;
    slot.draws.clear();
    if (api.ResetCommandPool(d,slot.pool,0)!=VK_SUCCESS) return false;
    reset_recording(cmd,false);
    if (private_layers_present(items)) {
        if (!slot.targets) slot.targets=std::make_shared<OverlayTargets>();
        slot.targets->prepare(items);
    } else slot.targets.reset();
    const bool reusable=!privateOnly && !slot.targets;
    if (reusable) slot.draws.reserve(items.size());
    constexpr VkDescriptorType types[]={VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_SAMPLER};
    if (slot.sets.size()<items.size()) {
        const auto n=std::bit_ceil(u32(items.size()));
        const VkDescriptorPoolSize sizes[]={{types[0],n},{types[1],n*OverlayPipeline::capacity},{types[2],n}};
        VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pci.maxSets=n;pci.poolSizeCount=3;pci.pPoolSizes=sizes;
        std::vector<VkDescriptorSetLayout> layouts(n,sc.descriptors);
        std::vector<VkDescriptorSet> sets(n);
        VkDescriptorPool pool{};
        if (api.CreateDescriptorPool(d,&pci,nullptr,&pool)!=VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=pool;alloc.descriptorSetCount=n;alloc.pSetLayouts=layouts.data();
        if (api.AllocateDescriptorSets(d,&alloc,sets.data())!=VK_SUCCESS) {
            api.DestroyDescriptorPool(d,pool,nullptr);
            return false;
        }
        if (slot.descriptorPool) api.DestroyDescriptorPool(d,slot.descriptorPool,nullptr);
        slot.descriptorPool=pool;
        slot.sets=std::move(sets);
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (api.BeginCommandBuffer(cmd,&begin)!=VK_SUCCESS) return false;
    bool window=false,visible=false;
    auto start=[&](const OverlayLayer *layer,const std::array<float,4> *clear) {
        if (window && !layer) return;
        if (window) api.CmdEndRenderPass(cmd);
        VkClearValue value{};
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rp.renderPass=layer?(clear?layer->clear:layer->load):sc.pass;
        rp.framebuffer=layer?layer->framebuffer:framebuffer;
        rp.renderArea.extent=layer?VkExtent2D{layer->color.width,layer->color.height}:sc.extent;
        if (clear) {
            std::copy(clear->begin(),clear->end(),value.color.float32);
            rp.clearValueCount=1;rp.pClearValues=&value;
        }
        api.CmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
        window=!layer;
    };
    VkPipeline bound{};
    size_t index=0;
    for(const auto &item:items) {
        OverlayLayer *layer{};
        if (privateOnly && !item.target) return false;
        if (item.target) {
            const auto *entry=slot.targets->find(item.target.data.get());
            if (!entry || !entry->layer) {
                if (privateOnly) return false;
                continue;
            }
            layer=entry->layer;
            if (!item.count) {
                start(layer,&item.clearColor);
                api.CmdEndRenderPass(cmd);
                layer->ready=true;
                continue;
            }
            // A failed writer invalidates this layer until its next clear.
            if (!layer->ready) {
                if (privateOnly) return false;
                continue;
            }
            layer->ready=false;
        }
        const auto &program=menu_pipeline(sc,item,layer);
        const auto pipeline=program.handle;
        auto set=slot.sets[index++];
        const auto instances=item.textInstances?item.textInstances:item.instances;
        OverlayDraw draw{pipeline,item.count,instances,item.start,item.firstInstance};
        if (!pipeline || !bind_overlay(cmd,sc,set,program,item,slot.targets.get(),reusable?&draw:nullptr)) {
            if (privateOnly) return false;
            continue;
        }
        start(layer,nullptr);
        if (pipeline!=bound) api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,bound=pipeline);
        api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,sc.layout,0,1,&set,0,nullptr);
        api.CmdDraw(cmd,item.count,instances,item.start,item.firstInstance);
        if (reusable) slot.draws.push_back(draw);
        if (layer) {
            api.CmdEndRenderPass(cmd);
            layer->ready=true;
        } else visible=true;
    }
    if (window) api.CmdEndRenderPass(cmd);
    if (slot.draws.size()!=items.size()) slot.draws.clear();
    if (privateOnly && (!slot.targets || !slot.targets->publish(cmd))) return false;
    return api.EndCommandBuffer(cmd)==VK_SUCCESS && (privateOnly || visible);
}

// Recording, surface replacement and F10 take the registry before
// menuFlight. During these driver calls only the locked slot is touched.
// Drop menuFlight before reacquiring the registry, even on a failed submit.
// HDR owns additional encoder resources, so it retains the registry.
static void driver_call(std::unique_lock<std::shared_mutex> *registry,std::unique_lock<std::mutex> &flight,
                        Timing &cost,auto call) {
    if (registry) registry->unlock();
    const auto begin=std::chrono::steady_clock::now();
    call();
    const auto elapsed=std::chrono::steady_clock::now()-begin;
    if (registry) {
        flight.unlock();
        registry->lock();
    }
    cost.ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}

// A generated present can reacquire an image while the GPU is still
// reading its UBO. Prefer the completed primary, then an independent
// recording. Only a full pair needs a host wait, on the older submit.
void await_menu_image(const VkPresentInfoKHR &present,std::unique_lock<std::shared_mutex> &registry) {
    if (rt->scripts.overlay().empty() || uid::hud_hidden() || rt->mods.hidden()) return;
    const auto it=rt->surfaces.find(present.pSwapchains[0]);
    const auto index=present.pImageIndices[0];
    if (it==rt->surfaces.end() || index>=it->second.slots.size()) return;
    std::unique_lock flight(*it->second.menuFlight);
    auto &image=it->second.slots[index];
    auto &[primary,spare]=image.recordings;
    if (!primary.submitted) return;
    Timing::Measure timing{rt->metrics.menuCost};
    auto d=rt->device;
    const auto poll=[&](SurfaceSlot &slot) {
        if (!slot.submitted) return VK_SUCCESS;
        const auto result=api.WaitForFences(d,1,&slot.complete,VK_TRUE,0);
        if (result==VK_SUCCESS) slot.submitted=false;
        return result;
    };
    if (poll(primary)!=VK_TIMEOUT) return;
    auto *pending=&primary;
    // Private targets have their own memory budget. Never duplicate
    // them or the encoder's work on HDR stand-ins.
    if (!image.spareFailed && !it->second.standIns && !primary.draws.empty() &&
        !rt->reloadUI.load() && !private_layers_present(rt->scripts.overlay())) {
        if (!spare.complete && !make_overlay_slot(spare,it->second.family)) image.spareFailed=true;
        if (spare.complete) {
            const auto result=poll(spare);
            if (result==VK_SUCCESS) return;
            if (result==VK_TIMEOUT) {
                ++rt->metrics.menuSaturated;
                if (!image.lastWasSpare) pending=&spare;
            }
        }
    }
    driver_call(&registry,flight,rt->metrics.menuWait,[&] {
        if (api.WaitForFences(d,1,&pending->complete,VK_TRUE,UINT64_MAX)==VK_SUCCESS) pending->submitted=false;
    });
}

// The image fence has completed. For a window-only menu, all commands
// and descriptors remain valid if each draw has the same inputs apart
// from the UBO contents. Keep private render passes on the full path.
static bool refresh_layers(Surface &sc,SurfaceSlot &slot,const std::vector<OverlayItem> &items) {
    if (!slot.recordedFrame || slot.draws.size()!=items.size()) return false;
    for (size_t i=0;i<items.size();++i) {
        const auto &item=items[i];
        const auto &draw=slot.draws[i];
        if (item.target || !draw.params || draw.count!=item.count || draw.first!=item.start ||
            draw.instances!=(item.textInstances?item.textInstances:item.instances) ||
            draw.firstInstance!=item.firstInstance) return false;
        const auto &program=menu_pipeline(sc,item,nullptr);
        if (program.handle!=draw.pipeline || !same_overlay_images(draw,program,item)) return false;
    }
    for (size_t i=0;i<items.size();++i)
        std::memcpy(slot.draws[i].params,items[i].params.data(),sizeof(items[i].params));
    rt->metrics.streamBytes+=items.size()*sizeof(items.front().params);
    return true;
}

VkSemaphore paint(VkQueue queue,const VkPresentInfoKHR &present,std::unique_lock<std::shared_mutex> *registry) {
    const auto &items=rt->scripts.overlay();
    if (items.empty() || uid::hud_hidden() || rt->mods.hidden()) return {};
    Timing::Measure timer{rt->metrics.menuCost};
    auto surface=rt->surfaces.find(present.pSwapchains[0]);
    auto q=rt->queues.find(queue);
    if (surface==rt->surfaces.end() || q==rt->queues.end() || q->second>=rt->families.size() ||
        !(rt->families[q->second].queueFlags&VK_QUEUE_GRAPHICS_BIT)) return {};
    auto &sc=surface->second;
    auto d=rt->device;
    if (rt->reloadUI.exchange(false)) {
        for (auto &[_,target]:rt->surfaces) {
            std::lock_guard flight(*target.menuFlight);
            for (auto &image:target.slots) for (auto &slot:image.recordings) {
                if (slot.submitted && api.WaitForFences(d,1,&slot.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return {};
                slot.submitted=false;
                slot.recordedFrame=0;
                slot.draws.clear();
                slot.targets.reset();
                if (slot.command) reset_recording(slot.command,false);
            }
            for (auto &[_,pipeline]:target.pipelines) if (pipeline.handle) api.DestroyPipeline(d,pipeline.handle,nullptr);
            target.pipelines.clear();
        }
    }
    if (sc.failed) return {};
    if (!sc.pass && !make_surface(present.pSwapchains[0],sc,q->second)) {
        sc.failed=true;
        rt->log<<"Menu render pass initialization failed"<<std::endl;return {};
    }
    if (sc.family!=q->second || present.pImageIndices[0]>=sc.slots.size()) return {};
    std::unique_lock flight(*sc.menuFlight);
    auto &image=sc.slots[present.pImageIndices[0]];
    auto &[primary,spare]=image.recordings;
    // Recheck the live overlay after end_frame. A newly opened private
    // layer, F10 or a failed spare allocation must use the original path.
    const auto prepare=[&](SurfaceSlot &slot) {
        if (slot.submitted) {
            Timing::Measure wait{rt->metrics.menuWait};
            if (api.WaitForFences(d,1,&slot.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return false;
            slot.submitted=false;
        }
        if (slot.recordedFrame && slot.recordedFrame==rt->frame) {
            ++rt->metrics.menuReplays;
        } else if (refresh_layers(sc,slot,items)) {
            slot.recordedFrame=rt->frame;
            ++rt->metrics.menuRefreshes;
            ++rt->metrics.menuReplays;
        } else {
            slot.recordedFrame=0;
            if (!record_layers(sc,slot,items,false,image.framebuffer)) return false;
            if (&slot==&spare && slot.draws.empty()) return false;
            slot.recordedFrame=rt->frame;
            ++rt->metrics.menuRecordings;
        }
        return true;
    };
    bool useSpare=registry && primary.submitted && spare.complete && !spare.submitted &&
                  !image.spareFailed && !private_layers_present(items);
    if (useSpare && !prepare(spare)) {
        image.spareFailed=true;
        useSpare=false;
    }
    if (!useSpare && !prepare(primary)) return {};
    auto &slot=useSpare?spare:primary;
    if (rt->metrics.menuReplays && !rt->replayedOnce) {
        rt->log<<"Menu commands reused"<<std::endl;
        rt->replayedOnce=true;
    }
    if (api.ResetFences(d,1,&slot.complete)!=VK_SUCCESS) return {};
    std::vector<VkPipelineStageFlags> waits(present.waitSemaphoreCount,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount=present.waitSemaphoreCount;submit.pWaitSemaphores=present.pWaitSemaphores;
    submit.pWaitDstStageMask=waits.data();submit.commandBufferCount=1;submit.pCommandBuffers=&slot.command;
    submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&image.ready;
    const auto frame=rt->frame;
    const bool trace=rt->traceMenu!=0;
    VkSemaphore ready{};
    driver_call(registry,flight,rt->metrics.menuSubmit,[&] {
        if (api.QueueSubmit(queue,1,&submit,slot.complete)==VK_SUCCESS) {
            slot.submitted=true;
            image.lastWasSpare=useSpare;
            ready=image.ready;
        }
    });
    if (ready && useSpare) ++rt->metrics.menuSpare;
    if (trace && ready) rt->log<<"Menu present frame="<<frame<<" submitted"<<std::endl;
    return ready;
}
} // namespace ef::vk
