#pragma once
#include "efmi/resources.h"
#include <vulkan/vulkan.h>

namespace ef {
struct ComputeQueue {
    u32 family=UINT32_MAX, index=0;
    std::vector<VkDeviceQueueCreateInfo> infos;
    std::vector<float> priorities;
    std::vector<u32> families;
    u32 timestampBits{};
    float timestampPeriod{};
    bool reserve(VkPhysicalDevice gpu, VkDeviceCreateInfo &create, PFN_vkGetPhysicalDeviceQueueFamilyProperties properties,
                 bool preferGraphics=false);
};
// CPU wall time, including the wait for the private queue. Image staging
// uses that same queue but can also happen outside a compute dispatch.
struct ComputeStats {
    uint64_t cpuHead{},gpuHead{};
    uint64_t cpuWeighted{},gpuWeighted{};
    uint64_t cpuShape{},gpuShape{},zeroShape{};
    uint64_t small{},dispatches{},images{},repacked{},submitNs{},waitNs{},imageWaitNs{},readbackNs{},readbackBytes{};
    uint64_t staticUploads{},staticHits{},staticBytesSaved{};
    uint64_t sparseUploads{},sparseHits{},sparseBytesSaved{};
    uint64_t inputBytes{},trimmedBytes{},replays{},comparisons{};
    uint64_t directReplays{},replayBytes{};
    uint64_t batches{},mergedDispatches{},localBatches{};
    uint64_t samples{},sampledWaitNs{};
    uint64_t compiled{},shared{},compileNs{},pipelineNs{},decodeNs{},decoded{},reducedImages{};
    uint64_t precompiled{},backgroundNs{},firstUseNs{},reloadHits{};
    uint64_t fileBytes{},peakFileBytes{},fileShares{},evictedFiles{},evictedBytes{};
    uint64_t reusedImages{},changedImages{};
    double sampledGpuNs{};
};
class Kernels {
    struct Impl;
    std::unique_ptr<Impl> context;
public:
    Kernels();
    ~Kernels();
    void start(VkDevice device,const VkPhysicalDeviceMemoryProperties &memory, const ComputeQueue &queue,
        PFN_vkGetDeviceProcAddr get, std::ostream &log);
    void stop();
    void reload();
    void prewarm(std::vector<std::filesystem::path> files);
    void finish_prewarm();
    ComputeStats take_stats();
    void advance_images(uint64_t ms);
    void image_budget(uint64_t usage,uint64_t budget,uint64_t capacity);
    bool execute(const std::filesystem::path &file, Compute &cs);
    // A nonzero limit asks for a material copy without oversized DDS levels.
    std::shared_ptr<Texture> image(const View &source,u32 limit=0);
};
} // namespace ef
