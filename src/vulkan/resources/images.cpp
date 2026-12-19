#include "images.h"
#include <algorithm>
#include <bit>

namespace ef {
struct PixelType { u32 dxgi; VkFormat format; u32 bytes; bool block; };
static constexpr PixelType pixelTypes[]{
    {2,VK_FORMAT_R32G32B32A32_SFLOAT,16}, {10,VK_FORMAT_R16G16B16A16_SFLOAT,8},
    {28,VK_FORMAT_R8G8B8A8_UNORM,4}, {29,VK_FORMAT_R8G8B8A8_SRGB,4},
    {42,VK_FORMAT_R32_UINT,4}, {57,VK_FORMAT_R16_UINT,2}, {62,VK_FORMAT_R8_UINT,1},
    {43,VK_FORMAT_R32_SINT,4}, {59,VK_FORMAT_R16_SINT,2}, {64,VK_FORMAT_R8_SINT,1},
    {24,VK_FORMAT_A2B10G10R10_UNORM_PACK32,4}, {26,VK_FORMAT_B10G11R11_UFLOAT_PACK32,4},
    {41,VK_FORMAT_R32_SFLOAT,4}, {56,VK_FORMAT_R16_UNORM,2},
    {49,VK_FORMAT_R8G8_UNORM,2}, {61,VK_FORMAT_R8_UNORM,1}, {87,VK_FORMAT_B8G8R8A8_UNORM,4},
    {91,VK_FORMAT_B8G8R8A8_SRGB,4},
    {71,VK_FORMAT_BC1_RGBA_UNORM_BLOCK,8,true}, {72,VK_FORMAT_BC1_RGBA_SRGB_BLOCK,8,true},
    {74,VK_FORMAT_BC2_UNORM_BLOCK,16,true}, {75,VK_FORMAT_BC2_SRGB_BLOCK,16,true},
    {77,VK_FORMAT_BC3_UNORM_BLOCK,16,true}, {78,VK_FORMAT_BC3_SRGB_BLOCK,16,true},
    {80,VK_FORMAT_BC4_UNORM_BLOCK,8,true}, {81,VK_FORMAT_BC4_SNORM_BLOCK,8,true},
    {83,VK_FORMAT_BC5_UNORM_BLOCK,16,true}, {84,VK_FORMAT_BC5_SNORM_BLOCK,16,true},
    {95,VK_FORMAT_BC6H_UFLOAT_BLOCK,16,true}, {96,VK_FORMAT_BC6H_SFLOAT_BLOCK,16,true},
    {98,VK_FORMAT_BC7_UNORM_BLOCK,16,true}, {99,VK_FORMAT_BC7_SRGB_BLOCK,16,true}
};
VkFormat image_format(u32 dxgi) {
    for(auto &t:pixelTypes) if (t.dxgi==dxgi) return t.format;
    return VK_FORMAT_UNDEFINED;
}
u32 dxgi_format(VkFormat format) {
    if (format==VK_FORMAT_D32_SFLOAT) return 40;
    if (format==VK_FORMAT_D24_UNORM_S8_UINT) return 45;
    if (format==VK_FORMAT_D16_UNORM) return 55;
    if (format==VK_FORMAT_BC1_RGB_UNORM_BLOCK) return 71;
    if (format==VK_FORMAT_BC1_RGB_SRGB_BLOCK) return 72;
    for(auto &t:pixelTypes) if (t.format==format) return t.dxgi;
    return 0;
}
size_t image_bytes(VkFormat format,u32 w,u32 h) {
    const auto dxgi=dxgi_format(format);
    for(auto &t:pixelTypes) if (t.dxgi==dxgi)
        return t.block?((size_t(w)+3)/4)*((size_t(h)+3)/4)*t.bytes:size_t(w)*h*t.bytes;
    return 0;
}
bool Texture::compatible(bool uintImage,bool sintImage) const {
    const bool u=format==VK_FORMAT_R32_UINT || format==VK_FORMAT_R16_UINT || format==VK_FORMAT_R8_UINT;
    const bool s=format==VK_FORMAT_R32_SINT || format==VK_FORMAT_R16_SINT || format==VK_FORMAT_R8_SINT;
    return uintImage==u && sintImage==s;
}
Texture::~Texture() {
    if (base) destroyView(device,base,nullptr);
    if (alternate) destroyView(device,alternate,nullptr);
    if (view) destroyView(device,view,nullptr);
    if (image) destroy(device,image,nullptr);
    if (memory) freeMemory(device,memory,nullptr);
}

VkFormat paired_format(VkFormat format) {
    switch (dxgi_format(format)) {
    case 28:return image_format(29); case 29:return image_format(28);
    case 71:return image_format(72); case 72:return image_format(71);
    case 74:return image_format(75); case 75:return image_format(74);
    case 77:return image_format(78); case 78:return image_format(77);
    case 87:return image_format(91); case 91:return image_format(87);
    case 98:return image_format(99); case 99:return image_format(98);
    default:return VK_FORMAT_UNDEFINED;
    }
}
VkImageView Texture::sampled(uint16_t requested) {
    if (!requested || requested==27 || requested==dxgi_format(format)) return view;
    const auto other=paired_format(format);
    if (other==VK_FORMAT_UNDEFINED || dxgi_format(other)!=requested) return view;
    if (alternate) return alternate;
    // A storage image can be sampled through an sRGB view. Restrict the
    // alternate view to sampling because sRGB does not support UAV writes.
    VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    usage.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.pNext=&usage;
    info.image=image;info.viewType=VK_IMAGE_VIEW_TYPE_2D;info.format=other;info.components=components;
    info.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,mips,0,1};
    VkImageView result{};
    if (createView(device,&info,nullptr,&result)!=VK_SUCCESS) return {};
    alternate=result;
    return result;
}
VkImageView Texture::storage() {
    if (mips==1) return view;
    if (base) return base;
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image=image;info.viewType=VK_IMAGE_VIEW_TYPE_2D;info.format=format;
    info.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageView result{};
    if (createView(device,&info,nullptr,&result)!=VK_SUCCESS) return {};
    base=result;
    return result;
}

