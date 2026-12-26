#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "inline_bytes.h"
#include <algorithm>
#include <cstring>

namespace ef::vk {
std::span<const unsigned char> mapped_bytes(Bound b,VkDeviceSize bytes) {
    auto it=rt->buffers.find(b.buffer);
    if (it==rt->buffers.end()) return {};
    return it->second.read(b.offset,bytes);
}
std::span<const unsigned char> Region::read(VkDeviceSize start,VkDeviceSize bytes) const {
    if (start>=size) return {};
    bytes=std::min(bytes,size-start);
    auto it=rt->mapped.find(memory);
    if (it==rt->mapped.end())
        return uploaded?uploaded->read(start,bytes):std::span<const unsigned char>{};
    const auto &m=it->second;
    if (offset+start<m.offset) return {};
    const auto pos=offset+start-m.offset;
    if (pos>=m.size) return {};
    return {m.data+pos,size_t(std::min(bytes,m.size-pos))};
}
ef::View game_view(Bound b,VkDeviceSize length,u32 stride,int id,const CommandState *recording) {
    auto buf=rt->buffers.find(b.buffer);
    if (buf==rt->buffers.end() || b.offset>=buf->second.size) return {};
    length=std::min(length,buf->second.size-b.offset);
    auto data=std::make_shared<ef::Data>();
    data->stride=stride;
    const auto serial=buf->second.serial;
    data->bufferSerial=serial;data->bindingOffset=b.offset;data->bindingLength=length;
    data->bufferBytes=buf->second.size;
    data->argumentSource=!buf->second.gpuWritable && !(b.offset&3) &&
        (!buf->second.transferDst || (recording && buf->second.inlineTransfers));
    data->identify_game_view(serial,b.offset,length);
    if (recording && recording->indices && buf->second.inlineTransfers) {
        auto known=inline_bytes(recording->indices->writes,b,serial,length);
        if (known.touched) {
            // No pointer to the live recording escapes. An incomplete
            // transfer cannot borrow the older contents of a mapping.
            data->mapped=[known=std::move(known),length]() -> std::span<const unsigned char> {
                if (!known.data) return {};
                return std::span(*known.data).subspan(known.offset,size_t(length));
            };
            return {data,0,size_t(length),int16_t(id)};
        }
    }
    data->gameMemory=true;
    data->mapped=[b,length,serial] {
        auto current=rt->buffers.find(b.buffer);
        if (current==rt->buffers.end() || current->second.serial!=serial) return std::span<const unsigned char>{};
        return current->second.read(b.offset,length);
    };
    return {data,0,size_t(length),int16_t(id)};
}
u32 region_crc(Region &region,VkDeviceSize offset,std::span<const unsigned char> bytes) {
    if (bytes.empty()) return 0;
    Timing::Measure timing{rt->metrics.hashCost};
    if (region.regions.size()>4096) region.regions.clear();
    auto &memo=region.regions[{offset,bytes.size()}];
    if (memo.checked==rt->frame) return memo.hash;
    memo.checked=rt->frame;
    if (!memo.last || rt->frame-memo.last>=120) {
        // The full read already includes every sample, even on first use.
        memo.hash=ef::mapped_crc(bytes.data(),bytes.size(),0,&memo.samples);
    } else {
        const auto sample=ef::region_sample(bytes.data(),bytes.size());
        if (memo.samples==sample) return memo.hash;
        memo.samples=sample;
        memo.hash=bytes.size()<=sample.size()?ef::crc32c(sample.data(),bytes.size()):
            ef::mapped_crc(bytes.data(),bytes.size());
    }
    memo.last=rt->frame;
    rt->metrics.hashBytes+=bytes.size();
    return memo.hash;
}

void release(Upload &u) {
    if (u.buffer) api.DestroyBuffer(rt->device, u.buffer, nullptr);
    if (u.memory) api.FreeMemory(rt->device, u.memory, nullptr);
    u = {};
}

bool upload(std::span<const unsigned char> source, Upload &out) {
    if (source.empty() || source.size()>256ull*1024*1024) return false;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size=source.size();
    info.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkDevice d = rt->device;
    if (api.CreateBuffer(d, &info, nullptr, &out.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    api.GetBufferMemoryRequirements(d, out.buffer, &requirements);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = requirements.size;
    constexpr auto properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (u32 i = 0; i < rt->memory.memoryTypeCount; ++i) {
        if (!(requirements.memoryTypeBits & (1u << i)) ||
            (rt->memory.memoryTypes[i].propertyFlags & properties) != properties) continue;
        alloc.memoryTypeIndex = i;
        if (api.AllocateMemory(d, &alloc, nullptr, &out.memory) != VK_SUCCESS) continue;
        if (api.BindBufferMemory(d, out.buffer, out.memory, 0) != VK_SUCCESS) break;
        void *dst{};
        if (api.MapMemory(d, out.memory, 0, info.size, 0, &dst) != VK_SUCCESS) break;
        memcpy(dst,source.data(),source.size());
        api.UnmapMemory(d, out.memory);
        out.bytes = info.size;
        return true;
    }
    release(out);
    return false;
}
VkResult VKAPI_CALL onCreateBuffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) {
    auto r = api.CreateBuffer(d, i, a, b);
    if (r == VK_SUCCESS && d == active.load() && (i->usage & (VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT))) {
        std::unique_lock lock(rt->guard);
        auto &buffer=rt->buffers[*b];
        buffer = {nullptr,0,i->size,(i->usage&VK_BUFFER_USAGE_INDEX_BUFFER_BIT)!=0,++rt->nextResource};
        buffer.gpuWritable=(i->usage&(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT))!=0;
        buffer.transferDst=(i->usage&VK_BUFFER_USAGE_TRANSFER_DST_BIT)!=0;
        constexpr VkBufferUsageFlags replayable=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT;
        buffer.inlineTransfers=buffer.transferDst && !i->flags && !(i->usage&~replayable);
        buffer.indirect=(i->usage&VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) && buffer.inlineTransfers;
        constexpr auto copyArguments=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        buffer.sampleIndirect=!i->flags && !i->pNext && (i->usage&copyArguments)==copyArguments;
    }
    return r;
}
void VKAPI_CALL onDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {
    if (d == active.load()) {
        std::unique_lock lock(rt->guard);
        rt->buffers.erase(b);
    }
    api.DestroyBuffer(d, b, a);
}
static void bind(VkBuffer b, VkDeviceMemory memory, VkDeviceSize offset) {
    auto it = rt->buffers.find(b);
    if (it != rt->buffers.end()) {
        it->second.memory = memory;
        it->second.offset = offset;
    }
}
VkResult VKAPI_CALL onBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize offset) {
    auto r = api.BindBufferMemory(d, b, m, offset);
    if (r == VK_SUCCESS && d == active.load()) {
        std::unique_lock lock(rt->guard);
        bind(b, m, offset);
    }
    return r;
}
VkResult onBindBufferMemory2(PFN_vkBindBufferMemory2 next,VkDevice d, u32 count, const VkBindBufferMemoryInfo *infos) {
    auto r = next(d, count, infos);
    if (r == VK_SUCCESS && d == active.load()) {
        std::unique_lock lock(rt->guard);
        for (u32 i = 0; i < count; ++i) bind(infos[i].buffer, infos[i].memory, infos[i].memoryOffset);
    }
    return r;
}
static void forget(VkDevice d, VkDeviceMemory m) {
    if (d == active.load()) {
        std::unique_lock lock(rt->guard);
        rt->mapped.erase(m);
    }
}
static void record_map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, void *ptr) {
    if (d == active.load()) {
        std::unique_lock lock(rt->guard);
        rt->mapped[m] = {static_cast<const unsigned char *>(ptr), off, size};
    }
}
VkResult VKAPI_CALL onMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags flags, void **out) {
    auto r = api.MapMemory(d, m, off, size, flags, out);
    if (r == VK_SUCCESS) record_map(d, m, off, size, *out);
    return r;
}
VkResult onMapMemory2(PFN_vkMapMemory2 next,VkDevice d, const VkMemoryMapInfo *i, void **out) {
    auto r = next(d, i, out);
    if (r == VK_SUCCESS) record_map(d, i->memory, i->offset, i->size, *out);
    return r;
}
void VKAPI_CALL onUnmapMemory(VkDevice d, VkDeviceMemory m) {
    forget(d, m);
    api.UnmapMemory(d, m);
}
VkResult onUnmapMemory2(PFN_vkUnmapMemory2 next,VkDevice d, const VkMemoryUnmapInfo *i) {
    auto r=next(d,i);
    if (r==VK_SUCCESS) forget(d,i->memory);
    return r;
}
void VKAPI_CALL onFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    forget(d, m);
    api.FreeMemory(d, m, a);
}
} // namespace ef::vk
