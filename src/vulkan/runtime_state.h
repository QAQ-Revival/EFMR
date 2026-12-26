#pragma once
#include "api.h"
#include "shader/graphics.h"
#include "script/reload.h"
#include "script/mods_shortcut.h"
#include "script/key_latch.h"
#include "analysis/hunting.h"
#include "compute/kernels.h"
#include "draw/graphics_cache.h"
#include "draw/mesh_cache.h"
#include "draw/history_streams.h"
#include "draw/file_meshes.h"
#include "draw/state.h"
#include "frame/activity.h"
#include "frame/control.h"
#include "frame/diagnostics.h"
#include "frame/frame_clock.h"
#include "frame/frame_trace.h"
#include "frame/metrics.h"
#include "frame/memory_budget.h"
#include "frame/surface.h"
#include "recording.h"
#include "ttl/sampler_cache.h"
#include "ttl/live.h"
#include "ui/probe.h"
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <shared_mutex>

namespace ef::vk {
namespace fs = std::filesystem;
class PrivateRenderer;

// One active game device. The registry lock also protects borrowed mappings
// and script execution. Driver calls that may block on submission happen outside it.
struct Runtime {
    std::shared_mutex guard;
    VkDevice device{};
    VkPhysicalDevice physical{};
    VkPhysicalDeviceMemoryProperties memory{};
    MemoryBudget budget;
    ef::Scripts scripts;
    ef::ScriptReload scriptReload;
    // While hidden, every draw keeps its original commands and the
    // native menus are neither painted nor given input.
    ef::ModsShortcut mods;
    ef::FrameworkKeys shortcuts;
    ef::Activity activity;
    ControlState control;
    UiProbe uiProbe;
    Hunting hunting;
    ef::Kernels kernels;
    ef::FileMeshes<Upload> uploads;
    ef::MeshCache<Upload> meshes;
    ef::HistoryStreams history;
    std::unordered_map<VkBuffer, Region> buffers;
    std::unordered_map<VkDeviceMemory, Mapping> mapped;
    std::unordered_map<VkCommandBuffer, CommandState> commands;
    std::unordered_map<VkCommandBuffer,Recording> recordings;
    ef::UploadBudget mirrors;
    std::chrono::steady_clock::time_point saved;
    u32 windowW=1,windowH=1;
    struct CommandOwner {VkCommandPool pool{};bool primary{};};
    std::unordered_map<VkCommandBuffer,CommandOwner> pools;
    std::unordered_map<VkPipeline, GraphicsPipeline> pipelines;
    std::unordered_map<VkPipeline,ComputePipeline> computePipelines;
    std::atomic_uint postfxTwins{};
    DescriptorState desc;
    ttl::SamplerCache replaySamplers;
    std::shared_ptr<ttl::LiveDevice> transparency;
    VkDescriptorSetLayout fxLayout{};
    bool independentBlend{};
    GraphicsSources graphicsSources;
    GraphicsCache graphicsCache;
    std::shared_ptr<struct VariantWarmer> variantWarmer;
    u32 maxSets{};
    VkDeviceSize uniformRefAlignment{},storageRefAlignment{};
    VkDeviceSize texelAlignment{};
    u32 maxTexels{};
    ef::View transparent,opaque;
    std::unordered_map<VkSwapchainKHR,Surface> surfaces;
    std::shared_ptr<PrivateRenderer> offscreen;
    std::shared_ptr<uint64_t> privateBytes;
    VkQueue privateQueue{};
    u32 privateFamily=UINT32_MAX;
    std::unordered_map<VkQueue,u32> queues;
    std::vector<VkQueueFamilyProperties> families;
    std::atomic_bool reloadUI{};
    std::atomic_bool watchDepthCopy{};
    std::atomic_bool watchRaster{};
    std::atomic_bool watchViewport{};
    std::atomic_bool watchVertices{};
    // Set only after a module actually matched. A legacy DX11 hash in a
    // loaded file must not add pipeline lookups to unrelated draws.
    bool watchShaderCommands{};
    // Matched modules whose commands all wait for a scaled follow anchor.
    // Unscaled players keep the same draw paths as without those sections.
    bool watchScaledCommands{};
    std::atomic_bool scaledVertices{};
    bool shader_watch() const {return watchShaderCommands || (watchScaledCommands && scripts.follow_active());}
    void link_shaders(GraphicsPipeline &pipeline);
    std::atomic_bool watchRestore{};
    // Caller holds guard. Only a subsequent successful primary begin may opt in.
    void setRestoreTracking(bool enabled) {
        if (watchRestore.exchange(enabled,std::memory_order_relaxed)!=enabled)
            for (auto &[_,state]:commands) {state.restore.reject();state.scene.primary=false;}
    }
    uint64_t nextResource{};
    uint64_t nextPosePass{};
    u32 frame=1,lastFrame=1;
    std::unordered_map<VkPipelineLayout,std::shared_ptr<PipelineLayout>> layouts;
    fs::path base;
    Diagnostics diagnostics;
    std::ofstream log;
    std::chrono::steady_clock::time_point last;
    std::chrono::steady_clock::time_point started;
    ef::FrameClock clock;
    ef::FrameTrace transitions;
    ef::FrameTimes frameTimes;
    uint64_t lastFocusSample{};
    u32 traceMenu{};
    bool reloadKey{}, paintedOnce{},replayedOnce{};
    Metrics metrics;
};

extern Runtime *rt;
extern std::atomic<VkDevice> active;
extern std::atomic_bool track_meshes;
} // namespace ef::vk
