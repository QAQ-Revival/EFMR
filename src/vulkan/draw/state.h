#pragma once
#include "vulkan/resources/descriptors.h"
#include "vulkan/analysis/colour_output.h"
#include "vulkan/analysis/luminance_capture.h"
#include "vulkan/resources/index_tracking.h"
#include "depth_probe.h"
#include "raster.h"
#include "pose_gate.h"
#include "restore_trace.h"
#include "vulkan/ttl/sequence.h"
#include "shader/predicates.h"

namespace ef {struct GraphicsPass;}
namespace ef::vk {
struct CustomPipeline {
    VkDevice device{};
    VkPipeline pipeline{};
    u32 extra{};
    ~CustomPipeline(){if (pipeline) api.DestroyPipeline(device,pipeline,nullptr);}
};
struct SceneSetBind {
    std::shared_ptr<PipelineLayout> layout;
    VkDescriptorSet set{};
    std::vector<u32> offsets;
    uint64_t order{};
};
template<class T,class Fn,class CountFn>
struct SceneRasterList {
    bool set{};
    bool bad{};
    bool withCount{};
    u32 first{};
    std::vector<T> values;
    Fn dispatch{};
    CountFn dispatchCount{};
};
// Per-recording state restored after the HDR scene pass. Independent from the
// strict TTL replay epoch so unrelated earlier passes do not block highlights.
struct SceneRestore {
    bool primary{};
    u32 activeQueries{};
    u32 activeConditional{};
    u32 activeTransform{};
    uint64_t dynamicStamp{};
    uint64_t setOrder{};
    bool unboundSets{};
    const char *unboundWhy{};
    bool badVertex{};
    bool badIndex{};
    bool index2{};
    u32 vertexStrides{};
    SceneRasterList<VkViewport,PFN_vkCmdSetViewport,PFN_vkCmdSetViewportWithCount> viewport;
    SceneRasterList<VkRect2D,PFN_vkCmdSetScissor,PFN_vkCmdSetScissorWithCount> scissor;
    std::array<SceneSetBind,8> sets{};
    void clear_bindings() noexcept {
        sets={};
        setOrder=0;
        unboundSets=false;
        unboundWhy=nullptr;
        badVertex=false;
        badIndex=false;
        index2=false;
        vertexStrides=0;
        viewport={};
        scissor={};
    }
};
struct CommandState {
    u32 indexed{};
    std::unique_ptr<IndexCommands> indices;
    uint64_t lastScript{};
    uint64_t huntRecording{};
    bool probePrimary{},probePass{};
    // Present only while a luminance capture may append a dispatch after a
    // pass of this recording. A secondary inside its parent's pass defers.
    std::unique_ptr<ComputeTrace> compute;
    bool inherited{},measurePass{};
    ef::SampledDepth depth;
    RecordedRaster raster;
    std::optional<std::array<float,4>> blendConstants;
    RestoreTrace restore;
    SceneRestore scene;
    ef::ttl::Sequence transparency;
    ef::ttl::PassScope passScope;
    PoseGates poseGates;
    struct InstanceCheck { ef::View window;u32 hash,digest; };
    std::vector<InstanceCheck> instances;
    std::shared_ptr<Framebuffer> framebuffer;
    PassTargets dynamicTargets;
    std::array<VkImageView,9> dynamicViews{};
    VkExtent2D dynamicExtent{};
    std::array<UseSet,8> sets;
    VkPipeline pipeline{};
    Bound ib{};
    VkIndexType type{};
    std::array<Bound, 16> vb{};
    std::array<VkDeviceSize,16> sizes{},strides{};
    std::array<bool,16> sized{},dynamicStride{};
    VkDeviceSize indexSize{};
    bool dynamicBindings{};
    PFN_vkCmdBindIndexBuffer2 bindIndex2{};
    PFN_vkCmdBindVertexBuffers2 bindVertices2{};
};
struct PipelineRecipe;
// Reflection of a compute program, for capture rows only.
struct ComputePipeline {
    ef::Interface cs;
    std::shared_ptr<const std::vector<u32>> words;
};
struct WarmVariant;
struct GraphicsPipeline {
    RestorePipeline restore;
    PassTargets targets;
    ColourOutput colour;
    RasterRequirements raster;
    bool depthTest{},depthWrite{},stencil{};
    u32 dynamicDepth{};
    VkCompareOp depthCompare{};
    std::array<u32,128> materialFormats{};
    ef::Interface vs,ps;
    std::optional<ShaderMatches> shaderMatches;
    std::shared_ptr<const ShaderHooks> overrides;
    bool regexCommands{},translucentLit{},translucentShadow{};
    u32 sharedPoseConfigs{};
    // Without a scaled follow anchor, follow-only overrides need no draw input.
    bool shader_commands(bool scaled=true) const {
        return regexCommands || (overrides && !overrides->commands.empty() && (scaled || !overrides->scaledOnly));
    }
    std::shared_ptr<GraphicsShader> pixelSource;
    std::shared_ptr<PipelineLayout> layout;
    std::shared_ptr<PipelineRecipe> recipe;
    // The same dynamic pipeline may be used with either viewport sign.
    std::map<std::tuple<std::shared_ptr<const GraphicsPass>,bool,bool>,std::shared_ptr<CustomPipeline>> custom;
    // Only material variants of this pipeline can be keys. Floating-point
    // values are dynamic state, never part of the cache.
    std::vector<std::pair<VkPipeline,std::shared_ptr<CustomPipeline>>> blends;
    std::vector<std::pair<VkPipeline,std::shared_ptr<CustomPipeline>>> normals,normalBlends;
    VkPipeline wide{};
    std::shared_ptr<WarmVariant> warmWide,warmGlow;
    bool wideTried{};
    u32 blendOffset=UINT32_MAX;
    struct Variant {
        FragmentMode mode{};
        VkPipeline pipeline[2][2]{}; // wide bone indices, redirected rain sample
        bool enabled[2]{},tried[2][2]{};
        VkPipeline get(bool wide,bool rain) const {return pipeline[wide][rain];}
    };
    Variant script{FragmentMode::Script},glow{FragmentMode::Glow},masked{FragmentMode::Cutout};
    std::shared_ptr<CustomPipeline> scriptOwners[2];
    std::shared_ptr<CustomPipeline> visibleScripts[2];
    Variant rain{FragmentMode::Rain},shadow{FragmentMode::TranslucentShadow};
    std::map<std::tuple<FragmentMode,bool,bool>,VkPipeline> noFade;
    VkPipeline postfx{};
    ef::Postfx postfxEffect{};
    // HDR scene twins on the runtime's pass: as the game, and without radial blur.
    VkPipeline scene[2]{};
    u32 sceneVertices{}; // vertex bindings the twins read
    u32 benignDynamic{}; // benign_dynamic bits declared dynamic
    bool otherDynamic{}; // any dynamic state outside viewport, scissor, stride and benign_dynamic
    const Variant &effect(bool emission,bool cutout,bool singleSample) const {
        if (cutout) return masked;
        if (emission) return glow;
        return singleSample?rain:script;
    }
    Variant &effect(bool emission,bool cutout,bool singleSample) {
        const auto &self=*this;
        return const_cast<Variant &>(self.effect(emission,cutout,singleSample));
    }
    void clear_script(VkDevice device) {
        for (unsigned i=0;i<2;++i) {
            visibleScripts[i].reset();
            if (scriptOwners[i]) scriptOwners[i].reset();
            else if (script.pipeline[i][0]) api.DestroyPipeline(device,script.pipeline[i][0],nullptr);
        }
        script=Variant{FragmentMode::Script};
    }
    void release_variants(VkDevice device) {
        clear_script(device);
        if (wide) api.DestroyPipeline(device,wide,nullptr);
        for (auto &[_,handle]:noFade) if (handle) api.DestroyPipeline(device,handle,nullptr);
        if (postfx) api.DestroyPipeline(device,postfx,nullptr);
        for (auto twin:scene) if (twin) api.DestroyPipeline(device,twin,nullptr);
        for (auto *variant:{&glow,&masked,&rain,&shadow})
            for (const auto &width:variant->pipeline) for (auto handle:width)
                if (handle) api.DestroyPipeline(device,handle,nullptr);
    }
    std::array<u32, 16> stride{};
    std::array<bool,16> perVertex{};
    // vb3 repeats vb0's attributes: a previous-position stream (history_streams.h).
    bool historyStream{};
    bool dynamicStride{};
    bool dynamicBlend{};
    bool fixed = true;
};

void bind_framebuffer(CommandState &s,VkFramebuffer fb,const void *chain);
VkImageView attachment_view(const CommandState &s,const PassTargets &targets,u32 slot);
ef::View target_view(const CommandState &s,const PassTargets &targets,u32 slot);
} // namespace ef::vk
