#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "textures.h"
#include "vulkan/analysis/hunting.h"
#include <bit>
#include <algorithm>
#include <cstring>

namespace ef::vk {
VkResult VKAPI_CALL onCreateImage(VkDevice d,const VkImageCreateInfo *info,const VkAllocationCallbacks *a,VkImage *image) {
    auto r=api.CreateImage(d,info,a,image);
    if (r==VK_SUCCESS && d==active.load() && info->imageType==VK_IMAGE_TYPE_2D &&
        (info->usage&(VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
        std::unique_lock lock(rt->guard);
        ++rt->desc.imageRevision;
        auto &entry=rt->desc.images[*image];
        entry={info->extent.width,info->extent.height,info->mipLevels,ef::dxgi_format(info->format),0,++rt->nextResource};
        entry.layers=info->arrayLayers;
        entry.singleSample=info->samples==VK_SAMPLE_COUNT_1_BIT;
        entry.sampleable=(info->usage&VK_IMAGE_USAGE_SAMPLED_BIT)!=0;
        entry.sampledUpload=info->arrayLayers==1 && entry.singleSample &&
            (info->usage&VK_IMAGE_USAGE_SAMPLED_BIT) && !(info->usage&(VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT));
    }
    return r;
}
VkResult VKAPI_CALL onCreateImageView(VkDevice d,const VkImageViewCreateInfo *info,const VkAllocationCallbacks *a,VkImageView *view) {
    auto r=api.CreateImageView(d,info,a,view);
    const auto &range=info->subresourceRange;
    if (r==VK_SUCCESS && d==active.load() && (info->viewType==VK_IMAGE_VIEW_TYPE_2D ||
        (info->viewType==VK_IMAGE_VIEW_TYPE_2D_ARRAY && (range.aspectMask&(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT))))) {
        std::unique_lock lock(rt->guard);
        ++rt->desc.imageRevision;
        rt->desc.imageViews[*view]={info->image,ef::dxgi_format(info->format),range.baseMipLevel,
            ++rt->nextResource,range.baseArrayLayer,range.layerCount,range.levelCount,info->components};
    }
    return r;
}
static void invalidate(DescriptorState::ImageInfo::Level &level) {
    if (const auto saved=level.retained.lock()) rt->desc.obsoleteBytes+=saved->size();
    level={};
}
void VKAPI_CALL onDestroyImage(VkDevice d,VkImage img,const VkAllocationCallbacks *a) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        if (auto it=rt->desc.images.find(img);it!=rt->desc.images.end()) {
            ++rt->desc.imageRevision;
            for (auto &level:it->second.uploads) invalidate(level);
            rt->desc.images.erase(it);
        }
    }
    api.DestroyImage(d,img,a);
}
void VKAPI_CALL onDestroyImageView(VkDevice d,VkImageView v,const VkAllocationCallbacks *a) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        ++rt->desc.imageRevision;
        rt->desc.imageViews.erase(v);
    }
    api.DestroyImageView(d,v,a);
}
// Most uploads need only a location and checksum. Retain a bounded window
// of data for extents that active compute scripts capture from the game.
static constexpr size_t retentionBudget=128ull<<20;
static void retain_upload(VkImage image,u32 mip,DescriptorState::ImageInfo::Level &level,std::shared_ptr<const ef::Bytes> bytes) {
    auto &cache=rt->desc;
    // Reclaim overwritten/destroyed entries before evicting a live source.
    // Compare ownership as handles can be recycled between streaming bursts.
    if (cache.obsoleteBytes && cache.retainedBytes+bytes->size()>retentionBudget) {
        std::erase_if(cache.retained,[&](const auto &item) {
            const auto it=cache.images.find(item.image);
            if (it!=cache.images.end() && item.mip<it->second.uploads.size() &&
                it->second.uploads[item.mip].retained.lock()==item.bytes) return false;
            cache.retainedBytes-=item.bytes->size();
            cache.reclaimedBytes+=item.bytes->size();
            return true;
        });
        cache.obsoleteBytes=0;
    }
    while (!cache.retained.empty() && cache.retainedBytes+bytes->size()>retentionBudget) {
        cache.retainedBytes-=cache.retained.front().bytes->size();
        cache.retained.pop_front();
    }
    level.retained=bytes;
    cache.retainedBytes+=bytes->size();
    cache.retained.push_back({image,mip,std::move(bytes)});
    ++cache.retainedUploads;
}
bool original_pixels(VkImageView handle,uint64_t serial,uint64_t revision,ef::ImagePixels *out) {
    auto vi=rt->desc.imageViews.find(handle);
    if (vi==rt->desc.imageViews.end() || vi->second.serial!=serial) return false;
    const auto &view=vi->second;
    auto meta=rt->desc.images.find(view.image);
    if (meta==rt->desc.images.end()) return false;
    const auto &im=meta->second;
    if (im.revision!=revision || !im.sampledUpload || view.level>=im.mips) return false;
    if (im.uploads.empty()) {++rt->desc.pendingSources;return false;}
    const auto levels=std::min(view.levels,im.mips-view.level);
    for (u32 j=0;j<levels;++j) {
        const auto &level=im.uploads[view.level+j];
        if (!level.retained.expired()) continue;
        if (!level.buffer) {++rt->desc.pendingSources;return false;}
        auto src=rt->buffers.find(level.buffer);
        if (src==rt->buffers.end() || src->second.serial!=level.serial) {++rt->desc.missingStaging;return false;}
    }
    if (!out) return true;
    out->format=ef::image_format(view.format?view.format:im.format);
    out->components=view.components;
    out->width=std::max(1u,im.width>>view.level);out->height=std::max(1u,im.height>>view.level);
    if (!ef::plan_levels(*out,levels)) return false;
    for (u32 j=0;j<levels;++j) {
        auto &level=meta->second.uploads[view.level+j];
        const auto &dst=out->levels[j];
        const auto size=ef::image_bytes(out->format,dst.imageExtent.width,dst.imageExtent.height);
        auto target=out->bytes.data()+dst.bufferOffset;
        if (auto saved=level.retained.lock()) {
            if (saved->size()!=size) return false;
            std::memcpy(target,saved->data(),size);
            ++rt->desc.retainedHits;
            continue;
        }
        auto data=mapped_bytes({level.buffer,level.offset},size);
        if (data.size()!=size) return false;
        ef::copy_mapped(target,data.data(),size);
        if (ef::crc32c(target,size)!=level.crc) {
            // A recycled staging range is no longer a trustworthy source.
            // Do not keep rereading it on every draw until the next upload.
            level={};
            ++rt->desc.staleUploads;
            return false;
        }
    }
    ++rt->metrics.gameImagesRead;
    return true;
}
static void track_texture_upload(VkBuffer buffer,VkImage image,u32 count,const auto *copies) {
    if (!active.load()) return;
    std::unique_lock lock(rt->guard);
    auto found=rt->desc.images.find(image);
    if (found==rt->desc.images.end() || !found->second.format) return;
    auto &im=found->second;
    auto source=rt->buffers.find(buffer);
    ++im.revision;
    // A streamed view can start at a matching sublevel. Retain that level
    // and its tail, without copying the larger levels of the backing image.
    u32 keepFrom=im.mips;
    ++rt->desc.imageRevision;
    if (im.sampledUpload) for (u32 i=0;i<im.mips;++i) {
        if (rt->scripts.reads_game_texture(std::max(1u,im.width>>i),std::max(1u,im.height>>i))) {
            keepFrom=i;
            break;
        }
    }
    for(u32 i=0;i<count;++i) {
        const auto &c=copies[i];
        const auto level=c.imageSubresource.mipLevel;
        if (level>=im.mips) continue;
        if (!level) im.hash=0;
        if (!im.uploads.empty()) invalidate(im.uploads[level]);
        if (level && !im.sampledUpload) continue;
        const auto width=std::max(1u,im.width>>level),height=std::max(1u,im.height>>level);
        if (c.imageOffset.x || c.imageOffset.y || c.imageOffset.z ||
            (c.bufferRowLength && c.bufferRowLength!=width) ||
            c.imageExtent.width!=width || c.imageExtent.height!=height) continue;
        const auto size=ef::image_bytes(ef::image_format(im.format),width,height);
        if (!size || source==rt->buffers.end()) continue;
        auto data=mapped_bytes({buffer,c.bufferOffset},size);
        if (data.size()!=size) continue;
        // EFMI's matching hash uses the top-level prefix and description.
        // Preserve that hash separately from the full upload checksum.
        Timing::Measure timer{rt->metrics.textureHashCost};
        const auto prefix=level?size:std::min<size_t>(size_t(width)*height,size);
        rt->metrics.textureHashBytes+=im.sampledUpload?size:prefix;
        std::shared_ptr<ef::Bytes> saved;
        if (level>=keepFrom && size<=retentionBudget) {
            saved=std::make_shared<ef::Bytes>(size);
            ef::copy_mapped(saved->data(),data.data(),size);
        }
        auto crc=saved?ef::crc32c(saved->data(),prefix):ef::mapped_crc(data.data(),prefix);
        if (!level) {
            const u32 desc[]{width,height,im.mips,1,im.format,1,0,0,8,0,0};
            im.hash=ef::crc32c(desc,sizeof(desc),crc);
        }
        if (!im.sampledUpload) continue;
        if (size>prefix) crc=saved?ef::crc32c(saved->data()+prefix,size-prefix,crc):
            ef::mapped_crc(data.data()+prefix,size-prefix,crc);
        if (im.uploads.empty()) im.uploads.resize(im.mips);
        auto &upload=im.uploads[level];
        upload={buffer,source->second.serial,c.bufferOffset,crc};
        if (saved) retain_upload(image,level,upload,std::move(saved));
    }
}
void VKAPI_CALL onCmdCopyBufferToImage(VkCommandBuffer cmd,VkBuffer buffer,VkImage image,VkImageLayout layout,
        u32 count,const VkBufferImageCopy *copies) {
    track_texture_upload(buffer,image,count,copies);
    api.CmdCopyBufferToImage(cmd,buffer,image,layout,count,copies);
}
void onCmdCopyBufferToImage2(PFN_vkCmdCopyBufferToImage2 next,VkCommandBuffer cmd,const VkCopyBufferToImageInfo2 *i) {
    track_texture_upload(i->srcBuffer,i->dstImage,i->regionCount,i->pRegions);
    next(cmd,i);
}

