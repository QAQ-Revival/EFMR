#include "context.h"
#include <algorithm>
#include <cstring>

namespace ef {
void Kernels::Impl::clear_views() {
    for (auto view:views) if (view) DestroyBufferView(d,view,nullptr);
    views.clear();
}
void Kernels::Impl::clear_buffer() {
    clear_views();
    if (mapped) UnmapMemory(d,memory);
    if (scratch) DestroyBuffer(d,scratch,nullptr);
    if (memory) FreeMemory(d,memory,nullptr);
    mapped=nullptr;scratch=nullptr;memory=nullptr;capacity=0;
}
void Kernels::Impl::release_sparse(SparseInput &sparse) {
    if (sparse.mapped) UnmapMemory(d,sparse.memory);
    if (sparse.buffer) {
        recent.invalidate(sparse.buffer);
        DestroyBuffer(d,sparse.buffer,nullptr);
    }
    if (sparse.memory) FreeMemory(d,sparse.memory,nullptr);
}

bool Kernels::Impl::host_buffer(const VkBufferCreateInfo &bi,VkMemoryPropertyFlags preferred,
                 VkBuffer &buffer,VkDeviceMemory &allocation,unsigned char *&ptr) {
    // Failed Vulkan calls can leave output parameters undefined. Only
    // pass successfully created handles and mappings to the cleanup path.
    VkBuffer created{};
    if (CreateBuffer(d,&bi,nullptr,&created)!=VK_SUCCESS) return false;
    buffer=created;
    VkMemoryRequirements r{};
    GetBufferMemoryRequirements(d,buffer,&r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize=r.size;
    constexpr auto host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (u32 pass=0;pass<2;++pass) for (u32 i=0;i<properties.memoryTypeCount;++i) {
        auto flags=properties.memoryTypes[i].propertyFlags;
        if (!(r.memoryTypeBits&(1u<<i)) || (flags&host)!=host || (!pass && !(flags&preferred))) continue;
        ai.memoryTypeIndex=i;
        VkDeviceMemory result{};
        if (AllocateMemory(d,&ai,nullptr,&result)!=VK_SUCCESS) continue;
        allocation=result;
        void *mapping{};
        if (BindBufferMemory(d,buffer,allocation,0)!=VK_SUCCESS ||
            MapMemory(d,allocation,0,bi.size,0,&mapping)!=VK_SUCCESS) return false;
        ptr=static_cast<unsigned char *>(mapping);
        return true;
    }
    return false;
}
bool Kernels::Impl::allocate(size_t size) {
    if (size<=capacity) return true;
    if (size>512ull*1024*1024) return false;
    clear_buffer();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=std::max<size_t>((size+65535)&~size_t(65535),1<<20);
    bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
        VK_BUFFER_USAGE_TRANSFER_DST_BIT|
        VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
    if (!host_buffer(bi,VK_MEMORY_PROPERTY_HOST_CACHED_BIT,scratch,memory,mapped)) return false;
    capacity=size_t(bi.size);
    return true;
}
void Kernels::Impl::release_input(StaticInput &input) {
    if (input.buffer) recent.invalidate(input.buffer);
    if (input.buffer) DestroyBuffer(d,input.buffer,nullptr);
    if (input.memory) FreeMemory(d,input.memory,nullptr);
    staticBytes-=input.bytes;
}
// Large, zero-padded SRVs (notably merged skeletons) retain their
// full descriptor range. Refill the active prefix after a mutation.
// The compute fence completes before the next dispatch is prepared.
VkBuffer Kernels::Impl::sparse_input(const View &v,std::span<const unsigned char> bytes) {
    constexpr size_t limit=8u<<20;
    if (!v.data || v.data->mapped || bytes.size()<(512u<<10) || bytes.size()>limit ||
        v.data->zeroFrom>=v.offset+bytes.size()) return {};
    // Keep similar sizes together so a former 8 MiB slot cannot crowd
    // out every other binding when a smaller skeleton takes its place.
    const size_t slotSize=(bytes.size()+65535)&~size_t(65535);
    // Keep alternating poses resident. Refill a changed pose in place,
    // preserving dispatch replays for other characters and input windows.
    SparseInput *slot=nullptr;
    size_t used=0,pinned=0;
    for (auto &input:sparseInputs) {
        const bool same=input.offset==v.offset && input.length==bytes.size() && input.source.lock()==v.data;
        if (same && input.revision==v.data->revision) {
            input.lastUse=serial;
            ++stats.sparseHits;
            stats.sparseBytesSaved+=bytes.size();
            return input.buffer;
        }
        used+=input.capacity;
        if (input.lastUse==serial) pinned+=input.capacity;
        else if (same || (!slot && input.capacity==slotSize && input.source.expired())) slot=&input;
    }
    // Earlier bindings of this dispatch cannot be evicted. If they leave
    // too little room, let this binding use scratch without disturbing the cache.
    if (pinned+slotSize>limit) return {};
    while (!slot && used+slotSize>limit) {
        auto oldest=std::min_element(sparseInputs.begin(),sparseInputs.end(),
            [](const auto &a,const auto &b){return a.lastUse<b.lastUse;});
        if (oldest->capacity==slotSize) {slot=&*oldest;break;}
        used-=oldest->capacity;
        release_sparse(*oldest);
        sparseInputs.erase(oldest);
    }
    if (!slot) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=slotSize;bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        slot=&sparseInputs.emplace_back();
        if (!host_buffer(bi,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,slot->buffer,slot->memory,slot->mapped)) {
            release_sparse(*slot);
            sparseInputs.pop_back();
            return {};
        }
        slot->capacity=slotSize;
    }
    auto &sparse=*slot;
    const auto prefix=v.data->zeroFrom>v.offset?v.data->zeroFrom-v.offset:0;
    sparse.ranges.rewind();
    // Scripts can rewrite the same pose. Compare small prefixes against
    // host memory, never the device mapping. A byte-identical input keeps
    // its replays even when the script incremented its revision.
    const auto written=sparse.ranges.put(sparse.mapped,0,sparse.capacity,bytes.first(prefix),64u<<10);
    sparse.source=v.data;sparse.revision=v.data->revision;
    sparse.offset=v.offset;sparse.length=bytes.size();sparse.lastUse=serial;
    if (written) {
        recent.invalidate(sparse.buffer);
        ++stats.sparseUploads;
    } else ++stats.sparseHits;
    stats.inputBytes+=written;
    if (written<bytes.size()) stats.sparseBytesSaved+=bytes.size()-written;
    return sparse.buffer;
}
VkBuffer Kernels::Impl::resident(const View &v,std::span<const unsigned char> bytes) {
    constexpr size_t limit=128ull<<20;
    if (!v.data || v.data->file.empty() || v.offset || v.length || v.data->mapped || v.data->revision ||
        bytes.size()<(512u<<10) || bytes.size()>limit) return {};
    if (auto found=staticInputs.find(v.data->file); found!=staticInputs.end()) {
        if (found->second.bytes!=bytes.size()) return {};
        found->second.lastUse=serial;
        ++stats.staticHits;
        stats.staticBytesSaved+=bytes.size();
        return found->second.buffer;
    }
    // The previous dispatch completed at its fence. Inputs selected
    // earlier for this dispatch must live until the next fence.
    while (staticBytes+bytes.size()>limit) {
        auto oldest=std::min_element(staticInputs.begin(),staticInputs.end(),
            [](const auto &a,const auto &b){return a.second.lastUse<b.second.lastUse;});
        if (oldest==staticInputs.end() || oldest->second.lastUse==serial) return {};
        release_input(oldest->second);
        staticInputs.erase(oldest);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=bytes.size();bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    auto &input=staticInputs[v.data->file];
    unsigned char *ptr{};
    if (!host_buffer(bi,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,input.buffer,input.memory,ptr)) {
        release_input(input);
        staticInputs.erase(v.data->file);
        return {};
    }
    memcpy(ptr,bytes.data(),bytes.size());
    UnmapMemory(d,input.memory);
    input.bytes=bytes.size();
    input.lastUse=serial;
    staticBytes+=bytes.size();
    ++stats.staticUploads;
    return input.buffer;
}
} // namespace ef
