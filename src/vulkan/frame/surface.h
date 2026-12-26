#pragma once
#include <vulkan/vulkan.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <tuple>
#include <vector>

namespace ef {struct GraphicsPass;}
namespace ef::vk {
struct OverlayTargets;
// A value snapshot can outlive the registry lock across QueuePresentKHR.
// No Vulkan object or pointer into the application's present info escapes.
struct SurfacePresent {
    uint32_t frame,index;
    uint64_t chain,image;
    VkFormat format;
    VkColorSpaceKHR colorSpace;
    VkExtent2D extent;
    void write(std::ostream &log,VkResult result,bool group) const;
};

struct OverlayPipeline {
    static constexpr uint32_t capacity=8,firstImage=132;
    VkPipeline handle{};
    std::array<int16_t,capacity> sources{};
    uint32_t count{};
};
// One fully recorded window draw. Its command buffer pins all sampled
// images and owns a separate coherent uniform range for each draw.
struct OverlayDraw {
    VkPipeline pipeline{};
    uint32_t count{},instances{},first{},firstInstance{};
    std::array<VkImageView,OverlayPipeline::capacity> images{};
    unsigned char *params{};
};
struct SurfaceSlot {
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkFence complete{};
    VkDescriptorPool descriptorPool{};
    std::vector<VkDescriptorSet> sets;
    std::shared_ptr<OverlayTargets> targets;
    std::vector<OverlayDraw> draws;
    uint32_t recordedFrame{};
    bool submitted{};
};
struct SurfaceImage {
    VkImage image{};
    VkImageView view{};
    VkFramebuffer framebuffer{};
    // Reacquiring this image orders the next signal after the previous
    // present wait. A recording fence alone cannot establish that order.
    VkSemaphore ready{};
    std::array<SurfaceSlot,2> recordings;
    bool lastWasSpare{},spareFailed{};
};
struct Surface {
    VkFormat format{};
    VkColorSpaceKHR colorSpace{};
    VkExtent2D extent{};
    VkRenderPass pass{};
    VkDescriptorSetLayout descriptors{};
    VkPipelineLayout layout{};
    VkSampler sampler{};
    std::vector<SurfaceImage> slots;
    // Acquire under the registry. A presenter can keep the slot alive
    // across a driver call but must release this before relocking it.
    std::unique_ptr<std::mutex> menuFlight=std::make_unique<std::mutex>();
    using PipelineKey=std::tuple<std::filesystem::path,std::filesystem::path,bool,bool,
        std::shared_ptr<const GraphicsPass>,VkFormat,uint32_t,uint32_t>;
    std::map<PipelineKey,OverlayPipeline> pipelines;
    uint32_t family=UINT32_MAX;
    bool failed{};

    // Swapchain images are not created through vkCreateImage. Use only
    // the complete image list returned to the application for live draws.
    std::vector<VkImage> registered;
    uint64_t firstSerial{};
    // HDR output: registered holds runtime stand-ins, not the images below.
    bool standIns{};
    uint64_t serial(VkImage image) const noexcept;

    // Borrowed images only. The menu may never initialise its slots.
    struct {
        std::vector<VkImage> images;
        uint64_t first{};
        uint32_t frame{};
    } trace;
    void capture_images(uint32_t frame,VkDevice device,VkSwapchainKHR chain,PFN_vkGetSwapchainImagesKHR get) noexcept;
    uint64_t trace_image(uint32_t frame,VkImage image) const noexcept;
    std::optional<SurfacePresent> presentation(uint32_t frame,uint32_t index) const noexcept;
};

bool make_surface(VkSwapchainKHR chain,Surface &surface,uint32_t family);
bool make_overlay_layout(Surface &surface);
bool make_overlay_slot(SurfaceSlot &slot,uint32_t family);
void close_surface(Surface &surface);
void await_menu_image(const VkPresentInfoKHR &present,std::unique_lock<std::shared_mutex> &registry);
VkSemaphore paint(VkQueue queue,const VkPresentInfoKHR &present,std::unique_lock<std::shared_mutex> *registry=nullptr);
} // namespace ef::vk
