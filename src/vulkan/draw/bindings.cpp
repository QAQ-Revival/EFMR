#include "vulkan/runtime_state.h"
#include "vulkan/ttl/replay.h"
#include "packet.h"
#include "buffer_ref.h"
#include "vulkan/resources/textures.h"
#include "vulkan/resources/texel_views.h"
#include "vulkan/slot.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <memory_resource>

namespace ef::vk {
ef::View binding_view(const CommandState &s,const GraphicsPipeline &layout,std::string_view name) {
    const bool vs=name.starts_with("vs-");
    const auto &stage=vs?layout.vs:layout.ps;
    const bool cb=name.starts_with("vs-cb") || name.starts_with("ps-cb");
    const auto &regs=cb?stage.cb:stage.t;
    int i=slot_of(name,cb?(vs?"vs-cb":"ps-cb"):(vs?"vs-t":"ps-t"));
    if (i<0 || size_t(i)>=regs.size()) return {};
    using Slots=ef::DrawSlots;
    const auto source=Slots::source_slot(cb?(vs?Slots::VertexConstants:Slots::PixelConstants):
        (vs?Slots::VertexViews:Slots::PixelViews),i);
    auto &r=regs[i];
    u32 dynamicOffset=0;
    auto *entry=descriptor(s,r,dynamicOffset);
    if (!entry) return {};
    if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) return texel_source(s,r,*entry,source);
    if (entry->image.imageView) {
        auto vi=rt->desc.imageViews.find(entry->image.imageView);
        if (vi==rt->desc.imageViews.end()) return {};
        auto meta=rt->desc.images.find(vi->second.image);
        if (meta==rt->desc.images.end()) return {};
        auto image=std::make_shared<ef::Data>();
        image->identify_game_view(meta->second.serial);
        image->imageHash=meta->second.hash;
        image->imageViewSerial=vi->second.serial;
        const auto &view=vi->second;
        image->width=std::max(1u,meta->second.width>>view.level);
        image->height=std::max(1u,meta->second.height>>view.level);image->image=true;
        image->format="dxgi"+std::to_string(vi->second.format?vi->second.format:meta->second.format);
        image->mips=std::min(view.levels,meta->second.mips-view.level);
        image->layers=meta->second.layers;
        image->gamePixels=[handle=entry->image.imageView,id=view.serial,revision=meta->second.revision](ef::ImagePixels *out) {
            return original_pixels(handle,id,revision,out);
        };
        return {image,0,0,source};
    }
    auto &b=entry->buffer;
    if (!b.buffer) return {};
    auto length=cb && r.size?std::min<VkDeviceSize>(r.size,b.range):b.range;
    auto v=game_view({b.buffer,b.offset+dynamicOffset},length,cb?16:r.stride,source,&s);
    if (v.data && r.stride && r.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) v.data->structured=true;
    return v;
}

struct NewBinding {
    u32 minimum;
    const ef::View *view;
    const VkDescriptorImageInfo *gameImage{};
    bool readOnly{};
    VkDescriptorBufferInfo gameBuffer{};
    VkBufferView texel{};
    const Register *reg{};
    // A Mod texture bound to the game's own pixel shader as a material.
    bool material{};
};

