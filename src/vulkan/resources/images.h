#pragma once
#include "efmi/image_file.h"
#include "efmi/text_layout.h"
#include <vulkan/vulkan.h>

namespace ef {
struct ImagePixels {
    VkFormat format{};
    VkComponentMapping components{};
    u32 width{}, height{};
    Bytes bytes;
    std::vector<VkBufferImageCopy> levels;
};
struct Texture {
    VkDevice device{};
    VkImage image{};
    VkImageView view{};
    VkImageView alternate{};
    VkImageView base{};
    VkDeviceMemory memory{};
    uint64_t allocation{},lastSampleMs{},fileGeneration{};
    std::shared_ptr<const GlyphWidths> glyphs;
    VkFormat format{};
    VkComponentMapping components{};
    u32 width{},height{},mips=1;
    PFN_vkDestroyImage destroy{};
    PFN_vkCreateImageView createView{};
    PFN_vkDestroyImageView destroyView{};
    PFN_vkFreeMemory freeMemory{};
    ~Texture();
    bool compatible(bool uintImage=false,bool sintImage=false) const;
    VkImageView sampled(uint16_t requested);
    VkImageView storage();
};
VkFormat paired_format(VkFormat format);
bool plan_levels(ImagePixels &out,u32 count);
bool read_pixels(const std::filesystem::path &file,ImagePixels &out);
// A nonzero limit leaves out the leading DDS levels that exceed it (see
// skipped_levels). Other files and levels are read unchanged.
bool read_pixels(const std::filesystem::path &file,ImagePixels &out,const PixelDestination &destination,u32 limit=0);
// Leading stored levels to leave out so the long edge fits within limit.
// Block formats keep a whole 4x4 block in both dimensions. Zero when the
// file's own levels cannot reach the limit, or for integer formats.
u32 skipped_levels(VkFormat format,u32 width,u32 height,u32 mips,u32 limit);
// The same decision from a file header alone. Zero for non-DDS files.
u32 skipped_levels(const std::filesystem::path &file,u32 limit);
VkFormat image_format(u32 dxgi);
u32 dxgi_format(VkFormat format);
size_t image_bytes(VkFormat format,u32 width,u32 height);
}
