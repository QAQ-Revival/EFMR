#include "hdr_scene.h"
#include "vulkan/runtime_state.h"
#include <algorithm>
#include <map>
#include <ostream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ef::vk {
namespace {
constexpr VkFormat format=VK_FORMAT_R16G16B16A16_SFLOAT;

struct Registered {
    SceneRecord record; // empty once a newer frame was presented first
    uint64_t order{};
};
struct State {
    VkDevice device{};
    VkRenderPass pass{};
    bool tried{};
    std::shared_ptr<SceneTarget> current;
    // At most one per stand-in. A newer entry for another stand-in may come
    // from a frame recorded before this present, so only older ones expire.
    std::unordered_map<VkImage,Registered> registered;
    // The encoder reads the last handed-out image after this call returns.
    std::shared_ptr<SceneTarget> shown;
    uint64_t next{};
    const char *cause{},*expected{};
    std::map<std::string_view,u32> lost;
    u32 copied{};
} state;

VkRenderPass make_pass() {
    VkAttachmentDescription colour{};
    colour.format=format;colour.samples=VK_SAMPLE_COUNT_1_BIT;
    colour.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;colour.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    colour.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;colour.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colour.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    colour.finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount=1;subpass.pColorAttachments=&ref;
    constexpr auto writes=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto reads=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    // The previous frame's encoder may still sample the image; the encoder
    // of this frame samples it after the pass.
    const VkSubpassDependency deps[]{
        {VK_SUBPASS_EXTERNAL,0,reads|writes,writes,0,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
        {0,VK_SUBPASS_EXTERNAL,writes,reads,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT}
    };
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=1;rp.pAttachments=&colour;
    rp.subpassCount=1;rp.pSubpasses=&subpass;
    rp.dependencyCount=2;rp.pDependencies=deps;
    VkRenderPass pass{};
    return api.CreateRenderPass(rt->device,&rp,nullptr,&pass)==VK_SUCCESS?pass:nullptr;
}

bool create(SceneTarget &t,VkExtent2D extent) {
    const auto device=t.device=rt->device;
    t.extent=extent;
    VkFormatProperties properties{};
    api.GetPhysicalDeviceFormatProperties(rt->physical,format,&properties);
    constexpr auto needs=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((properties.optimalTilingFeatures&needs)!=needs) return false;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType=VK_IMAGE_TYPE_2D;ci.extent={extent.width,extent.height,1};ci.format=format;
    ci.arrayLayers=ci.mipLevels=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;
    // Transfer source only for test readback.
    ci.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (api.CreateImage(device,&ci,nullptr,&t.image)!=VK_SUCCESS) {t.image=nullptr;return false;}
    VkMemoryRequirements req{};
    api.GetImageMemoryRequirements(device,t.image,&req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize=req.size;
    const auto &m=rt->memory;
    for (u32 i=0;i<m.memoryTypeCount && !t.memory;++i) {
        if (!(req.memoryTypeBits&(1u<<i)) || !(m.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) continue;
        ai.memoryTypeIndex=i;
        if (api.AllocateMemory(device,&ai,nullptr,&t.memory)!=VK_SUCCESS) t.memory=nullptr;
    }
    if (!t.memory || api.BindImageMemory(device,t.image,t.memory,0)!=VK_SUCCESS) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=t.image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if (api.CreateImageView(device,&vi,nullptr,&t.view)!=VK_SUCCESS) {t.view=nullptr;return false;}
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=state.pass;fi.attachmentCount=1;fi.pAttachments=&t.view;
    fi.width=extent.width;fi.height=extent.height;fi.layers=1;
    if (api.CreateFramebuffer(device,&fi,nullptr,&t.framebuffer)!=VK_SUCCESS) {t.framebuffer=nullptr;return false;}
    return true;
}
}

SceneTarget::~SceneTarget() {
    if (framebuffer) api.DestroyFramebuffer(device,framebuffer,nullptr);
    if (view) api.DestroyImageView(device,view,nullptr);
    if (image) api.DestroyImage(device,image,nullptr);
    if (memory) api.FreeMemory(device,memory,nullptr);
}

VkRenderPass hdr_scene_pass() {
    if (!state.tried) {
        state.tried=true;
        state.device=rt->device;
        state.pass=make_pass();
        if (!state.pass) rt->log<<"HDR scene pass unavailable"<<std::endl;
    }
    return state.pass;
}

std::shared_ptr<SceneTarget> hdr_scene_target(VkExtent2D extent) {
    if (!hdr_scene_pass() || !extent.width || !extent.height || extent.width>16384 || extent.height>16384) return {};
    auto &current=state.current;
    if (current && current->extent.width==extent.width && current->extent.height==extent.height) return current;
    auto fresh=std::make_shared<SceneTarget>();
    if (!create(*fresh,extent)) {
        rt->log<<"HDR scene image "<<extent.width<<'x'<<extent.height<<" unavailable"<<std::endl;
        return {};
    }
    rt->log<<"HDR scene image "<<extent.width<<'x'<<extent.height<<std::endl;
    return current=std::move(fresh);
}

void hdr_scene_register(VkImage standIn,SceneRecord record) {
    state.registered[standIn]={std::move(record),++state.next};
    state.cause=state.expected=nullptr;
}

void hdr_scene_lost(const char *cause) noexcept {
    if (!state.cause) state.cause=cause;
}
void hdr_scene_expect(const char *step) noexcept {state.expected=step;}

void hdr_scene_report(std::ostream &log) {
    if (state.copied) log<<" copied="<<std::exchange(state.copied,0u);
    const char *separator=" lost=";
    for (const auto &[cause,count]:state.lost) {
        log<<separator<<cause<<':'<<count;
        separator=",";
    }
    state.lost.clear();
}

std::optional<HdrScene> hdr_scene_for(VkImage standIn) {
    const char *cause=state.cause?state.cause:state.expected?state.expected:"no-scene";
    state.cause=state.expected=nullptr;
    auto lost=[](const char *why)->std::optional<HdrScene> {++state.lost[why];return {};};
    const auto found=state.registered.find(standIn);
    if (found==state.registered.end()) return lost(cause);
    const auto taken=std::move(found->second);
    state.registered.erase(found);
    const auto &r=taken.record;
    if (!r.target) return lost("expired");
    for (auto &[_,entry]:state.registered) if (entry.order<=taken.order) entry.record={};
    // The game may have destroyed its LUT view since the frame was recorded.
    const auto lut=rt->desc.imageViews.find(r.lut);
    if (lut==rt->desc.imageViews.end() || lut->second.serial!=r.lutSerial) return lost("lut-view");
    state.copied+=r.copies!=0;
    state.shown=r.target;
    HdrScene scene{r.target->view,r.target->extent,r.lut,r.lutWidth,r.lutHeight};
    std::copy(std::begin(r.scaleBias),std::end(r.scaleBias),scene.scaleBias);
    return scene;
}

void release_hdr_scene() {
    state.registered.clear();
    state.shown.reset();
    state.current.reset();
    if (state.pass) api.DestroyRenderPass(state.device,state.pass,nullptr);
    state={};
}
}
