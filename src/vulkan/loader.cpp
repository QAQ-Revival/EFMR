#include "vulkan/runtime_state.h"
#include "runtime.h"
#include "hooks.h"
#include "draw/restore_gate.h"
#include "game/crash_upload.h"
#include <MinHook.h>
#include <cstring>
#include <type_traits>

namespace ef::vk {
// Observe public Vulkan loader entry points. Device commands always
// dispatch through the loader, including when a presentation layer is used.
Loader api{};
Runtime *rt;
std::atomic<VkDevice> active{};
std::atomic_bool track_meshes{};

namespace {
// Promoted commands can have distinct core and extension entry points.
// Keep the original function for each name and lookup route: forwarding
// through the core export can fail on a device using only the extension.
template<class Fn,auto handler,bool deviceLookup,bool extension> struct Route;
template<typename R,typename... Args,auto handler,bool deviceLookup,bool extension>
struct Route<R (VKAPI_PTR *)(Args...),handler,deviceLookup,extension> {
    using Fn=R (VKAPI_PTR *)(Args...);
    static inline std::atomic<Fn> next{};
    static R VKAPI_CALL call(Args... args) {return handler(next.load(),args...);}
    static PFN_vkVoidFunction bind(PFN_vkVoidFunction real) {
        next.store(reinterpret_cast<Fn>(real));
        return reinterpret_cast<PFN_vkVoidFunction>(call);
    }
};

template<bool deviceLookup>
PFN_vkVoidFunction intercept(const char *name, PFN_vkVoidFunction real) {
    if (!real) return nullptr;
#define ROUTE(fn,suffix,alias) if (!std::strcmp(name,"vk" #fn suffix)) return Route<PFN_vk##fn,on##fn,deviceLookup,alias>::bind(real);
#define PROMOTED(fn,suffix) ROUTE(fn,"",false) ROUTE(fn,#suffix,true)
    PROMOTED(BindBufferMemory2,KHR)
    PROMOTED(MapMemory2,KHR)
    PROMOTED(UnmapMemory2,KHR)
    PROMOTED(CreateDescriptorUpdateTemplate,KHR)
    PROMOTED(UpdateDescriptorSetWithTemplate,KHR)
    PROMOTED(DestroyDescriptorUpdateTemplate,KHR)
    PROMOTED(CmdBindDescriptorSets2,KHR)
    PROMOTED(CmdBindIndexBuffer2,KHR)
    PROMOTED(CmdBindVertexBuffers2,EXT)
    PROMOTED(CreateRenderPass2,KHR)
    PROMOTED(CmdBeginRenderPass2,KHR)
    PROMOTED(CmdBeginRendering,KHR)
    ROUTE(CmdEndRenderPass,"",false)
    PROMOTED(CmdEndRenderPass2,KHR)
    PROMOTED(CmdEndRendering,KHR)
    ROUTE(CmdPipelineBarrier,"",false)
    PROMOTED(CmdPipelineBarrier2,KHR)
    ROUTE(CmdSetViewport,"",false)
    ROUTE(CmdSetScissor,"",false)
    PROMOTED(CmdSetViewportWithCount,EXT)
    PROMOTED(CmdSetScissorWithCount,EXT)
    PROMOTED(CmdSetDepthTestEnable,EXT)
    PROMOTED(CmdSetDepthWriteEnable,EXT)
    PROMOTED(CmdSetDepthCompareOp,EXT)
    PROMOTED(CmdSetStencilTestEnable,EXT)
    PROMOTED(CmdCopyBufferToImage2,KHR)
    PROMOTED(CmdCopyImageToBuffer2,KHR)
    ROUTE(CmdCopyImageToBuffer,"",false)
    ROUTE(CmdCopyQueryPoolResults,"",false)
    ROUTE(CmdDrawIndexedIndirect,"",false)
    ROUTE(CmdDraw,"",false)
    ROUTE(CmdDrawIndirect,"",false)
    ROUTE(CmdDispatch,"",false)
    ROUTE(CmdDispatchIndirect,"",false)
    PROMOTED(CmdDispatchBase,KHR)
    PROMOTED(CmdDrawIndirectCount,KHR)
    PROMOTED(CmdDrawIndexedIndirectCount,KHR)
    PROMOTED(CmdCopyImage2,KHR)
    PROMOTED(CmdBlitImage2,KHR)
    PROMOTED(CmdResolveImage2,KHR)
    ROUTE(CmdClearColorImage,"",false)
    ROUTE(CmdCopyImage,"",false)
    ROUTE(CmdBlitImage,"",false)
    ROUTE(CmdResolveImage,"",false)
    PROMOTED(CmdCopyBuffer2,KHR)
    ROUTE(CmdUpdateBuffer,"",false)
    ROUTE(CmdFillBuffer,"",false)
    PROMOTED(QueueSubmit2,KHR)
    ROUTE(CmdExecuteCommands,"",false)
    ROUTE(EndCommandBuffer,"",false)
    ROUTE(SetLatencyMarkerNV,"",false)
#undef PROMOTED
#undef ROUTE
#define ENTRY(fn) if (api.fn && !std::strcmp(name, "vk" #fn)) return reinterpret_cast<PFN_vkVoidFunction>(&on##fn);
    ENTRY(CreateDevice)
    ENTRY(CreateRenderPass)
    ENTRY(DestroyRenderPass)
    ENTRY(CreateFramebuffer)
    ENTRY(DestroyFramebuffer)
    ENTRY(CmdBeginRenderPass)
    ENTRY(DestroyDevice)
    ENTRY(CreateBuffer)
    ENTRY(DestroyBuffer)
    ENTRY(CreateBufferView)
    ENTRY(DestroyBufferView)
    ENTRY(BindBufferMemory)
    ENTRY(MapMemory)
    ENTRY(UnmapMemory)
    ENTRY(FreeMemory)
    ENTRY(BeginCommandBuffer)
    ENTRY(ResetCommandBuffer)
    ENTRY(AllocateCommandBuffers)
    ENTRY(FreeCommandBuffers)
    ENTRY(DestroyCommandPool)
    ENTRY(ResetCommandPool)
    ENTRY(CreateGraphicsPipelines)
    ENTRY(CreateComputePipelines)
    ENTRY(CreateShaderModule)
    ENTRY(CreateImage)
    ENTRY(CreateImageView)
    ENTRY(DestroyImage)
    ENTRY(DestroyImageView)
    ENTRY(CmdCopyBufferToImage)
    ENTRY(CmdCopyBuffer)
    ENTRY(DestroyShaderModule)
    ENTRY(CreatePipelineLayout)
    ENTRY(DestroyPipelineLayout)
    ENTRY(CreateDescriptorSetLayout)
    ENTRY(CreateSampler)
    ENTRY(DestroySampler)
    ENTRY(DestroyDescriptorSetLayout)
    ENTRY(AllocateDescriptorSets)
    ENTRY(FreeDescriptorSets)
    ENTRY(UpdateDescriptorSets)
    ENTRY(CmdBindDescriptorSets)
    ENTRY(ResetDescriptorPool)
    ENTRY(DestroyDescriptorPool)
    ENTRY(DestroyPipeline)
    ENTRY(CmdBindPipeline)
    ENTRY(CmdSetBlendConstants)
    ENTRY(CmdBindIndexBuffer)
    ENTRY(CmdBindVertexBuffers)
    ENTRY(CmdDrawIndexed)
    ENTRY(QueuePresentKHR)
    ENTRY(QueueSubmit)
    ENTRY(CreateSwapchainKHR)
    ENTRY(GetSwapchainImagesKHR)
    ENTRY(DestroySwapchainKHR)
    ENTRY(GetDeviceQueue)
    ENTRY(GetDeviceQueue2)
#undef ENTRY
    return guardRestore<deviceLookup>(name,real);
}

PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice d, const char *name) {
    auto real = api.device(d, name);
    return d && d == active.load() ? intercept<true>(name, real) : real;
}
PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance i, const char *name) {
    auto real = api.instance(i, name);
    if (real && !std::strcmp(name, "vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
    return intercept<false>(name, real);
}

// Streamline creates its device through the loader export and then queries
// commands. Keep both lifecycle exports together so a direct destruction
// also retires the active device before the next creation.
bool device_exports() {
    auto create=reinterpret_cast<void *>(api.CreateDevice);
    auto destroy=reinterpret_cast<void *>(api.DestroyDevice);
    PFN_vkCreateDevice nextCreate{};
    PFN_vkDestroyDevice nextDestroy{};
    if (MH_CreateHook(create,reinterpret_cast<void *>(onCreateDevice),
                      reinterpret_cast<void **>(&nextCreate))!=MH_OK) return false;
    if (MH_CreateHook(destroy,reinterpret_cast<void *>(onDestroyDevice),
                      reinterpret_cast<void **>(&nextDestroy))!=MH_OK) {
        MH_RemoveHook(create);
        return false;
    }
    api.CreateDevice=nextCreate;
    api.DestroyDevice=nextDestroy;
    return true;
}
}

void configure_log(const Diagnostics &settings) {
    const auto &base=rt->base;
    const bool resuming=!rt->diagnostics.enabled;
    rt->diagnostics=settings;
    if (!settings.enabled) {
        rt->log.flush();
        rt->log.setstate(std::ios::failbit);
        return;
    }
    if (resuming) rt->log.clear();
    if (rt->log.is_open()) return;
    keep_capture_log(base);
    // The previous session's log survives one restart, for reports after a
    // crash or hang. A log just kept as a capture is no longer there.
    std::error_code previous;
    fs::rename(base / "efmr.log", base / "efmr.previous.log", previous);
    rt->log.open(base / "efmr.log", std::ios::trunc);
    if (resuming) rt->log<<"EFMR ready "<<EF_BUILD<<std::endl;
}

bool start_runtime(HMODULE loader, const fs::path &base) {
    if (!loader) return false;
    rt = new Runtime();
    rt->base = base;
    configure_log(Diagnostics::read(base).value_or(Diagnostics{}));
#define GET(fn) api.fn = reinterpret_cast<PFN_vk##fn>(GetProcAddress(loader, "vk" #fn));
    EF_VULKAN_API(GET)
#undef GET
    if (!api.CreateDevice || !api.GetPhysicalDeviceProperties || !api.GetPhysicalDeviceMemoryProperties ||
        !api.CreateBuffer || !api.GetBufferMemoryRequirements || !api.AllocateMemory || !api.FreeMemory ||
        !api.MapMemory || !api.UnmapMemory || !api.BindBufferMemory || !api.DestroyBuffer ||
        !api.CmdBindIndexBuffer || !api.CmdBindVertexBuffers || !api.CmdDrawIndexed || !api.CmdDraw) return false;
    if (MH_Initialize() != MH_OK) return false;
    if (!device_exports()) rt->log<<"Direct Vulkan device exports unavailable"<<std::endl;
    const auto ia = reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    const auto da = reinterpret_cast<void *>(GetProcAddress(loader, "vkGetDeviceProcAddr"));
    if (MH_CreateHook(ia, reinterpret_cast<void *>(instance_proc), reinterpret_cast<void **>(&api.instance)) != MH_OK ||
        MH_CreateHook(da, reinterpret_cast<void *>(device_proc), reinterpret_cast<void **>(&api.device)) != MH_OK ||
        MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        MH_Uninitialize();
        rt->log << "Vulkan loader unavailable" << std::endl;
        return false;
    }
    rt->log << "EFMR ready " << EF_BUILD << std::endl;
    start_control(EF_BUILD);
    crash_upload::start(base, rt->log);
    return true;
}
} // namespace ef::vk