static bool make_set(VkCommandBuffer cmd,const CommandState &s,u32 index,std::span<const NewBinding> changes,
                     BatchDraw &draw,VkPipelineLayout extended,PoseUploads *poses,u32 textureLimit) {
    if (index>=s.sets.size()) return false;
    auto &use=s.sets[index];
    auto it=rt->desc.sets.find(use.set);
    if (it==rt->desc.sets.end()) return false;
    auto &set=it->second;
    if (use.offsets.size()!=set.shape->dynamicCount) return false;
    auto &recording=rt->recordings[cmd];
    auto *replay=recording.replay.get();
    auto &bank=recording.setPools[set.shape->replica];
    auto &resolved=recording.scratch;
    resolved.clear();
    auto &made=draw.sets.emplace_back();
    made.slot=index;made.original=use.set;made.offsets=use.offsets;
    for (const auto &change:changes) {
        const auto slot=change.reg->binding;
        auto reject=[&] {draw.rejectedSlot=change.reg;return false;};
        auto b=set.shape->find(slot);
        if (!b || b->descriptorCount!=1) return reject();
        const auto &source=*change.view;
        auto &entry=resolved.emplace_back(slot,b->descriptorType);
        if (change.texel) {
            if (b->descriptorType!=VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) return reject();
            entry.texel=change.texel;
            entry.gameSerial=source.data->texelViewSerial;
            continue;
        }
        if (b->descriptorType==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || b->descriptorType==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            auto donor=set.values.find(b->first);
            if (donor==set.values.end()) return reject();
            if (change.gameImage) {
                entry.image=*change.gameImage;
                entry.gameSerial=source.data->imageViewSerial;
            } else {
                auto texture=rt->kernels.image(source,change.material?textureLimit:0);
                const auto *r=change.reg;
                if (!texture || !r || !r->sampled2D || !texture->compatible(r->uintImage,r->sintImage)) return reject();
                entry.image.imageView=texture->sampled(source.viewFormat);
                if (!entry.image.imageView) return reject();
                entry.image.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
                if (replay) replay->images.try_emplace(entry.image.imageView,texture);
                // Pin the exact image written, which may be a reduced material copy.
                recording.pins.push_back(std::move(texture));
            }
            entry.image.sampler=b->descriptorType==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER?donor->second.image.sampler:nullptr;
            continue;
        }
        if (!buffer_type(b->descriptorType)) return reject();
        const bool uniform=b->descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            b->descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        auto bytes=source.size();
        ef::View clipped;
        if (uniform && change.minimum && bytes>change.minimum) {
            clipped=source;
            bytes=clipped.length=change.minimum;
        }
        const auto &v=clipped.data?clipped:source;
        if (!bytes) return reject();
        if (change.gameBuffer.buffer && bytes>=change.minimum && bytes<=change.gameBuffer.range) {
            entry.buffer=change.gameBuffer;
            entry.buffer.range=bytes;
            entry.gameSerial=v.data->bufferSerial;
            if (dynamic(b->descriptorType)) made.offsets[b->dynamicFirst]=0;
            ++rt->metrics.directBufferRefs;
            rt->metrics.directBufferBytes+=bytes;
            continue;
        }
        const auto before=rt->metrics.streamBytes;
        auto special=poses?poses->bind(cmd,v,change.minimum,uniform || change.readOnly):std::nullopt;
        auto buffer=special?*special:snapshot(cmd,v,change.minimum,change.readOnly);
        if (!buffer.buffer) return reject();
        (uniform?rt->metrics.constantBytes:rt->metrics.storageBytes)+=rt->metrics.streamBytes-before;
        entry.buffer={buffer.buffer,buffer.offset,std::max<size_t>(change.minimum,bytes)};
        // A new record then only moves the offset of the bind command. The
        // replay checks upload ranges by descriptor, so leave those absolute.
        const bool relative=!replay && dynamic(b->descriptorType) && buffer.offset<=UINT32_MAX;
        if (relative) entry.buffer.offset=0;
        if (replay && !uniform && change.readOnly && !special)
            replay->storageUploads.emplace(buffer.buffer,buffer.offset,entry.buffer.range);
        if (dynamic(b->descriptorType)) made.offsets[b->dynamicFirst]=relative?u32(buffer.offset):0;
    }
    // Offsets belong to the bind command, not the set. Recompute them
    // above even when both the donor and all uploaded ranges are unchanged.
    if (!replay) for (const auto &built:bank.built) {
        if (!built.set || built.version!=set.version || built.replacements!=resolved) continue;
        made.replacement=built.set;
        ++rt->metrics.setsReused;
        return true;
    }
    if (!bank.remaining) {
        std::map<VkDescriptorType,u32> counts;
        for(auto &b:set.shape->bindings) counts[b.descriptorType]+=b.descriptorCount;
        std::vector<VkDescriptorPoolSize> sizes;
        constexpr u32 page=32;
        for (auto [type,n]:counts) if (n) sizes.push_back({type,n*page});
        VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        ci.maxSets=page;
        ci.poolSizeCount=static_cast<u32>(sizes.size());
        ci.pPoolSizes=sizes.data();
        if (api.CreateDescriptorPool(rt->device,&ci,nullptr,&bank.pool)!=VK_SUCCESS) return false;
        recording.descriptors.push_back(bank.pool);
        recording.pins.push_back(set.shape);
        bank.remaining=page;
    }
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool=bank.pool;
    alloc.descriptorSetCount=1;
    alloc.pSetLayouts=&set.shape->replica;
    if (api.AllocateDescriptorSets(rt->device,&alloc,&made.replacement)!=VK_SUCCESS) return false;
    --bank.remaining;
    // Only the update call reads these arrays. Larger layouts spill to the heap.
    alignas(std::max_align_t) std::byte scratch[1536];
    std::pmr::monotonic_buffer_resource arena(scratch,sizeof scratch);
    std::pmr::vector<VkCopyDescriptorSet> copies(&arena);
    std::pmr::vector<VkWriteDescriptorSet> writes(&arena);
    copies.reserve(set.shape->bindings.size()-resolved.size());
    writes.reserve(resolved.size());
    auto next=resolved.begin();
    for (auto &b:set.shape->bindings) {
        if (next==resolved.end() || next->binding!=b.binding) {
            VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
            copy.srcSet=use.set;copy.dstSet=made.replacement;
            copy.srcBinding=copy.dstBinding=b.binding;
            copy.descriptorCount=b.descriptorCount;
            copies.push_back(copy);
            continue;
        }
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet=made.replacement;write.dstBinding=b.binding;write.descriptorCount=1;
        write.descriptorType=b.descriptorType;
        if (next->texel) write.pTexelBufferView=&next->texel;
        else if (next->image.imageView) write.pImageInfo=&next->image;
        else write.pBufferInfo=&next->buffer;
        writes.push_back(write);
        ++next;
    }
    api.UpdateDescriptorSets(rt->device,u32(writes.size()),writes.data(),u32(copies.size()),copies.data());
    if (replay) replay->rememberSet(made.replacement,extended,index,set,resolved,bank.pool);
    auto &built=bank.built[bank.next++%bank.built.size()];
    built.set=made.replacement;
    built.version=set.version;
    built.replacements.swap(resolved);
    ++rt->metrics.setsBuilt;
    return true;
}
bool prepare_sets(VkCommandBuffer cmd,const CommandState &s,const GraphicsPipeline &layout,const ef::DrawSlots &slots,
                  BatchDraw &draw,PoseUploads *poses,u32 textureLimit) {
    // A packet typically edits only a few bindings. Keep a single ordered
    // run, usually appended in register order, instead of two levels of
    // tree nodes. Touched sets include those left unchanged by a failed REF.
    if (slots.bindings.empty()) return true;
    alignas(std::max_align_t) std::byte scratch[1536];
    std::pmr::monotonic_buffer_resource arena(scratch,sizeof scratch);
    std::pmr::vector<NewBinding> changes(&arena);
    changes.reserve(std::min(slots.bindings.size(),sizeof scratch/sizeof(NewBinding)));
    u32 touched=0;
    static_assert(std::tuple_size_v<decltype(s.sets)> <= 32);
    auto key=[](const Register &r) {return std::pair{r.set,r.binding};};
    for (const auto &[stage,i,v]:slots.bindings) {
        if (!ef::DrawSlots::changed(v,stage,i)) continue;
        const auto &regs=stage==ef::DrawSlots::VertexConstants?layout.vs.cb:
                         stage==ef::DrawSlots::PixelConstants?layout.ps.cb:
                         stage==ef::DrawSlots::VertexViews?layout.vs.t:layout.ps.t;
        if (i>=regs.size()) continue;
        auto &r=regs[i];
        VkBufferView texel{};
        if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
            if (!v.data || v.data->image) continue;
            texel=bind_texel(cmd,s,layout,stage,r,v);
            if (!texel) {draw.rejectedSlot=&r;return false;}
        } else if (!buffer_type(r.type)) {
            if (!v.data->image || (r.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
                r.type!=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) continue;
            // Mod uploads create single-sample 2D views. Another pass can
            // use the same register for a volume or array. Leave that slot
            // unchanged, just as for incompatible game view references below.
            if (v.original<0 && !v.data->imageViewSerial && !v.data->gamePixels &&
                r.descriptors==1 && !r.sampled2D && r.imageKind!=Register::Other) continue;
        }
        if (r.set>=s.sets.size()) return false;
        touched|=1u<<r.set;
        auto pos=changes.end();
        if (!changes.empty() && key(r)<=key(*changes.back().reg))
            pos=std::lower_bound(changes.begin(),changes.end(),key(r),
                [&](const NewBinding &b,auto k){return key(*b.reg)<k;});
        const bool existing=pos!=changes.end() && key(*pos->reg)==key(r);
        if (texel) {
            if (existing && pos->texel && pos->texel!=texel) {draw.rejectedSlot=&r;return false;}
            auto &entry=existing?*pos:*changes.emplace(pos);
            entry={0,&v};
            entry.reg=&r;
            entry.texel=texel;
            continue;
        }
        if (existing && stage==ef::DrawSlots::PixelConstants) {
            // D3D has independent stage slots. Vulkan can share a single
            // binding between stages. The vertex instance override must
            // survive a later pixel-stage window on that same binding.
            pos->minimum=std::max(pos->minimum,r.size);
            ++rt->metrics.sharedConstants;
            continue;
        }
        const VkDescriptorImageInfo *gameImage=nullptr;
        // Attachment views carry serials for target routing too, but are
        // not SRV donors. Preserve the existing unavailable-image fallback.
        if (v.original>=0 && v.original<=ef::DrawSlots::source_slot(ef::DrawSlots::PixelViews,127) &&
            v.data->imageViewSerial) {
            // A REF to another game slot retains its exact view (including
            // swizzles), not a newly allocated image of the same dimensions.
            // Only borrow an image still bound by the game for this draw.
            const bool pixel=v.original>=ef::DrawSlots::source_slot(ef::DrawSlots::PixelViews,0);
            const auto &src=pixel?layout.ps.t:layout.vs.t;
            const int slot=v.original-ef::DrawSlots::source_slot(pixel?ef::DrawSlots::PixelViews:ef::DrawSlots::VertexViews,0);
            if (slot<0 || size_t(slot)>=src.size()) continue;
            if (src[slot].dimension()!=r.dimension() || src[slot].uintImage!=r.uintImage ||
                src[slot].sintImage!=r.sintImage) continue;
            u32 dynamicOffset=0;
            const auto *entry=descriptor(s,src[slot],dynamicOffset);
            if (!entry) continue;
            auto it=rt->desc.imageViews.find(entry->image.imageView);
            if (it==rt->desc.imageViews.end() || it->second.serial!=v.data->imageViewSerial) continue;
            gameImage=&entry->image;
        }
        auto &change=existing?*pos:*changes.emplace(pos);
        change={r.size,&v,gameImage,r.readOnly};
        change.reg=&r;
        change.material=stage==ef::DrawSlots::PixelViews;
        if (v.data->bufferSerial && v.original>=0)
            change.gameBuffer=buffer_ref(s,layout,stage,r,v);
    }
    if (!touched) return true;
    if (!layout.layout) return false;
    rt->recordings[cmd].pins.push_back(layout.layout);
    draw.sets.reserve(draw.sets.size()+std::popcount(touched));
    std::span<const NewBinding> pending=changes;
    for (;touched;touched&=touched-1) {
        const auto index=u32(std::countr_zero(touched));
        size_t count=0;
        while (count<pending.size() && pending[count].reg->set==index) ++count;
        if (!make_set(cmd,s,index,pending.first(count),draw,layout.layout->extended,poses,textureLimit)) return false;
        pending=pending.subspan(count);
    }
    return true;
}
} // namespace ef::vk
