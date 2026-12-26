#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "hdr_output.h"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <set>

namespace ef::vk {
uint64_t Surface::serial(VkImage image) const noexcept {
    if (!firstSerial || !image) return 0;
    const auto it=std::find(registered.begin(),registered.end(),image);
    return it==registered.end()?0:firstSerial+size_t(it-registered.begin());
}

VkResult VKAPI_CALL onGetSwapchainImagesKHR(VkDevice device,VkSwapchainKHR chain,u32 *count,VkImage *images) {
    if (hdr_engaged() && active.load()==device)
        if (auto handled=hdr_device_images(device,chain,count,images)) return *handled;
    auto result=api.GetSwapchainImagesKHR(device,chain,count,images);
    if (result!=VK_SUCCESS || !images || !count || !*count || active.load()!=device) return result;
    try {
        std::unique_lock lock(rt->guard);
        auto it=rt->surfaces.find(chain);
        if (it==rt->surfaces.end()) return result;
        auto &surface=it->second;
        if (surface.firstSerial) return result;
        if (std::any_of(images,images+*count,[](auto image){return !image;})) return result;
        surface.registered.assign(images,images+*count);
        surface.firstSerial=rt->nextResource+1;
        rt->nextResource+=*count;
    } catch (...) { /* A failed registration leaves the game images untouched. */ }
    return result;
}

void Surface::capture_images(uint32_t frame,VkDevice device,VkSwapchainKHR chain,PFN_vkGetSwapchainImagesKHR get) noexcept {
    if (trace.frame==frame) return;
    trace.frame=frame;
    if (trace.first || !get) return;
    try {
        // The game draws into HDR stand-ins, never into the images below.
        std::vector<VkImage> found=standIns?registered:std::vector<VkImage>{};
        auto count=uint32_t(found.size());
        if (!standIns) {
            if (get(device,chain,&count,nullptr)!=VK_SUCCESS || !count) return;
            found.resize(count);
            uint32_t written=count;
            if (get(device,chain,&written,found.data())!=VK_SUCCESS || written!=count ||
                std::any_of(found.begin(),found.end(),[](VkImage image){return !image;})) return;
        } else if (!count) return;
        // Serial allocation and lookup share the runtime guard. Keep this
        // independent of game resource identities and VkImageView lifetimes.
        static uint64_t next=1;
        trace.first=next;
        next+=count;
        trace.images=std::move(found);
    } catch (...) {
        // An unavailable trace must leave both presentation and the menu alone.
    }
}

uint64_t Surface::trace_image(uint32_t frame,VkImage image) const noexcept {
    if (trace.frame!=frame || !trace.first) return 0;
    auto found=std::find(trace.images.begin(),trace.images.end(),image);
    return found==trace.images.end()?0:trace.first+size_t(found-trace.images.begin());
}

std::optional<SurfacePresent> Surface::presentation(uint32_t frame,uint32_t index) const noexcept {
    if (trace.frame!=frame || index>=trace.images.size()) return {};
    return SurfacePresent{frame,index,trace.first,trace.first+index,format,colorSpace,extent};
}

void SurfacePresent::write(std::ostream &log,VkResult result,bool group) const {
    log<<"hunt present frame="<<frame<<" chain=s"<<chain<<" image=swap"<<image<<" index="<<index
       <<" extent="<<extent.width<<'x'<<extent.height<<" vkFormat="<<int(format)
       <<" colorSpace="<<int(colorSpace)<<(group?" groupResult=":" result=")<<int(result)<<'\n';
}

// Present UI work on the same queue that the application uses. Each image
// owns its semaphore, recording, and pinned textures until reacquisition.
void VKAPI_CALL onGetDeviceQueue(VkDevice d,u32 family,u32 index,VkQueue *q) {
    api.GetDeviceQueue(d,family,index,q);
    if (d==active.load() && *q) {
        std::unique_lock lock(rt->guard);
        rt->queues[*q]=family;
    }
}
void VKAPI_CALL onGetDeviceQueue2(VkDevice d,const VkDeviceQueueInfo2 *info,VkQueue *q) {
    api.GetDeviceQueue2(d,info,q);
    if (d==active.load() && *q) {
        std::unique_lock lock(rt->guard);
        rt->queues[*q]=info->queueFamilyIndex;
    }
}
// Only the module file name, never a path.
std::string caller_module(const void *address) {
    HMODULE module{};
    wchar_t path[MAX_PATH]{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address),&module) ||
        !GetModuleFileNameW(module,path,MAX_PATH)) return "-";
    std::wstring name(path);
    name=name.substr(name.find_last_of(L"\\/")+1);
    std::string result;
    for (const auto c:name) result+=c<0x80?char(c):'?';
    return result;
}

