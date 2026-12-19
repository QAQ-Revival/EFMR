#pragma once
#include "restore_trace.h"
#include "vulkan/analysis/luminance_capture.h"
#include <atomic>
#include <cstring>

namespace ef::vk {
inline VkResult onEndCommandBuffer(PFN_vkEndCommandBuffer next,VkCommandBuffer cmd) {
    invalidateRestore(cmd);
    return next(cmd);
}

// Untracked state may have been set for a later pipeline. Forward the call
// unchanged through its exact core/extension entry. TTL replays lose their
// proof; the HDR scene pass tracks only the states it actually affects.
template<class Fn,bool deviceLookup,int tag> struct HardUnknown;
template<bool deviceLookup,int tag,class... Args>
struct HardUnknown<void (VKAPI_PTR *)(VkCommandBuffer,Args...),deviceLookup,tag> {
    using Fn=void (VKAPI_PTR *)(VkCommandBuffer,Args...);
    static inline std::atomic<Fn> next{};
    static inline const char *label{};
    static void VKAPI_CALL call(VkCommandBuffer cmd,Args... args) {
        invalidateReplay(cmd);
        sceneUnbound(cmd,label);
        next.load()(cmd,args...);
    }
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real,const char *name) {
        label=name;
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

// Descriptors supplied without a tracked set can also serve compute. A
// luminance capture cannot replay them, so it leaves such a recording alone.
template<class Fn,bool deviceLookup,int tag> struct Unbound;
template<bool deviceLookup,int tag,class... Args>
struct Unbound<void (VKAPI_PTR *)(VkCommandBuffer,Args...),deviceLookup,tag> {
    using Fn=void (VKAPI_PTR *)(VkCommandBuffer,Args...);
    static inline std::atomic<Fn> next{};
    static inline const char *label{};
    static void VKAPI_CALL call(VkCommandBuffer cmd,Args... args) {
        invalidateReplay(cmd);
        sceneUnbound(cmd,label);
        forget_compute(cmd);
        next.load()(cmd,args...);
    }
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real,const char *name) {
        label=name;
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

// Depth, stencil and line values: forwarded unchanged. Replays lose their
// proof as before; the HDR scene pass, which leaves these values alone, keeps its own.
template<class Fn,bool deviceLookup,int tag> struct Dynamic;
template<bool deviceLookup,int tag,class... Args>
struct Dynamic<void (VKAPI_PTR *)(VkCommandBuffer,Args...),deviceLookup,tag> {
    using Fn=void (VKAPI_PTR *)(VkCommandBuffer,Args...);
    static inline std::atomic<Fn> next{};
    static void VKAPI_CALL call(VkCommandBuffer cmd,Args... args) {
        invalidateReplay(cmd);
        next.load()(cmd,args...);
    }
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real) {
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

// Dynamic state not kept dynamic by the HDR twin: only invalidates the scene
// restore when called after the UberPost draw inside the same render pass.
template<class Fn,bool deviceLookup,int tag> struct SceneDynamic;
template<bool deviceLookup,int tag,class... Args>
struct SceneDynamic<void (VKAPI_PTR *)(VkCommandBuffer,Args...),deviceLookup,tag> {
    using Fn=void (VKAPI_PTR *)(VkCommandBuffer,Args...);
    static inline std::atomic<Fn> next{};
    static void VKAPI_CALL call(VkCommandBuffer cmd,Args... args) {
        invalidateReplay(cmd);
        sceneDynamic(cmd);
        next.load()(cmd,args...);
    }
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real) {
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

// Paired scoped commands (queries, conditional rendering, transform feedback)
// and extension buffer bindings.
template<class Fn,auto note,bool replay,bool deviceLookup,int tag> struct ScopedGate;
template<auto note,bool replay,bool deviceLookup,int tag,class... Args>
struct ScopedGate<void (VKAPI_PTR *)(VkCommandBuffer,Args...),note,replay,deviceLookup,tag> {
    using Fn=void (VKAPI_PTR *)(VkCommandBuffer,Args...);
    static inline std::atomic<Fn> next{};
    static void VKAPI_CALL call(VkCommandBuffer cmd,Args... args) {
        if constexpr (replay) invalidateReplay(cmd);
        note(cmd);
        next.load()(cmd,args...);
    }
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real) {
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

inline void note_query_begin(VkCommandBuffer cmd) {sceneQuery(cmd,1);}
inline void note_query_end(VkCommandBuffer cmd) {sceneQuery(cmd,-1);}
inline void note_cond_begin(VkCommandBuffer cmd) {sceneConditional(cmd,1);}
inline void note_cond_end(VkCommandBuffer cmd) {sceneConditional(cmd,-1);}
inline void note_xfb_begin(VkCommandBuffer cmd) {sceneTransform(cmd,1);}
inline void note_xfb_end(VkCommandBuffer cmd) {sceneTransform(cmd,-1);}

template<bool deviceLookup>
PFN_vkVoidFunction guardRestore(const char *name,PFN_vkVoidFunction real) {
    if (!real || std::strncmp(name,"vkCmd",5)!=0) return real;
#define HARD(fn) if (!std::strcmp(name,"vk" #fn)) return HardUnknown<PFN_vk##fn,deviceLookup,__LINE__>::bind(real,"vk" #fn);
#define SCENE_DYN(fn) if (!std::strcmp(name,"vk" #fn)) return SceneDynamic<PFN_vk##fn,deviceLookup,__LINE__>::bind(real);
#define DYNAMIC(fn) if (!std::strcmp(name,"vk" #fn)) return Dynamic<PFN_vk##fn,deviceLookup,__LINE__>::bind(real);
#define UNBOUND(fn) if (!std::strcmp(name,"vk" #fn)) return Unbound<PFN_vk##fn,deviceLookup,__LINE__>::bind(real,"vk" #fn);
#define SCOPED(fn,cb,rep) if (!std::strcmp(name,"vk" #fn)) return ScopedGate<PFN_vk##fn,cb,rep,deviceLookup,__LINE__>::bind(real);
    SCOPED(CmdBeginConditionalRenderingEXT,note_cond_begin,true)
    SCOPED(CmdBeginConditionalRendering2EXT,note_cond_begin,true)
    SCOPED(CmdEndConditionalRenderingEXT,note_cond_end,false)
    SCOPED(CmdBeginQuery,note_query_begin,true)
    SCOPED(CmdEndQuery,note_query_end,false)
    SCOPED(CmdBeginQueryIndexedEXT,note_query_begin,true)
    SCOPED(CmdEndQueryIndexedEXT,note_query_end,false)
    SCOPED(CmdBeginTransformFeedbackEXT,note_xfb_begin,true)
    SCOPED(CmdBeginTransformFeedback2EXT,note_xfb_begin,true)
    SCOPED(CmdEndTransformFeedbackEXT,note_xfb_end,false)
    SCOPED(CmdEndTransformFeedback2EXT,note_xfb_end,false)
    UNBOUND(CmdBindDescriptorBufferEmbeddedSamplers2EXT)
    UNBOUND(CmdBindDescriptorBufferEmbeddedSamplersEXT)
    UNBOUND(CmdBindDescriptorBuffersEXT)
    SCOPED(CmdBindIndexBuffer3KHR,sceneBadIndex,true)
    HARD(CmdBindInvocationMaskHUAWEI)
    HARD(CmdBindPipelineShaderGroupNV)
    UNBOUND(CmdBindResourceHeapEXT)
    UNBOUND(CmdBindSamplerHeapEXT)
    HARD(CmdBindShadersEXT)
    HARD(CmdBindShadingRateImageNV)
    HARD(CmdBindTileMemoryQCOM)
    SCOPED(CmdBindTransformFeedbackBuffersEXT,sceneBadVertex,true)
    SCOPED(CmdBindTransformFeedbackBuffers2EXT,sceneBadVertex,true)
    SCOPED(CmdBindVertexBuffers3KHR,sceneBadVertex,true)
    HARD(CmdExecuteGeneratedCommandsEXT)
    HARD(CmdExecuteGeneratedCommandsNV)
    // Push constants and event waits are untouched by binding a pipeline or descriptor sets.
    DYNAMIC(CmdPushConstants)
    DYNAMIC(CmdWaitEvents)
    DYNAMIC(CmdWaitEvents2)
    DYNAMIC(CmdWaitEvents2KHR)
    DYNAMIC(CmdPushConstants2)
    DYNAMIC(CmdPushConstants2KHR)
    DYNAMIC(CmdPushDataEXT)
    UNBOUND(CmdPushDescriptorSet)
    UNBOUND(CmdPushDescriptorSet2)
    UNBOUND(CmdPushDescriptorSet2KHR)
    UNBOUND(CmdPushDescriptorSetKHR)
    UNBOUND(CmdPushDescriptorSetWithTemplate)
    UNBOUND(CmdPushDescriptorSetWithTemplate2)
    UNBOUND(CmdPushDescriptorSetWithTemplate2KHR)
    UNBOUND(CmdPushDescriptorSetWithTemplateKHR)
    SCENE_DYN(CmdSetAlphaToCoverageEnableEXT)
    SCENE_DYN(CmdSetAlphaToOneEnableEXT)
    SCENE_DYN(CmdSetAttachmentFeedbackLoopEnableEXT)
    SCENE_DYN(CmdSetCoarseSampleOrderNV)
    SCENE_DYN(CmdSetColorBlendAdvancedEXT)
    SCENE_DYN(CmdSetColorBlendEnableEXT)
    SCENE_DYN(CmdSetColorBlendEquationEXT)
    SCENE_DYN(CmdSetColorWriteEnableEXT)
    SCENE_DYN(CmdSetColorWriteMaskEXT)
    SCENE_DYN(CmdSetConservativeRasterizationModeEXT)
    SCENE_DYN(CmdSetCoverageModulationModeNV)
    SCENE_DYN(CmdSetCoverageModulationTableEnableNV)
    SCENE_DYN(CmdSetCoverageModulationTableNV)
    SCENE_DYN(CmdSetCoverageReductionModeNV)
    SCENE_DYN(CmdSetCoverageToColorEnableNV)
    SCENE_DYN(CmdSetCoverageToColorLocationNV)
    SCENE_DYN(CmdSetCullMode)
    SCENE_DYN(CmdSetCullModeEXT)
    DYNAMIC(CmdSetDepthBias)
    DYNAMIC(CmdSetDepthBias2EXT)
    DYNAMIC(CmdSetDepthBiasEnable)
    DYNAMIC(CmdSetDepthBiasEnableEXT)
    DYNAMIC(CmdSetDepthBounds)
    DYNAMIC(CmdSetDepthBoundsTestEnable)
    DYNAMIC(CmdSetDepthBoundsTestEnableEXT)
    SCENE_DYN(CmdSetDepthClampEnableEXT)
    SCENE_DYN(CmdSetDepthClampRangeEXT)
    SCENE_DYN(CmdSetDepthClipEnableEXT)
    SCENE_DYN(CmdSetDepthClipNegativeOneToOneEXT)
    UNBOUND(CmdSetDescriptorBufferOffsets2EXT)
    UNBOUND(CmdSetDescriptorBufferOffsetsEXT)
    HARD(CmdSetDeviceMask)
    HARD(CmdSetDeviceMaskKHR)
    SCENE_DYN(CmdSetDiscardRectangleEXT)
    SCENE_DYN(CmdSetDiscardRectangleEnableEXT)
    SCENE_DYN(CmdSetDiscardRectangleModeEXT)
    SCENE_DYN(CmdSetExclusiveScissorEnableNV)
    SCENE_DYN(CmdSetExclusiveScissorNV)
    SCENE_DYN(CmdSetExtraPrimitiveOverestimationSizeEXT)
    SCENE_DYN(CmdSetFragmentShadingRateEnumNV)
    SCENE_DYN(CmdSetFragmentShadingRateKHR)
    SCENE_DYN(CmdSetFrontFace)
    SCENE_DYN(CmdSetFrontFaceEXT)
    SCENE_DYN(CmdSetLineRasterizationModeEXT)
    SCENE_DYN(CmdSetLineStipple)
    SCENE_DYN(CmdSetLineStippleEXT)
    SCENE_DYN(CmdSetLineStippleEnableEXT)
    SCENE_DYN(CmdSetLineStippleKHR)
    DYNAMIC(CmdSetLineWidth)
    SCENE_DYN(CmdSetLogicOpEXT)
    SCENE_DYN(CmdSetLogicOpEnableEXT)
    SCENE_DYN(CmdSetPatchControlPointsEXT)
    SCENE_DYN(CmdSetPolygonModeEXT)
    SCENE_DYN(CmdSetPrimitiveRestartEnable)
    SCENE_DYN(CmdSetPrimitiveRestartEnableEXT)
    SCENE_DYN(CmdSetPrimitiveRestartIndexEXT)
    SCENE_DYN(CmdSetPrimitiveTopology)
    SCENE_DYN(CmdSetPrimitiveTopologyEXT)
    SCENE_DYN(CmdSetProvokingVertexModeEXT)
    SCENE_DYN(CmdSetRasterizationSamplesEXT)
    SCENE_DYN(CmdSetRasterizationStreamEXT)
    SCENE_DYN(CmdSetRasterizerDiscardEnable)
    SCENE_DYN(CmdSetRasterizerDiscardEnableEXT)
    DYNAMIC(CmdSetRayTracingPipelineStackSizeKHR)
    SCENE_DYN(CmdSetRenderingAttachmentLocations)
    SCENE_DYN(CmdSetRenderingAttachmentLocationsKHR)
    SCENE_DYN(CmdSetRenderingInputAttachmentIndices)
    SCENE_DYN(CmdSetRenderingInputAttachmentIndicesKHR)
    SCENE_DYN(CmdSetRepresentativeFragmentTestEnableNV)
    SCENE_DYN(CmdSetSampleLocationsEXT)
    SCENE_DYN(CmdSetSampleLocationsEnableEXT)
    SCENE_DYN(CmdSetSampleMaskEXT)
    SCENE_DYN(CmdSetShadingRateImageEnableNV)
    DYNAMIC(CmdSetStencilCompareMask)
    DYNAMIC(CmdSetStencilOp)
    DYNAMIC(CmdSetStencilOpEXT)
    DYNAMIC(CmdSetStencilReference)
    DYNAMIC(CmdSetStencilWriteMask)
    SCENE_DYN(CmdSetTessellationDomainOriginEXT)
    SCENE_DYN(CmdSetVertexInputEXT)
    SCENE_DYN(CmdSetViewportShadingRatePaletteNV)
    SCENE_DYN(CmdSetViewportSwizzleNV)
    SCENE_DYN(CmdSetViewportWScalingEnableNV)
    SCENE_DYN(CmdSetViewportWScalingNV)
#undef HARD
#undef SCENE_DYN
#undef DYNAMIC
#undef UNBOUND
#undef SCOPED
    return real;
}
}
