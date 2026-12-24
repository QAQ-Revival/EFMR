#pragma once
#include "state.h"

namespace ef::vk {
struct Recording;
struct SceneTarget;

// The game's final post-processing draw, as needed to draw it once more into
// the runtime's scene image after its pass. Owned by the recording.
struct SceneDraw {
    VkPipeline twin{};
    std::shared_ptr<PipelineLayout> layout; // the private clone, compatible with the game's sets
    u32 setCount{};
    u32 usedSets{};                         // descriptor sets actually read by vs/ps
    std::array<UseSet,8> sets;
    u32 vertices{};                         // vertex bindings read by the pipeline
    std::array<Bound,16> vb{};
    std::array<VkDeviceSize,16> sizes{},strides{};
    std::array<bool,16> sized{};
    bool dynamicStride{};
    PFN_vkCmdBindVertexBuffers2 vertices2{};
    Bound ib{};
    VkIndexType type{};
    VkDeviceSize indexSize{};
    PFN_vkCmdBindIndexBuffer2 index2{};
    RasterRequirements raster;
    u32 dynamic{};                          // benign states the twin keeps dynamic
    uint64_t dynamicStamp{};                // scene non-benign dynamic counter at draw time
    VkViewport viewport{};
    VkRect2D scissor{};
    bool indexed{};
    u32 count{},instances{},first{},start{};
    int32_t vertexOffset{};
    // Pass identity; a secondary's draw waits for the primary that ends the pass.
    uint64_t pass{};
    bool inherited{},adopted{};
    PassTargets targets;                    // resolved against the recording that began the pass
    VkImage target{};
    uint64_t targetSerial{};
    u32 targetWidth{},targetHeight{};
    VkRect2D area{};
    VkImageView lut{};
    uint64_t lutSerial{};
    u32 lutWidth{},lutHeight{};
};

struct SceneDrawArgs {
    u32 count{},instances{},first{},start{};
    int32_t vertexOffset{};
    bool indexed{};
};

// Without rt->guard: a cheap gate for the pass-end hooks.
bool scene_twins_live() noexcept;
// The same for small draws. Unlike above it stays open without a twin, so the
// log can name the program that drew the picture instead.
bool scene_watched() noexcept;
// After hdr_configure, at startup and F10. Caller holds rt->guard.
void configure_scene();
// Device destruction, after every recording was reset. Caller holds rt->guard.
void release_scene();
// A small draw (gated by scene_watched): the final pass or a full-screen copy.
void observe_scene(VkCommandBuffer cmd,CommandState &s,const SceneDrawArgs &args) noexcept;
// Everything below runs under rt->guard.
// At pipeline creation, while the create info is live. Only when HDR output is on.
void build_scene_twins(const VkGraphicsPipelineCreateInfo &info,VkPipelineCache cache,GraphicsPipeline &layout);
// The pipeline is about to be destroyed; its twins go with release_variants.
void forget_scene_twins(const GraphicsPipeline &layout) noexcept;
// A draw with a pipeline that has scene twins.
void note_scene_draw(VkCommandBuffer cmd,CommandState &s,const GraphicsPipeline &p,const SceneDrawArgs &args) noexcept;
// Any other small draw: follows copies of this frame's post-processing target up to the stand-in.
void note_copy(const CommandState &s,const GraphicsPipeline &p,const SceneDrawArgs &args) noexcept;
// vkCmdExecuteCommands: a secondary's final pass belongs to the parent's pass.
void adopt_scene(VkCommandBuffer cmd,const CommandState &parent,u32 count,const VkCommandBuffer *children) noexcept;
// After the game's vkCmdEndRenderPass*: draw the scene, then restore the game's bindings.
void finish_scene(VkCommandBuffer cmd,Recording &record,const CommandState &s) noexcept;
}