static size_t layout_bytes(ImagePixels &out,u32 count) {
    if (!count || count>u32(std::bit_width(std::max(out.width,out.height)))) return 0;
    size_t bytes=0;
    out.levels.resize(count);
    for (u32 i=0;i<count;++i) {
        auto &level=out.levels[i];
        level.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
        level.imageExtent={std::max(1u,out.width>>i),std::max(1u,out.height>>i),1};
        auto n=image_bytes(out.format,level.imageExtent.width,level.imageExtent.height);
        if (!n) return 0;
        level.bufferOffset=(bytes+3)&~size_t(3);
        bytes=size_t(level.bufferOffset)+n;
    }
    return bytes>512ull*1024*1024?0:bytes;
}

bool plan_levels(ImagePixels &out,u32 count) {
    auto bytes=layout_bytes(out,count);
    if (!bytes) return false;
    out.bytes.resize(bytes);
    return true;
}

bool read_pixels(const std::filesystem::path &file,ImagePixels &out) {
    return read_pixels(file,out,[&](size_t size) {
        out.bytes.resize(size);
        return std::span(out.bytes);
    });
}

u32 skipped_levels(VkFormat format,u32 width,u32 height,u32 mips,u32 limit) {
    const auto dxgi=dxgi_format(format);
    const PixelType *type=nullptr;
    for (auto &t:pixelTypes) if (t.dxgi==dxgi) type=&t;
    if (!limit || !dxgi || !type) return 0;
    // Integer images are data, read by texel position rather than filtered.
    if (dxgi==42 || dxgi==57 || dxgi==62 || dxgi==43 || dxgi==59 || dxgi==64) return 0;
    const u32 least=type->block?4:1;
    for (u32 skip=0;skip<mips;++skip) {
        const u32 w=width>>skip,h=height>>skip;
        if (w<least || h<least) return 0;
        if (std::max(w,h)<=limit) return skip;
    }
    return 0;
}

u32 skipped_levels(const std::filesystem::path &file,u32 limit) {
    ImageFile source;
    std::ifstream f;
    if (!limit || !open_image(file,f,source) || !source.dds) return 0;
    return skipped_levels(image_format(source.dxgi),source.width,source.height,source.mips,limit);
}

bool read_pixels(const std::filesystem::path &file,ImagePixels &out,const PixelDestination &destination,u32 limit) {
    ImageFile source;
    std::ifstream f;
    if (!destination || !open_image(file,f,source,destination)) return false;
    out.width=source.width;out.height=source.height;
    out.format=image_format(source.dxgi);
    // Start at a smaller stored level. No texel is decoded or resampled.
    const auto skip=source.dds?skipped_levels(out.format,out.width,out.height,source.mips,limit):0;
    size_t skipped=0;
    for (u32 i=0;i<skip;++i) skipped+=image_bytes(out.format,out.width>>i,out.height>>i);
    out.width>>=skip;out.height>>=skip;
    const auto bytes=layout_bytes(out,source.mips-skip);
    if (!bytes) return false;
    if (!source.dds) return true;
    if (skipped && !f.seekg(std::streamoff(skipped),std::ios::cur)) return false;
    auto dst=destination(bytes);
    if (dst.size()<bytes) return false;
    for (const auto &level:out.levels) {
        const auto size=image_bytes(out.format,level.imageExtent.width,level.imageExtent.height);
        if (!f.read(reinterpret_cast<char *>(dst.data()+level.bufferOffset),size)) return false;
    }
    return true;
}
}
