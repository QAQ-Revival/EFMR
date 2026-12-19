#pragma once
#include "raster.h"
#include <array>
#include <cstdint>

namespace ef::vk {
void invalidateRestore(VkCommandBuffer cmd);
// A depth, stencil, line or blend-constant value was set. Replays lose their
// proof; the HDR scene pass, which never changes these values, keeps its own.
void invalidateReplay(VkCommandBuffer cmd);
void sceneQuery(VkCommandBuffer cmd,int delta);
void sceneConditional(VkCommandBuffer cmd,int delta);
void sceneTransform(VkCommandBuffer cmd,int delta);
void sceneDynamic(VkCommandBuffer cmd);
void sceneUnbound(VkCommandBuffer cmd,const char *why);
void sceneBadVertex(VkCommandBuffer cmd);
void sceneBadIndex(VkCommandBuffer cmd);

// Bit of a dynamic state that only concerns depth, stencil, lines or blend
// constants, else zero. A pipeline keeping such state dynamic leaves its value alone.
inline std::uint32_t benign_dynamic(VkDynamicState s) {
    switch (s) {
    case VK_DYNAMIC_STATE_LINE_WIDTH: case VK_DYNAMIC_STATE_DEPTH_BIAS: case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS: case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
    case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: case VK_DYNAMIC_STATE_STENCIL_REFERENCE: return 1u<<s;
    case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE: return 1u<<9;
    case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE: return 1u<<10;
    case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP: return 1u<<11;
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE: return 1u<<12;
    case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE: return 1u<<13;
    case VK_DYNAMIC_STATE_STENCIL_OP: return 1u<<14;
    case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE: return 1u<<15;
    default: return 0;
    }
}

// Tiny creation-time proof. A copy pipeline need not have an indexed
// variant recipe. Its complete static state is restored by binding it.
struct RestorePipeline {
    std::uint64_t serial{};
    VkPrimitiveTopology topology=VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    RasterRequirements raster{};
    bool stride{},blend{};
    std::uint32_t vertices{};
    static RestorePipeline inspect(const VkGraphicsPipelineCreateInfo &info,std::uint64_t serial);
};

// A zero epoch means no complete primary recording or an untracked mutation.
// Never retain a CommandState pointer across a recording reset.
struct RestoreTrace {
    std::uint64_t epoch{},revision{},pipeline{},layout{},index{};
    // HDR only: like epoch, but kept through the benign dynamic setters above.
    std::uint64_t scene{};
    std::array<std::uint64_t,8> versions{};
    std::array<std::uint64_t,16> vertices{};
    std::uint32_t strides{};
    bool index2{};
    PFN_vkCmdSetViewport viewport{};
    PFN_vkCmdSetViewportWithCount viewportCount{};
    PFN_vkCmdSetScissor scissor{};
    PFN_vkCmdSetScissorWithCount scissorCount{};
    void reject() noexcept {epoch=scene=0;}
    void drop_replay() noexcept {epoch=0;}
    // The bindings below are still recorded.
    bool tracked() const noexcept {return epoch || scene;}
    void bind(const RestorePipeline &p) noexcept {
        pipeline=p.serial;
        if (!p.stride) strides=0;
        ++revision;
    }
};
}