// Which colour spaces the display offers, and what the game or Streamline asked for.
static void describe_swapchain(const VkSwapchainCreateInfoKHR &ci,const std::string &caller) {
    auto &log=rt->log;
    log<<"Swapchain create caller="<<caller<<" format="<<ci.imageFormat<<" colorSpace="<<ci.imageColorSpace
       <<" images="<<ci.minImageCount<<" usage=0x"<<std::hex<<ci.imageUsage<<" flags=0x"<<ci.flags<<std::dec
       <<" present="<<ci.presentMode<<" alpha="<<ci.compositeAlpha<<" sharing="<<ci.imageSharingMode
       <<" old="<<(ci.oldSwapchain!=VK_NULL_HANDLE)<<" chain=";
    auto next=static_cast<const VkBaseInStructure *>(ci.pNext);
    if (!next) log<<'-';
    for (bool first=true;next;next=next->pNext,first=false) log<<(first?"":",")<<next->sType;
    log<<" formats=";
    u32 count=0;
    if (rt->physical && api.GetPhysicalDeviceSurfaceFormatsKHR &&
        api.GetPhysicalDeviceSurfaceFormatsKHR(rt->physical,ci.surface,&count,nullptr)==VK_SUCCESS && count && count<=256) {
        std::vector<VkSurfaceFormatKHR> formats(count);
        if (api.GetPhysicalDeviceSurfaceFormatsKHR(rt->physical,ci.surface,&count,formats.data())==VK_SUCCESS)
            for (u32 i=0;i<count;++i) log<<(i?",":"")<<formats[i].format<<'/'<<formats[i].colorSpace;
    } else log<<'-';
    log<<std::endl;
}

VkResult VKAPI_CALL onCreateSwapchainKHR(VkDevice d,const VkSwapchainCreateInfoKHR *ci,const VkAllocationCallbacks *a,VkSwapchainKHR *out) {
    const auto caller=caller_module(_ReturnAddress());
    if (hdr_engaged() && d==active.load())
        if (auto handled=hdr_device_create(d,ci,a,out,caller.c_str())) {
            std::unique_lock lock(rt->guard);
            try {describe_swapchain(*ci,caller);} catch (...) {}
            if (*handled!=VK_SUCCESS) rt->log<<"Swapchain create result="<<*handled<<std::endl;
            return *handled;
        }
    auto result=api.CreateSwapchainKHR(d,ci,a,out);
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        try {describe_swapchain(*ci,caller);} catch (...) {}
        if (result!=VK_SUCCESS) rt->log<<"Swapchain create result="<<result<<std::endl;
    }
    if (result==VK_SUCCESS && d==active.load() && (ci->imageUsage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        && ci->imageArrayLayers==1) {
        std::unique_lock lock(rt->guard);
        auto &surface=rt->surfaces[*out];
        surface.format=ci->imageFormat;
        surface.colorSpace=ci->imageColorSpace;
        surface.extent=ci->imageExtent;
        rt->windowW=ci->imageExtent.width;rt->windowH=ci->imageExtent.height;
        rt->log<<"Vulkan target "<<rt->windowW<<"x"<<rt->windowH<<" format="<<ci->imageFormat<<std::endl;
    }
    return result;
}
void close_surface(Surface &sc) {
    std::lock_guard flight(*sc.menuFlight);
    auto d=rt->device;
    sc.registered.clear();
    sc.firstSerial=0;
    sc.trace={};
    for (auto &image:sc.slots) {
        for (auto &slot:image.recordings) {
            if (slot.submitted) api.WaitForFences(d,1,&slot.complete,VK_TRUE,UINT64_MAX);
            if (slot.pool) api.DestroyCommandPool(d,slot.pool,nullptr);
            if (slot.descriptorPool) api.DestroyDescriptorPool(d,slot.descriptorPool,nullptr);
            if (slot.command) reset_recording(slot.command,true);
            slot.targets.reset();
            if (slot.complete) api.DestroyFence(d,slot.complete,nullptr);
        }
        if (image.ready) api.DestroySemaphore(d,image.ready,nullptr);
        if (image.framebuffer) api.DestroyFramebuffer(d,image.framebuffer,nullptr);
        if (image.view) api.DestroyImageView(d,image.view,nullptr);
    }
    for (auto &[_,p]:sc.pipelines) if (p.handle) api.DestroyPipeline(d,p.handle,nullptr);
    if (sc.layout) api.DestroyPipelineLayout(d,sc.layout,nullptr);
    if (sc.descriptors) api.DestroyDescriptorSetLayout(d,sc.descriptors,nullptr);
    if (sc.sampler) api.DestroySampler(d,sc.sampler,nullptr);
    if (sc.pass) api.DestroyRenderPass(d,sc.pass,nullptr);
}
void VKAPI_CALL onDestroySwapchainKHR(VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks *a) {
    if (hdr_engaged() && active.load()==d && hdr_device_destroy(d,chain,a)) return;
    if (active.load()==d) {
        std::unique_lock lock(rt->guard);
        auto it=rt->surfaces.find(chain);
        if (it!=rt->surfaces.end()) {
            close_surface(it->second);
            rt->surfaces.erase(it);
        }
    }
    api.DestroySwapchainKHR(d,chain,a);
}

