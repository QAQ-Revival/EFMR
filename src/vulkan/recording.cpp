#include "vulkan/runtime_state.h"
#include "analysis/indirect_capture.h"
#include <algorithm>
#include <cstring>
#include <bit>

namespace ef::vk {
void reset_recording(VkCommandBuffer cmd, bool free) {
    auto it=rt->recordings.find(cmd);
    if (it==rt->recordings.end()) return;
    if (it->second.arguments) retire_indirect(it->second);
    if (it->second.luminance) retire_luminance(it->second);
    for (auto pool:it->second.descriptors) api.DestroyDescriptorPool(rt->device,pool,nullptr);
    it->second.descriptors.clear();
    for (const auto &[_,view]:it->second.texelViews) api.DestroyBufferView(rt->device,view,nullptr);
    it->second.texelViews.clear();
    it->second.replay.reset();
    retire_transparency(it->second);
    it->second.setPools.clear();
    it->second.effects={};
    it->second.scratch.clear();
    it->second.scene.reset();
    it->second.pins.clear();
    it->second.snapshots.clear();
    for (auto *pages:{&it->second.pages,&it->second.windows}) for (auto &p:*pages) {
        const auto history=p.ranges.memory();
        if (free) {
            api.UnmapMemory(rt->device,p.memory);
            api.DestroyBuffer(rt->device,p.buffer,nullptr);
            api.FreeMemory(rt->device,p.memory,nullptr);
        } else {
            p.ranges.rewind(p.slot!=0);
            p.used=0;
        }
        if (history) rt->mirrors.account(history,free?0:p.ranges.memory());
    }
    for (auto &entry:it->second.freeWindow) entry.second=0;
    if (free) rt->recordings.erase(it);
}

Bound stream(VkCommandBuffer cmd,std::span<const unsigned char> data,size_t minimum,bool compare) {
    if (data.empty() && !minimum) return {};
    auto &recording=rt->recordings[cmd];
    const size_t size=(std::max(minimum,data.size())+255)&~size_t(255);
    // Uniform bindings only. Palettes come in many sizes, and a page for each
    // would cost more memory than it saves in clearing.
    const bool window=minimum>=4096 && minimum<=65536 && data.size()<=minimum/8;
    auto &pages=window?recording.windows:recording.pages;
    auto put=[&](Page &p) {
        Bound b{p.buffer,p.used};
        const auto history=p.ranges.memory();
        const bool stable=compare && data.size()>=4096 && p.ranges.repeats(p.used,size);
        const auto budget=stable?rt->mirrors.allowance(rt->frame,history,data.size()):0;
        size_t saved{};
        const auto written=p.ranges.put(p.ptr,p.used,size,data,budget,&saved);
        if (history!=p.ranges.memory()) rt->mirrors.account(history,p.ranges.memory());
        rt->metrics.streamBytes+=written;
        rt->metrics.reusedZeros+=size-written-saved;
        rt->metrics.reusedBlocks+=saved;
        p.used+=size;
        return b;
    };
    size_t *first=nullptr;
    if (window) {
        auto &known=recording.freeWindow;
        auto it=std::find_if(known.begin(),known.end(),[&](const auto &entry){return entry.first==size;});
        if (it==known.end()) it=known.insert(known.end(),{size,0});
        first=&it->second;
    }
    for (size_t i=first?*first:0;i<pages.size();++i) {
        auto &p=pages[i];
        if ((window && p.slot!=size) || size>p.capacity-p.used) continue;
        if (first) *first=i;
        return put(p);
    }
    Page p;
    p.capacity=std::max<size_t>(size,1024*1024);
    if (window) p.slot=size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size=p.capacity;
    info.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    auto d=rt->device;
    if (api.CreateBuffer(d,&info,nullptr,&p.buffer)!=VK_SUCCESS) return {};
    VkMemoryRequirements r;
    api.GetBufferMemoryRequirements(d,p.buffer,&r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize=r.size;
    constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (u32 i=0;i<rt->memory.memoryTypeCount;++i) {
        if (!(r.memoryTypeBits & (1u<<i)) || (rt->memory.memoryTypes[i].propertyFlags&flags)!=flags) continue;
        ai.memoryTypeIndex=i;
        if (api.AllocateMemory(d,&ai,nullptr,&p.memory)!=VK_SUCCESS) continue;
        if (api.BindBufferMemory(d,p.buffer,p.memory,0)!=VK_SUCCESS ||
            api.MapMemory(d,p.memory,0,p.capacity,0,reinterpret_cast<void **>(&p.ptr))!=VK_SUCCESS) break;
        pages.push_back(std::move(p));
        if (first) *first=pages.size()-1;
        return put(pages.back());
    }
    api.DestroyBuffer(d,p.buffer,nullptr);
    if (p.memory) api.FreeMemory(d,p.memory,nullptr);
    return {};
}

Bound snapshot(VkCommandBuffer cmd,const ef::View &v,size_t minimum,bool readOnly) {
    const auto bytes=v.read();
    if (!v.data || bytes.empty()) return {};
    if (v.data->mapped || bytes.size()<4096) return stream(cmd,bytes,minimum);
    auto &record=rt->recordings[cmd];
    // Known contents stay valid under any wrapper. Other bytes are only the
    // same while this version of their owner exists.
    const auto content=v.data->content;
    auto key=std::make_tuple(content?nullptr:v.data.get(),content?content:v.data->revision,
                             v.offset,bytes.size(),minimum,readOnly);
    if (auto found=record.snapshots.find(key);found!=record.snapshots.end() &&
        (content || !found->second.source.expired())) {
        ++rt->metrics.cacheHits;
        return found->second.bound;
    }
    const auto end=v.data->zeroFrom;
    const auto active=end>v.offset?std::min(bytes.size(),end-v.offset):0;
    auto bound=stream(cmd,bytes.first(active),std::max(minimum,bytes.size()),readOnly);
    if (bound.buffer) {
        record.snapshots[key]={v.data,bound};
    }
    return bound;
}
} // namespace ef::vk
