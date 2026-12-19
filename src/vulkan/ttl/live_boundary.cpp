#include "live_device.h"
#include "vulkan/analysis/indirect_capture.h"
#include "vulkan/hooks.h"
#include "vulkan/draw/hdr_twin.h"
#include "vulkan/runtime_state.h"

namespace ef::vk {
namespace {
bool watching() {
    return active.load(std::memory_order_relaxed) && rt->watchRestore.load(std::memory_order_relaxed) &&
           rt->watchDepthCopy.load(std::memory_order_relaxed);
}

bool registered(VkImageView view,uint64_t stamp,VkImage image,ttl::Image expected) {
    auto v=rt->desc.imageViews.find(view);
    auto i=rt->desc.images.find(image);
    return v!=rt->desc.imageViews.end() && i!=rt->desc.images.end() &&
        v->second.serial==stamp && v->second.image==image && i->second.serial==expected.serial &&
        v->second.format==expected.format && v->second.level==expected.mip && v->second.layer==expected.layer;
}

template<class Barrier>
void transitions(VkCommandBuffer cmd,u32 count,const Barrier *images) {
    if (!count || !images || !watching()) return;
    std::unique_lock lock(rt->guard);
    auto it=rt->recordings.find(cmd);
    if (it==rt->recordings.end() || !it->second.pending) return;
    auto &p=*it->second.pending;
    if (p.rejected || p.submitted) return;
    for (const auto &barrier:std::span(images,count)) {
        const auto image=barrier.image;
        if (image!=p.depthImage && image!=p.colourImage) {
            for (const auto &[_,borrowed]:p.samples) if (image==borrowed.image) {p.reject();return;}
            continue;
        }
        const bool depth=image==p.depthImage;
        const auto &part=depth?p.depth:p.colour;
        const auto &r=barrier.subresourceRange;
        if (part.mip<r.baseMipLevel || part.layer<r.baseArrayLayer ||
            part.mip-r.baseMipLevel>=r.levelCount || part.layer-r.baseArrayLayer>=r.layerCount) continue;
        auto &layout=depth?p.depthLayout:p.colourLayout;
        if (!p.litEnded || barrier.pNext || barrier.srcQueueFamilyIndex!=barrier.dstQueueFamilyIndex ||
            !(r.aspectMask&(depth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT)) ||
            barrier.oldLayout!=layout) {p.reject();return;}
        layout=barrier.newLayout;
        if (!ttl::StoredTargets{p.colourLayout,p.depthLayout}.available()) {p.reject();return;}
    }
}

bool composite(VkCommandBuffer cmd,const CommandState &s,ttl::Pending &p) {
    if (!rt->transparency || !s.passScope.direct || p.copyPass!=s.passScope.serial ||
        p.copyRevision!=s.restore.revision || p.epoch!=s.restore.epoch || !p.litEnded ||
        !registered(p.colourView,p.colourStamp,p.colourImage,p.colour) ||
        !registered(p.depthView,p.depthStamp,p.depthImage,p.depth) || !p.current(rt->desc)) return false;
    ttl::BatchTarget target;
    if (!rt->transparency->target(p,target)) return false;
    ttl::LiveBindings live{rt->recordings,rt->commands,rt->pipelines,rt->desc,rt->buffers,
                           rt->uniformRefAlignment,rt->storageRefAlignment};
    return p.submit(live,target,api);
}
}

void mark_copy(VkCommandBuffer cmd,CommandState &s,const VkDescriptorImageInfo &src) noexcept {
    auto found=rt->recordings.find(cmd);
    if (found==rt->recordings.end() || !found->second.pending) return;
    auto &p=*found->second.pending;
    const auto &pass=s.passScope;
    if (p.rejected || p.submitted || !p.litEnded || p.frame!=rt->frame ||
        p.epoch!=s.restore.epoch || p.litPass+1!=pass.serial || !pass.direct ||
        pass.area.offset.x || pass.area.offset.y || pass.area.extent.width!=p.colour.width ||
        pass.area.extent.height!=p.colour.height || src.imageView!=p.depthView ||
        src.imageLayout!=p.depthLayout) {p.reject();return;}
    p.copyPass=pass.serial;
    p.copyRevision=s.restore.revision;
}

void retire_transparency(Recording &record) noexcept {
    if (!record.pending) return;
    if (!record.pending->submitted) rt->metrics.ttlKept+=record.pending->fallback.size();
    record.pending.reset();
}

void finish_pass(VkCommandBuffer cmd,bool probe) noexcept {
    const bool transparency=watching();
    const bool live=active.load(std::memory_order_relaxed);
    const bool sample=probe && has_indirect_samples() && live && rt->hunting.reads_arguments();
    const bool measure=probe && live && has_luminance_requests();
    const bool scene=live && scene_twins_live();
    if (!transparency && !sample && !measure && !scene) return;
    std::unique_lock lock(rt->guard);
    auto record=rt->recordings.find(cmd);
    if (record==rt->recordings.end()) return;
    if ((sample && record->second.arguments) || (measure && record->second.luminance)) {
        const auto it=rt->commands.find(cmd);
        if (it!=rt->commands.end()) {
            if (sample) finish_indirect(cmd,record->second,it->second);
            if (measure) finish_luminance(cmd,record->second,it->second);
        }
    }
    if (scene && record->second.scene) {
        const auto it=rt->commands.find(cmd);
        if (it!=rt->commands.end()) finish_scene(cmd,record->second,it->second);
    }
    if (!transparency || !record->second.pending) return;
    auto &owner=record->second.pending;
    if (owner->submitted) return;
    if (owner->rejected) {retire_transparency(record->second);return;}
    const auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end() && owner->frame==rt->frame && owner->epoch==state->second.restore.epoch) {
        auto &s=state->second;
        if (!owner->litEnded && owner->litPass==s.passScope.serial) {owner->litEnded=true;return;}
        try {
            if (composite(cmd,s,*owner)) {
                rt->metrics.ttlCommitted+=owner->tickets.size();
                return;
            }
        } catch (...) { /* No draw is suppressed until the final check succeeds. */ }
    }
    retire_transparency(record->second);
}

