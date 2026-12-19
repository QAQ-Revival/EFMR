#pragma once
#include "efmi/rules.h"
#include <span>
#include <array>
#include <filesystem>
#include <string_view>
#include <vulkan/vulkan.h>

namespace ef {
enum class FragmentMode { Script, Glow, Cutout, MaskedGlow, Rain, NoFade, TranslucentShadow };
struct Register {
    u32 set, binding;
    VkDescriptorType type;
    u32 size, stride;
    bool uintImage{};
    bool sampled2D{};
    u32 used{};
    bool indexed{};
    u32 packedStride{};
    // A compute record with padding between its fields: its size without padding.
    u32 gappedStride{};
    u32 descriptors=1,id{};
    bool readOnly{};
    bool sintImage{};
    // Values exposed by the DX11 srv_dimension() command-list operand.
    enum ImageKind : unsigned char {
        Other=0,TexelBuffer=1,Line=2,LineArray=3,Plane=4,PlaneArray=5,
        Multisample=6,MultisampleArray=7,Volume=8,Cube=9,CubeArray=10
    } imageKind{};
    u32 dimension() const {
        if (type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
            return TexelBuffer;
        return sampled2D?Plane:imageKind;
    }
    bool float2D() const {return sampled2D && !uintImage && !sintImage;}
};
struct Interface {
    u32 outputs{};
    bool replayable{},uv0{},color0{};
    int rainSlot=-1,discardSlot=-1;
    bool singleRainSample{};
    std::vector<Register> cb, t;
    std::vector<u32> sampled;
    std::vector<Register> bindings;
    VkShaderStageFlags stage{};
    u32 fingerprint{};
    uint64_t moduleHash{};
    bool drawIndex{};
    std::array<VkFormat,16> inputFormat{},outputFormat{};
    bool complexIO{};
    bool instanceIndex{},position{};
    bool cameraFade{},flatInput{},linearXYZ{},sampled3D{},fragCoord{};
    bool lodCopy{};
    std::vector<float> scalarProducts;
};
bool include_file(const std::filesystem::path &path,std::string &out,unsigned nesting=0);
Interface reflect(std::span<const u32> words);
std::vector<u32> compile_hlsl(std::string_view src,VkShaderStageFlagBits stage,std::string &error,bool invertY=false);
} // namespace ef
