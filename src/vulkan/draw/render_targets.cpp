#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "vulkan/resources/images.h"
#include <algorithm>

namespace ef::vk {
// Render targets are properties of a subpass or a dynamic rendering
// instance. A fragment shader can declare outputs that are not attached.
static void remember_pass(VkDevice device,VkRenderPass pass,const auto &info,auto create) {
    auto saved=std::make_shared<RenderPass>();
    saved->stored=ttl::StoredTargets::classic(info);
    saved->device=device;
    // Replicate the pass once while the complete subpass graph is valid.
    // All pipeline snapshots using this pass share the replica.
    if (create(device,&info,nullptr,&saved->replica)!=VK_SUCCESS) saved->replica=nullptr;
    auto &subpasses=saved->subpasses;
    subpasses.resize(info.subpassCount);
    for (u32 i=0;i<info.subpassCount;++i) {
        const auto &sub=info.pSubpasses[i];
        auto &targets=subpasses[i];
        targets.known=true;
        auto attach=[&](u32 slot,u32 index) {
            if (index>=info.attachmentCount) return;
            const auto format=info.pAttachments[index].format;
            targets.slots[slot]={index,ef::dxgi_format(format),format};
            if (slot==8) targets.depth=true;
            else targets.colors|=1u<<slot;
        };
        for (u32 j=0;j<sub.colorAttachmentCount && j<8;++j) attach(j,sub.pColorAttachments[j].attachment);
        if (sub.pDepthStencilAttachment) attach(8,sub.pDepthStencilAttachment->attachment);
    }
    std::unique_lock lock(rt->guard);
    rt->desc.passes[pass]=std::move(saved);
}
VkResult VKAPI_CALL onCreateRenderPass(VkDevice d,const VkRenderPassCreateInfo *i,const VkAllocationCallbacks *a,VkRenderPass *pass) {
    auto result=api.CreateRenderPass(d,i,a,pass);
    if (result==VK_SUCCESS && d==active.load()) remember_pass(d,*pass,*i,api.CreateRenderPass);
    return result;
}
VkResult onCreateRenderPass2(PFN_vkCreateRenderPass2 next,VkDevice d,const VkRenderPassCreateInfo2 *i,
                              const VkAllocationCallbacks *a,VkRenderPass *pass) {
    auto result=next(d,i,a,pass);
    if (result==VK_SUCCESS && d==active.load()) remember_pass(d,*pass,*i,next);
    return result;
}
void VKAPI_CALL onDestroyRenderPass(VkDevice d,VkRenderPass pass,const VkAllocationCallbacks *a) {
    if (d==active.load()) {std::unique_lock lock(rt->guard);rt->desc.passes.erase(pass);}
    api.DestroyRenderPass(d,pass,a);
}
VkResult VKAPI_CALL onCreateFramebuffer(VkDevice d,const VkFramebufferCreateInfo *i,const VkAllocationCallbacks *a,VkFramebuffer *fb) {
    auto result=api.CreateFramebuffer(d,i,a,fb);
    if (result==VK_SUCCESS && d==active.load()) {
        auto frame=std::make_shared<Framebuffer>();
        frame->extent={i->width,i->height};
        if (!(i->flags&VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && i->attachmentCount)
            frame->views.assign(i->pAttachments,i->pAttachments+i->attachmentCount);
        std::unique_lock lock(rt->guard);
        rt->desc.frames[*fb]=std::move(frame);
    }
    return result;
}
void VKAPI_CALL onDestroyFramebuffer(VkDevice d,VkFramebuffer fb,const VkAllocationCallbacks *a) {
    if (d==active.load()) {std::unique_lock lock(rt->guard);rt->desc.frames.erase(fb);}
    api.DestroyFramebuffer(d,fb,a);
}
void bind_framebuffer(CommandState &s,VkFramebuffer fb,const void *chain) {
    s.dynamicTargets.known=false;
    auto found=rt->desc.frames.find(fb);
    s.framebuffer=found==rt->desc.frames.end()?nullptr:found->second;
    if (!s.framebuffer || !s.framebuffer->views.empty()) return;
    for (auto *p=static_cast<const VkBaseInStructure *>(chain);p;p=p->pNext) {
        if (p->sType!=VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) continue;
        auto &info=*reinterpret_cast<const VkRenderPassAttachmentBeginInfo *>(p);
        if (!info.attachmentCount) break;
        s.framebuffer=std::make_shared<Framebuffer>(*s.framebuffer);
        s.framebuffer->views.assign(info.pAttachments,info.pAttachments+info.attachmentCount);
        break;
    }
}
static void begin_pass(VkCommandBuffer cmd,const VkRenderPassBeginInfo &info,bool direct) {
    if (!active.load()) return;
    std::unique_lock lock(rt->guard);
    auto &state=rt->commands[cmd];
    bind_framebuffer(state,info.framebuffer,info.pNext);
    const auto &features=rt->scripts.stats().features;
    const bool gated=features.poseDependencies || features.posePass;
    const bool store=direct && !info.pNext && rt->watchRaster.load(std::memory_order_relaxed);
    auto original=(store || gated)?rt->desc.passes.find(info.renderPass):rt->desc.passes.end();
    state.poseGates.begin(gated && direct && original!=rt->desc.passes.end() && original->second->subpasses.size()==1);
    ttl::StoredTargets stored{};
    if (store) {
        if (original!=rt->desc.passes.end()) stored=original->second->stored;
    }
    state.passScope.begin(stored,info.renderArea);
    state.probePass=state.probePrimary && direct && !info.pNext;
    state.measurePass=state.compute!=nullptr;
    state.passScope.direct=store && original!=rt->desc.passes.end() &&
        original->second->subpasses.size()==1;
}
void VKAPI_CALL onCmdBeginRenderPass(VkCommandBuffer cmd,const VkRenderPassBeginInfo *i,VkSubpassContents contents) {
    begin_pass(cmd,*i,contents==VK_SUBPASS_CONTENTS_INLINE);
    api.CmdBeginRenderPass(cmd,i,contents);
}
void onCmdBeginRenderPass2(PFN_vkCmdBeginRenderPass2 next,VkCommandBuffer cmd,
                           const VkRenderPassBeginInfo *i,const VkSubpassBeginInfo *subpass) {
    begin_pass(cmd,*i,subpass && subpass->contents==VK_SUBPASS_CONTENTS_INLINE);
    next(cmd,i,subpass);
}
void onCmdBeginRendering(PFN_vkCmdBeginRendering next,VkCommandBuffer cmd,const VkRenderingInfo *i) {
    if (active.load()) {
        std::unique_lock lock(rt->guard);
        auto &s=rt->commands[cmd];
        s.framebuffer.reset();
        s.poseGates.begin(!i->flags && !i->viewMask);
        s.passScope.begin(ttl::StoredTargets::dynamic(*i),i->renderArea);
        s.probePass=s.probePrimary && !i->flags && !i->pNext && !i->viewMask;
        // A suspended pass continues in another recording.
        s.measurePass=s.compute && !(i->flags&VK_RENDERING_SUSPENDING_BIT);
        s.passScope.direct=!i->flags && !i->viewMask && !i->pNext && i->layerCount==1 &&
            !i->pStencilAttachment && i->colorAttachmentCount==1 && i->pColorAttachments &&
            !i->pColorAttachments[0].pNext && !i->pColorAttachments[0].resolveMode;
        auto &targets=s.dynamicTargets;
        targets={};targets.known=true;
        s.dynamicExtent=i->renderArea.extent;
        auto attach=[&](u32 slot,VkImageView view) {
            if (!view) return;
            s.dynamicViews[slot]=view;
            targets.slots[slot].attachment=slot;
            if (slot==8) targets.depth=true;
            else targets.colors|=1u<<slot;
            auto it=rt->desc.imageViews.find(view);
            if (it==rt->desc.imageViews.end()) return;
            targets.slots[slot].format=it->second.format;
            if (slot) return;
            auto image=rt->desc.images.find(it->second.image);
            if (image==rt->desc.images.end()) return;
            s.dynamicExtent={std::max(1u,image->second.width>>it->second.level),std::max(1u,image->second.height>>it->second.level)};
        };
        for (u32 j=0;j<i->colorAttachmentCount && j<8;++j) attach(j,i->pColorAttachments[j].imageView);
        if (i->pDepthAttachment) attach(8,i->pDepthAttachment->imageView);
        if (!targets.depth && i->pStencilAttachment) attach(8,i->pStencilAttachment->imageView);
    }
    next(cmd,i);
}
static void track_depth(VkCommandBuffer cmd,ef::SampledDepth::Field field,int value) {
    if (!active.load() || (!rt->metrics.sampleStart.load(std::memory_order_relaxed) &&
                           !rt->watchRestore.load(std::memory_order_relaxed))) return;
    std::unique_lock lock(rt->guard);
    // Depth and stencil switches: replays lose their proof, the HDR scene pass keeps its own.
    if (auto it=rt->commands.find(cmd);it!=rt->commands.end()) it->second.restore.drop_replay();
    if (const auto start=rt->metrics.sampleStart.load()) rt->commands[cmd].depth.update(start,field,value);
}
void onCmdSetDepthTestEnable(PFN_vkCmdSetDepthTestEnable next,VkCommandBuffer cmd,VkBool32 v) {
    track_depth(cmd,ef::SampledDepth::Test,v!=0);
    next(cmd,v);
}
void onCmdSetDepthWriteEnable(PFN_vkCmdSetDepthWriteEnable next,VkCommandBuffer cmd,VkBool32 v) {
    track_depth(cmd,ef::SampledDepth::Write,v!=0);
    next(cmd,v);
}
void onCmdSetDepthCompareOp(PFN_vkCmdSetDepthCompareOp next,VkCommandBuffer cmd,VkCompareOp op) {
    track_depth(cmd,ef::SampledDepth::Compare,int(op));
    next(cmd,op);
}
void onCmdSetStencilTestEnable(PFN_vkCmdSetStencilTestEnable next,VkCommandBuffer cmd,VkBool32 v) {
    track_depth(cmd,ef::SampledDepth::Stencil,v!=0);
    next(cmd,v);
}
VkImageView attachment_view(const CommandState &s,const PassTargets &targets,u32 slot) {
    const auto index=targets.slots[slot].attachment;
    if (index==VK_ATTACHMENT_UNUSED) return {};
    if (s.dynamicTargets.known) return s.dynamicViews[slot];
    return s.framebuffer && index<s.framebuffer->views.size()?s.framebuffer->views[index]:VK_NULL_HANDLE;
}
ef::View target_view(const CommandState &s,const PassTargets &targets,u32 slot) {
    const auto &ref=targets.slots[slot];
    if (ref.attachment==VK_ATTACHMENT_UNUSED) return {};
    auto image=std::make_shared<ef::Data>();
    // An attachment is live GPU output, never a blank Mod allocation.
    image->gamePixels=[](ef::ImagePixels *){return false;};
    auto extent=s.dynamicTargets.known?s.dynamicExtent:s.framebuffer?s.framebuffer->extent:VkExtent2D{};
    image->width=extent.width;image->height=extent.height;image->image=true;
    image->format="dxgi"+std::to_string(ref.format);
    auto found=rt->desc.imageViews.find(attachment_view(s,targets,slot));
    if (found!=rt->desc.imageViews.end()) {
        const auto &view=found->second;
        auto meta=rt->desc.images.find(view.image);
        if (meta!=rt->desc.images.end()) image->layers=meta->second.layers;
        uint64_t serial=meta!=rt->desc.images.end()?meta->second.serial:0;
        if (!serial && slot<8 && !view.level && !view.layer && ref.format && ref.format==view.format) {
            for (const auto &[_,surface]:rt->surfaces) {
                if (surface.extent.width!=extent.width || surface.extent.height!=extent.height ||
                    (ref.native?surface.format!=ref.native:ef::dxgi_format(surface.format)!=ref.format)) continue;
                if ((serial=surface.serial(view.image))) break;
            }
        }
        if (serial) {
            image->identify_game_view(serial);
            image->imageViewSerial=view.serial;
        }
    }
    return {image,0,0,int16_t(400+slot)};
}
} // namespace ef::vk