void onCmdEndRenderPass(PFN_vkCmdEndRenderPass next,VkCommandBuffer cmd) {
    next(cmd);
    finish_pass(cmd);
}
void onCmdEndRendering(PFN_vkCmdEndRendering next,VkCommandBuffer cmd) {
    next(cmd);
    finish_pass(cmd);
}
void onCmdEndRenderPass2(PFN_vkCmdEndRenderPass2 next,VkCommandBuffer cmd,const VkSubpassEndInfo *end) {
    if (!end || end->pNext) invalidateReplay(cmd);
    next(cmd,end);
    finish_pass(cmd,end && !end->pNext);
}
void onCmdPipelineBarrier(PFN_vkCmdPipelineBarrier next,VkCommandBuffer cmd,VkPipelineStageFlags src,
    VkPipelineStageFlags dst,VkDependencyFlags flags,u32 memoryCount,const VkMemoryBarrier *memory,
    u32 bufferCount,const VkBufferMemoryBarrier *buffers,u32 imageCount,const VkImageMemoryBarrier *images) {
    transitions(cmd,imageCount,images);
    next(cmd,src,dst,flags,memoryCount,memory,bufferCount,buffers,imageCount,images);
}
void onCmdPipelineBarrier2(PFN_vkCmdPipelineBarrier2 next,VkCommandBuffer cmd,const VkDependencyInfo *info) {
    if (info && info->pNext) invalidateReplay(cmd);
    if (info) transitions(cmd,info->imageMemoryBarrierCount,info->pImageMemoryBarriers);
    next(cmd,info);
}
} // namespace ef::vk