// GPU writes supersede a preceding host upload. The staging allocation
// may still exist with its old contents, so checking it alone is insufficient.
static void discard_image_upload(VkImage image,u32 count,const auto *regions) {
    if (!active.load()) return;
    std::unique_lock lock(rt->guard);
    auto it=rt->desc.images.find(image);
    if (it==rt->desc.images.end() || !it->second.sampledUpload) return;
    auto &im=it->second;
    ++im.revision;
    ++rt->desc.imageRevision;
    for (u32 i=0;i<count;++i) {
        const auto &region=regions[i];
        u32 first,levels=1;
        if constexpr (requires {region.dstSubresource;}) first=region.dstSubresource.mipLevel;
        else {first=region.baseMipLevel;levels=region.levelCount;}
        if (!first) im.hash=0;
        if (first>=im.uploads.size()) continue;
        levels=std::min(levels,u32(im.uploads.size())-first);
        for (u32 j=0;j<levels;++j) invalidate(im.uploads[first+j]);
    }
}
void onCmdClearColorImage(PFN_vkCmdClearColorImage next,VkCommandBuffer cmd,VkImage image,VkImageLayout layout,
    const VkClearColorValue *value,u32 count,const VkImageSubresourceRange *ranges) {
    discard_image_upload(image,count,ranges);
    record_transfer(cmd,"clear",nullptr,image);
    next(cmd,image,layout,value,count,ranges);
}
void onCmdCopyImage(PFN_vkCmdCopyImage next,VkCommandBuffer cmd,VkImage src,VkImageLayout from,
    VkImage dst,VkImageLayout to,u32 count,const VkImageCopy *copies) {
    discard_image_upload(dst,count,copies);
    record_transfer(cmd,"copy",src,dst);
    next(cmd,src,from,dst,to,count,copies);
}
void onCmdBlitImage(PFN_vkCmdBlitImage next,VkCommandBuffer cmd,VkImage src,VkImageLayout from,
    VkImage dst,VkImageLayout to,u32 count,const VkImageBlit *copies,VkFilter filter) {
    discard_image_upload(dst,count,copies);
    record_transfer(cmd,"blit",src,dst);
    next(cmd,src,from,dst,to,count,copies,filter);
}
void onCmdResolveImage(PFN_vkCmdResolveImage next,VkCommandBuffer cmd,VkImage src,VkImageLayout from,
    VkImage dst,VkImageLayout to,u32 count,const VkImageResolve *copies) {
    discard_image_upload(dst,count,copies);
    record_transfer(cmd,"resolve",src,dst);
    next(cmd,src,from,dst,to,count,copies);
}
void onCmdCopyImage2(PFN_vkCmdCopyImage2 next,VkCommandBuffer cmd,const VkCopyImageInfo2 *i) {
    discard_image_upload(i->dstImage,i->regionCount,i->pRegions);
    record_transfer(cmd,"copy",i->srcImage,i->dstImage);
    next(cmd,i);
}
void onCmdBlitImage2(PFN_vkCmdBlitImage2 next,VkCommandBuffer cmd,const VkBlitImageInfo2 *i) {
    discard_image_upload(i->dstImage,i->regionCount,i->pRegions);
    record_transfer(cmd,"blit",i->srcImage,i->dstImage);
    next(cmd,i);
}
void onCmdResolveImage2(PFN_vkCmdResolveImage2 next,VkCommandBuffer cmd,const VkResolveImageInfo2 *i) {
    discard_image_upload(i->dstImage,i->regionCount,i->pRegions);
    record_transfer(cmd,"resolve",i->srcImage,i->dstImage);
    next(cmd,i);
}
} // namespace ef::vk