bool make_overlay_layout(Surface &sc) {
    auto d=rt->device;
    constexpr auto stages=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding bindings[2+OverlayPipeline::capacity]{};
    bindings[0]={15,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,stages};
    bindings[1]={224,VK_DESCRIPTOR_TYPE_SAMPLER,1,stages};
    for (u32 i=0;i<OverlayPipeline::capacity;++i)
        bindings[2+i]={OverlayPipeline::firstImage+i,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,stages};
    VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    di.bindingCount=std::size(bindings);di.pBindings=bindings;
    if (api.CreateDescriptorSetLayout(d,&di,nullptr,&sc.descriptors)!=VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount=1;pi.pSetLayouts=&sc.descriptors;
    if (api.CreatePipelineLayout(d,&pi,nullptr,&sc.layout)!=VK_SUCCESS) return false;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter=sampler.minFilter=VK_FILTER_LINEAR;
    sampler.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;sampler.maxLod=VK_LOD_CLAMP_NONE;
    sampler.addressModeU=sampler.addressModeV=sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (api.CreateSampler(d,&sampler,nullptr,&sc.sampler)!=VK_SUCCESS) return false;
    return true;
}

bool make_overlay_slot(SurfaceSlot &slot,u32 family) {
    auto d=rt->device;
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex=family;
    VkCommandPool commands{};
    if (api.CreateCommandPool(d,&pool,nullptr,&commands)!=VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=commands;ai.commandBufferCount=1;
    VkCommandBuffer cmd{};
    VkFence done{};
    VkFenceCreateInfo ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (api.AllocateCommandBuffers(d,&ai,&cmd)!=VK_SUCCESS ||
        api.CreateFence(d,&ci,nullptr,&done)!=VK_SUCCESS) {
        api.DestroyCommandPool(d,commands,nullptr);
        return false;
    }
    slot.pool=commands;slot.command=cmd;slot.complete=done;
    return true;
}

bool make_surface(VkSwapchainKHR chain,Surface &sc,u32 family) {
    auto d=rt->device;
    sc.family=family;
    // HDR output paints the menu onto the stand-ins, in the game's format.
    std::vector<VkImage> images=sc.standIns?sc.registered:std::vector<VkImage>{};
    auto n=u32(images.size());
    if (!sc.standIns) {
        if (api.GetSwapchainImagesKHR(d,chain,&n,nullptr)!=VK_SUCCESS || !n) return false;
        images.resize(n);
        if (api.GetSwapchainImagesKHR(d,chain,&n,images.data())!=VK_SUCCESS) return false;
    } else if (!n) return false;
    VkAttachmentDescription color{};
    color.format=sc.format;color.samples=VK_SAMPLE_COUNT_1_BIT;
    color.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;color.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout=color.finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount=1;subpass.pColorAttachments=&ref;
    VkSubpassDependency dep{};
    dep.srcSubpass=VK_SUBPASS_EXTERNAL;dep.dstSubpass=0;
    dep.srcStageMask=dep.dstStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=1;rp.pAttachments=&color;rp.subpassCount=1;rp.pSubpasses=&subpass;rp.dependencyCount=1;rp.pDependencies=&dep;
    if (api.CreateRenderPass(d,&rp,nullptr,&sc.pass)!=VK_SUCCESS) return false;
    if (!make_overlay_layout(sc)) return false;
    sc.slots.resize(n);
    for(u32 i=0;i<n;++i) {
        auto &slot=sc.slots[i];slot.image=images[i];
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=slot.image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=sc.format;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        if(api.CreateImageView(d,&vi,nullptr,&slot.view)!=VK_SUCCESS) return false;
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.attachmentCount=1;fi.pAttachments=&slot.view;fi.renderPass=sc.pass;
        fi.width=sc.extent.width;fi.height=sc.extent.height;fi.layers=1;
        if(api.CreateFramebuffer(d,&fi,nullptr,&slot.framebuffer)!=VK_SUCCESS) return false;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (api.CreateSemaphore(d,&si,nullptr,&slot.ready)!=VK_SUCCESS ||
            !make_overlay_slot(slot.recordings.front(),family)) return false;
    }
    return true;
}
} // namespace ef::vk
