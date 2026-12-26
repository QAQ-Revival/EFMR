#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "script/setup.h"
#include "uid/service.h"
#include "game/lod_lock.h"
#include "game/camera.h"
#include "game/squad_fx.h"
#include "game/crash_upload.h"
#include "frame/streamline.h"
#include "frame/hdr_output.h"
#include "frame/key_input.h"
#include "draw/hdr_twin.h"

namespace ef::vk {
VkResult VKAPI_CALL onCreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
        const VkAllocationCallbacks *allocator, VkDevice *device) {
    VkPhysicalDeviceProperties p;
    api.GetPhysicalDeviceProperties(gpu, &p);
    if (active.load() || p.vendorID != 0x10de || p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        return api.CreateDevice(gpu,info,allocator,device);
    auto request=*info;
    std::optional<ScriptSetup> setup;
    try {setup.emplace(rt->base/"Mods");} catch (...) {}
    ef::ComputeQueue queue;
    bool reserved=queue.reserve(gpu,request,api.GetPhysicalDeviceQueueFamilyProperties,setup && setup->needs_graphics());
    auto result=api.CreateDevice(gpu,&request,allocator,device);
    if (result!=VK_SUCCESS && reserved) {
        queue.family=UINT32_MAX;
        result=api.CreateDevice(gpu,info,allocator,device);
    }
    if (result!=VK_SUCCESS) return result;
    std::unique_lock lock(rt->guard);
    if (rt->device) return result;
    rt->device = *device;
    rt->physical=gpu;
    rt->independentBlend=info->pEnabledFeatures && info->pEnabledFeatures->independentBlend;
    for (auto p=static_cast<const VkBaseInStructure *>(info->pNext);p;p=p->pNext)
        if (p->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
            rt->independentBlend=reinterpret_cast<const VkPhysicalDeviceFeatures2 *>(p)->features.independentBlend;
    rt->clock={};rt->transitions={};rt->frameTimes={};rt->frame=rt->lastFrame=1;
    rt->metrics.samples.clear();rt->metrics.sampleStart=0;rt->metrics.reports=0;
    rt->metrics.currentPipelines={};rt->metrics.slowestPipelines={};
    reset_keys();rt->traceMenu=0;
    rt->maxSets=p.limits.maxBoundDescriptorSets;
    rt->uniformRefAlignment=p.limits.minUniformBufferOffsetAlignment;
    rt->storageRefAlignment=p.limits.minStorageBufferOffsetAlignment;
    rt->texelAlignment=p.limits.minTexelBufferOffsetAlignment;
    rt->maxTexels=p.limits.maxTexelBufferElements;
    rt->graphicsCache.start(*device,api.device,p,rt->base,rt->log);
    rt->replaySamplers.start(*device,api.CreateSampler,api.DestroySampler,p.limits.maxSamplerAllocationCount);
    VkDescriptorSetLayoutBinding extras[]={
        {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT},
        {1,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {2,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {3,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT}
    };
    VkDescriptorSetLayoutCreateInfo fx{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    fx.bindingCount=u32(std::size(extras));fx.pBindings=extras;
    if (api.CreateDescriptorSetLayout(*device,&fx,nullptr,&rt->fxLayout)!=VK_SUCCESS) rt->fxLayout=nullptr;
    rt->transparent.data=std::make_shared<ef::Data>();
    rt->transparent.data->image=true;
    rt->transparent.data->width=rt->transparent.data->height=1;
    rt->opaque.data=std::make_shared<ef::Data>(*rt->transparent.data);
    rt->opaque.data->opaqueBlank=true;
    api.GetPhysicalDeviceMemoryProperties(gpu, &rt->memory);
    rt->budget.start(gpu,rt->memory,p.apiVersion);
    u32 familyCount=0;
    api.GetPhysicalDeviceQueueFamilyProperties(gpu,&familyCount,nullptr);
    rt->families.resize(familyCount);
    api.GetPhysicalDeviceQueueFamilyProperties(gpu,&familyCount,rt->families.data());
    queue.timestampPeriod=p.limits.timestampPeriod;
    try {
        rt->kernels.start(*device,rt->memory,queue,api.device,rt->log);
        rt->kernels.advance_images(GetTickCount64());
        rt->scripts.set_dispatch([](const fs::path &path,ef::Compute &cs){
            Timing::Measure measure{rt->metrics.gpuCost};
            const auto result=rt->kernels.execute(path,cs);
            auto u8=path.filename().u8string();
            auto &cost=rt->metrics.costs[std::string(u8.begin(),u8.end())];
            cost.ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-measure.start).count();
            ++cost.calls;
            return result;
        });
        if (setup) setup->activate(rt->scripts);
        else rt->scripts.load(rt->base/"Mods");
        if (queue.family<rt->families.size() && (rt->families[queue.family].queueFlags&VK_QUEUE_GRAPHICS_BIT)) {
            // Work on the same private queue as compute. Do not submit to or
            // wait for an application queue, or cross graphics families.
            bool compatible=true;
            for (const auto i:queue.families)
                if (i!=queue.family && (rt->families[i].queueFlags&VK_QUEUE_GRAPHICS_BIT)) compatible=false;
            if (compatible) {
                rt->privateFamily=queue.family;
                api.GetDeviceQueue(*device,queue.family,queue.index,&rt->privateQueue);
            }
        }
        rt->kernels.prewarm(rt->scripts.compute_files());
        rt->activity.configure(rt->scripts);
        rt->uiProbe.configure(rt->base,rt->log);
        rt->hunting.configure(rt->base,rt->log);
        if (rt->hunting.watches_streamline()) watch_streamline();
        hdr_configure();
        configure_scene();
        const auto &stats=rt->scripts.stats();
        rt->watchViewport.store(stats.graphicsPasses!=0,std::memory_order_relaxed);
        rt->watchVertices.store(stats.vertexSelectors!=0,std::memory_order_relaxed);
        uid::configure(rt->base,rt->scripts,rt->log);
        rt->mods.configure(rt->scripts,rt->log);
        lod::configure(rt->scripts.options().lod0,rt->log);
        camera::configure(rt->base,rt->scripts,rt->log);
        squad::configure(rt->base,rt->scripts,rt->log);
        crash_upload::configure(rt->scripts.options().blockLogUpload,rt->log);
        if (stats.uidLegacy || stats.uidConflicts) rt->log<<"UID scripts verified="<<stats.uidLegacy
            <<" unrecognised="<<stats.uidConflicts<<'\n';
        rt->log<<"scripts="<<stats.files<<" instructions="<<stats.actions<<" selectors="<<stats.selectors
               <<" callbacks="<<stats.callbacks<<" compute_family="<<queue.family
               <<" privatePasses="<<stats.privatePasses<<" privateGraphics="<<bool(rt->privateQueue)
               <<" nativeEntries="<<stats.nativeEntries<<" fallbackPacks="<<stats.fallbackPacks
               <<" shaderPredicates="<<stats.shaderPredicates<<" unsupportedRegex="<<stats.unsupportedRegex
               <<" shaderOverrides="<<stats.shaderOverrides<<" shaderConflicts="<<stats.shaderConflicts
               <<" unprovided="<<stats.unprovided<<std::endl;
        rt->log<<rt->scripts.unprovided();
        if (stats.nativeTranslucency) rt->log<<"TTL: validated depth-copy replay enabled with opaque fallback\n";
        else if (stats.opaqueTranslucency) rt->log<<"TTL: opaque fallback from first draw (capture inactive)\n";
        if (stats.fallbackPacks) rt->log<<rt->scripts.diagnostics(8);
        rt->log << p.deviceName << std::endl;
    } catch (...) {
        rt->log << "Rule loading failed. Leaving draws unchanged." << std::endl;
        rt->scripts=ef::Scripts{};
    }
    rt->shortcuts.configure(rt->scripts,rt->hunting.enabled(),rt->log);
    control_loaded();
    rt->started=rt->last = std::chrono::steady_clock::now();
    track_meshes.store(true);
    active.store(*device);
    return result;
}
void VKAPI_CALL onDestroyDevice(VkDevice d, const VkAllocationCallbacks *a) {
    if (d && d == active.load()) {
        std::unique_lock lock(rt->guard);
        active.store(nullptr);
        rt->setRestoreTracking(false);
        uid::report(rt->log);
        uid::suspend();
        crash_upload::report(rt->log);
        track_meshes.store(false);
        rt->watchRaster.store(false,std::memory_order_relaxed);
        rt->watchViewport.store(false,std::memory_order_relaxed);
        rt->watchVertices.store(false,std::memory_order_relaxed);
        rt->watchShaderCommands=rt->watchScaledCommands=false;
        rt->scaledVertices.store(false,std::memory_order_relaxed);
        rt->watchDepthCopy.store(false,std::memory_order_relaxed);
        rt->scriptReload.close();
        // The compiler only uses owned snapshots, never the registry lock.
        // Join it before retiring any device resources or the pipeline cache.
        rt->variantWarmer.reset();
        rt->reloadKey=false;
        close_control();
        for (auto &[chain,surface]:rt->surfaces) close_surface(surface);
        hdr_close();
        rt->surfaces.clear();rt->queues.clear();rt->families.clear();
        rt->offscreen.reset();rt->privateBytes.reset();rt->privateQueue={};rt->privateFamily=UINT32_MAX;
        rt->activity.close();
        if (!rt->scripts.persist(rt->base/"efmr-user.ini"))
            rt->log<<"Could not save pending settings on device shutdown"<<std::endl;
        rt->scripts=ef::Scripts{};
        while (!rt->recordings.empty()) reset_recording(rt->recordings.begin()->first,true);
        release_scene();
        release_luminance();
        rt->transparency.reset();
        rt->replaySamplers.close();
        rt->kernels.stop();
        rt->uploads.clear();
        rt->meshes={};
        rt->history={};
        rt->buffers.clear();
        rt->mapped.clear();
        rt->commands.clear();
        rt->pools.clear();
        for(auto &[_,p]:rt->pipelines) p.release_variants(d);
        rt->pipelines.clear();
        rt->graphicsSources.clear();
        rt->graphicsCache.close(d,rt->log);
        rt->layouts.clear();
        rt->desc={};
        rt->transparent={};rt->opaque={};
        if (rt->fxLayout) api.DestroyDescriptorSetLayout(d,rt->fxLayout,nullptr);
        rt->fxLayout=nullptr;
        rt->device = nullptr;
        rt->physical=nullptr;
    }
    api.DestroyDevice(d, a);
}
} // namespace ef::vk
