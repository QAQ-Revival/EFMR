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

bool record_layers(Surface &sc,SurfaceSlot &slot,const std::vector<OverlayItem> &items,bool privateOnly) {
    auto d=rt->device;
    auto cmd=slot.command;
    if (api.ResetCommandPool(d,slot.pool,0)!=VK_SUCCESS) return false;
    reset_recording(cmd,false);
    if (std::any_of(items.begin(),items.end(),[](const auto &item){return bool(item.target);})) {
        if (!slot.targets) slot.targets=std::make_shared<OverlayTargets>();
        slot.targets->prepare(items);
    } else slot.targets.reset();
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
        rp.framebuffer=layer?layer->framebuffer:slot.framebuffer;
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
        if (!pipeline || !bind_overlay(cmd,sc,set,program,item,slot.targets.get())) {
            if (privateOnly) return false;
            continue;
        }
        start(layer,nullptr);
        if (pipeline!=bound) api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,bound=pipeline);
        api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,sc.layout,0,1,&set,0,nullptr);
        api.CmdDraw(cmd,item.count,item.textInstances?item.textInstances:item.instances,item.start,item.firstInstance);
        if (layer) {
            api.CmdEndRenderPass(cmd);
            layer->ready=true;
        } else visible=true;
    }
    if (window) api.CmdEndRenderPass(cmd);
    if (privateOnly && (!slot.targets || !slot.targets->publish(cmd))) return false;
    return api.EndCommandBuffer(cmd)==VK_SUCCESS && (privateOnly || visible);
}

VkSemaphore paint(VkQueue queue,const VkPresentInfoKHR &present) {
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
            for (auto &slot:target.slots) {
                if (slot.submitted && api.WaitForFences(d,1,&slot.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return {};
                slot.recordedFrame=0;
                slot.targets.reset();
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
    auto &slot=sc.slots[present.pImageIndices[0]];
    if (slot.submitted && api.WaitForFences(d,1,&slot.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return {};
    slot.submitted=false;
    // Each swapchain image has its own framebuffer, uniform page and
    // descriptor sets. Extra presents for one game frame can use the same
    // commands after that specific image's previous submission completed.
    if (slot.recordedFrame!=rt->frame || !slot.recordedFrame) {
        slot.recordedFrame=0;
        if (!record_layers(sc,slot,items,false)) return {};
        slot.recordedFrame=rt->frame;
        ++rt->metrics.menuRecordings;
    } else {
        ++rt->metrics.menuReplays;
        if (!rt->replayedOnce) {
            rt->log<<"Menu commands reused"<<std::endl;
            rt->replayedOnce=true;
        }
    }
    if (api.ResetFences(d,1,&slot.complete)!=VK_SUCCESS) return {};
    std::vector<VkPipelineStageFlags> waits(present.waitSemaphoreCount,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount=present.waitSemaphoreCount;submit.pWaitSemaphores=present.pWaitSemaphores;
    submit.pWaitDstStageMask=waits.data();submit.commandBufferCount=1;submit.pCommandBuffers=&slot.command;
    submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&slot.ready;
    if (api.QueueSubmit(queue,1,&submit,slot.complete)!=VK_SUCCESS) return {};
    slot.submitted=true;
    if (rt->traceMenu) rt->log<<"Menu present frame="<<rt->frame<<" submitted"<<std::endl;
    return slot.ready;
}
} // namespace ef::vk
