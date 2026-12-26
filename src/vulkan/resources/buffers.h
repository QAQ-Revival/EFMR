#pragma once
#include "efmi/resources.h"
#include "index_uploads.h"
#include <vulkan/vulkan.h>
#include <map>
#include <unordered_map>
#include <tuple>

namespace ef::vk {
struct Signature {
    std::array<unsigned char,64> samples{};
    u32 hash{}, last{}, checked{};
};
struct Region {
    VkDeviceMemory memory;
    VkDeviceSize offset, size;
    bool index{};
    uint64_t serial{};
    std::shared_ptr<const ef::IndexUploads> uploaded;
    bool gpuWritable{},transferDst{},indirect{},inlineTransfers{},sampleIndirect{};
    // Offset and length of an index range. A frame tests hundreds of them.
    struct RangeHash {
        size_t operator()(const std::pair<VkDeviceSize,size_t> &r) const {
            const auto mixed=(uint64_t(r.first)^(uint64_t(r.second)<<32))*0x9e3779b97f4a7c15ull;
            return size_t(mixed^(mixed>>32));
        }
    };
    std::unordered_map<std::pair<VkDeviceSize,size_t>,Signature,RangeHash> regions;
    std::span<const unsigned char> read(VkDeviceSize start,VkDeviceSize bytes) const;
};
struct Mapping { const unsigned char *data; VkDeviceSize offset, size; };
struct Bound { VkBuffer buffer; VkDeviceSize offset; };
struct Upload {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    size_t bytes{};
    std::map<std::tuple<size_t,u32,u32>,std::pair<u32,u32>> bounds;
};

std::span<const unsigned char> mapped_bytes(Bound b,VkDeviceSize bytes=VK_WHOLE_SIZE);
u32 region_crc(Region &region,VkDeviceSize offset,std::span<const unsigned char> bytes);
struct CommandState;
ef::View game_view(Bound b,VkDeviceSize length,u32 stride,int id,const CommandState *recording=nullptr);
void release(Upload &u);
bool upload(std::span<const unsigned char> source,Upload &out);
} // namespace ef::vk
