#include "vulkan/runtime_state.h"
#include "hdr_output.h"
#include "hdr_scene.h"
#include "hdr_settings.h"
#include "hdr_shader.h"
#include "shader/shader.h"
#include <dxgi1_6.h>
#include <algorithm>
#include <string>
#include <unordered_set>

namespace ef::vk {
namespace {
constexpr VkFormat hdrFormat=VK_FORMAT_A2B10G10R10_UNORM_PACK32;
constexpr VkColorSpaceKHR hdrSpace=VK_COLOR_SPACE_HDR10_ST2084_EXT;
enum class Layer {Device,Interposer};
const char *name(Layer l) {return l==Layer::Device?"device":"interposer";}

struct Slot {
    VkImage standIn{};
    VkDeviceMemory memory{};
    VkImageView sampled{};
    VkImageView target{};      // the image below, as a colour attachment
    VkFramebuffer framebuffer{};
    VkDescriptorSet set{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkSemaphore ready{};
    VkFence complete{};
    bool submitted{};
};
struct Chain {
    Layer layer{};
    VkExtent2D extent{};
    float displayPeak=1000;
    float displayWhite=203;
    uint32_t family=UINT32_MAX;
    VkRenderPass pass{};
    VkPipeline pipeline{};
    VkDescriptorPool descriptors{};
    std::vector<Slot> slots;
};
struct Push {
    float scaleBias[4];
    float extent[2],lutSize[2];
    float paperWhite,peak,highlights;
    uint32_t flags;
    float uiWhite;
};
static_assert(sizeof(Push)==52);

// Guarded by rt->guard.
struct State {
    hdr::Settings settings;
    bool interposerHooks{},failed{},testDisplay{};
    VkSampler sampler{};
    VkDescriptorSetLayout setLayout{};
    VkPipelineLayout layout{};
    std::vector<uint32_t> vs,ps;
    PFN_vkCmdPushConstants push{};
    std::unordered_map<VkSwapchainKHR,Chain> chains;
    // Swapchains Streamline created for an HDR request from the game.
    std::unordered_set<VkSwapchainKHR> lower;
    std::unordered_set<VkImage> standIns;
    struct {uint64_t encoded,scene,sdrOnly,failed;} counts{};
} state;
// Lock-free mirrors of the state above, for the hooks' SDR fast path.
std::atomic_bool wanted{},engaged{};
// Caller holds rt->guard, after any change to settings, failure, chains or lower.
void refresh() {
    wanted.store(state.settings.enabled && !state.failed);
    engaged.store(wanted.load() || !state.chains.empty() || !state.lower.empty());
}

// An interposer call in progress on this thread. Streamline creates its own
// swapchain inside it; the device level must neither redo nor register it.
enum class Nest {None,Sdr,Hdr};
thread_local Nest nested=Nest::None;
struct Nesting {
    Nest previous;
    explicit Nesting(Nest n):previous(nested) {nested=n;}
    ~Nesting() {nested=previous;}
};

HdrNext device_next() {
    return {api.CreateSwapchainKHR,api.GetSwapchainImagesKHR,api.QueuePresentKHR,api.DestroySwapchainKHR};
}

// Largest visible top-level window of this process, else the primary display.
HMONITOR game_monitor() {
    struct Best {HWND window{};LONG area{};} best;
    EnumWindows([](HWND w,LPARAM p)->BOOL {
        DWORD pid{};
        GetWindowThreadProcessId(w,&pid);
        RECT r{};
        if (pid!=GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w,GW_OWNER) || !GetWindowRect(w,&r)) return TRUE;
        auto &b=*reinterpret_cast<Best *>(p);
        const LONG area=(r.right-r.left)*(r.bottom-r.top);
        if (area>b.area) b={w,area};
        return TRUE;
    },reinterpret_cast<LPARAM>(&best));
    return best.window?MonitorFromWindow(best.window,MONITOR_DEFAULTTOPRIMARY):MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);
}

// Use the same active display as DXGI, including when HDR profiles differ
// across outputs. Query on swapchain creation, never from a per-frame path.
float desktop_white(const wchar_t *name) {
    UINT32 paths{},modes{};
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&paths,&modes)!=ERROR_SUCCESS) return 203;
    std::vector<DISPLAYCONFIG_PATH_INFO> entries(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> data(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&paths,entries.data(),&modes,data.data(),nullptr)!=ERROR_SUCCESS) return 203;
    for (UINT32 i=0;i<paths;++i) {
        const auto &path=entries[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS || _wcsicmp(name,source.viewGdiDeviceName)) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL value{};
        value.header={DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,sizeof(value),path.targetInfo.adapterId,path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&value.header)==ERROR_SUCCESS && value.SDRWhiteLevel>=1000)
            return std::min(500.f,80.f*value.SDRWhiteLevel/1000.f);
    }
    return 203;
}
struct Display {float peak{};bool windowsHdr{};float white=203;};
// IDXGIOutput6::GetDesc1 of the display showing the game. Zero peak if unknown.
Display query_display() {
    Display result;
    const auto module=LoadLibraryExW(L"dxgi.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return result;
    using Create=HRESULT(WINAPI *)(REFIID,void **);
    const auto create=reinterpret_cast<Create>(GetProcAddress(module,"CreateDXGIFactory1"));
    IDXGIFactory1 *factory{};
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1),reinterpret_cast<void **>(&factory)))) {
        const auto monitor=game_monitor();
        IDXGIAdapter1 *adapter{};
        for (UINT a=0;!result.peak && factory->EnumAdapters1(a,&adapter)==S_OK;++a) {
            IDXGIOutput *output{};
            for (UINT o=0;!result.peak && adapter->EnumOutputs(o,&output)==S_OK;++o) {
                IDXGIOutput6 *output6{};
                DXGI_OUTPUT_DESC1 desc{};
                if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6),reinterpret_cast<void **>(&output6))) &&
                    SUCCEEDED(output6->GetDesc1(&desc)) && desc.Monitor==monitor) {
                    result.peak=desc.MaxLuminance;
                    result.windowsHdr=desc.ColorSpace==DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    if (result.windowsHdr) result.white=desktop_white(desc.DeviceName);
                }
                if (output6) output6->Release();
                output->Release();
            }
            adapter->Release();
        }
        factory->Release();
    }
    FreeLibrary(module);
    return result;
}

bool offers_hdr10(VkPhysicalDevice physical,VkSurfaceKHR surface) {
    uint32_t count=0;
    if (!physical || !api.GetPhysicalDeviceSurfaceFormatsKHR ||
        api.GetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,nullptr)!=VK_SUCCESS || !count) return false;
    std::vector<VkSurfaceFormatKHR> formats(count);
    if (api.GetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,formats.data())<0) return false;
    return std::any_of(formats.begin(),formats.begin()+count,[](const auto &f){
        return f.format==hdrFormat && f.colorSpace==hdrSpace;
    });
}

struct Request {
    bool hdr{};
    VkSwapchainCreateInfoKHR info{};
    float displayPeak=1000;
    float displayWhite=203;
};
// Every reason to stay SDR keeps the game's request unchanged for this swapchain.
Request decide(Layer layer,const VkSwapchainCreateInfoKHR &ci,const char *caller) {
    Request r;
    const char *reason{};
    VkPhysicalDevice physical{};
    bool assumed{};
    {
        std::unique_lock lock(rt->guard);
        if (!active.load() || !state.settings.present) return r;
        physical=rt->physical;
        assumed=state.testDisplay;
        if (!state.settings.enabled) reason="disabled in efmr-hdr.ini";
        else if (state.failed) reason="an earlier HDR swapchain failed in this session";
        else if (layer==Layer::Interposer && !state.interposerHooks) reason="Streamline swapchain hooks incomplete";
        else if (layer==Layer::Device && GetModuleHandleW(L"sl.interposer.dll")) {
            if (!state.interposerHooks) state.interposerHooks=hook_streamline_swapchain();
            if (!state.interposerHooks) reason="Streamline swapchain hooks unavailable";
            else if (caller && std::string_view(caller).starts_with("sl.")) reason="Streamline swapchain outside its hooks";
        }
    }
    Display display;
    if (!reason) {
        if (!(ci.imageUsage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || ci.imageArrayLayers!=1) reason="swapchain is not a single-layer colour target";
        else if (!assumed && !offers_hdr10(physical,ci.surface)) reason="display offers no A2B10G10R10/HDR10_ST2084";
        else display=query_display();
    }
    std::unique_lock lock(rt->guard);
    if (reason) {
        rt->log<<"HDR output off layer="<<name(layer)<<": "<<reason<<std::endl;
        return r;
    }
    r.hdr=true;
    r.displayPeak=display.peak>0?display.peak:1000;
    r.displayWhite=display.white;
    r.info=ci;
    r.info.imageFormat=hdrFormat;
    r.info.imageColorSpace=hdrSpace;
    rt->log<<"HDR output on layer="<<name(layer)<<" displayPeak="<<display.peak<<(display.peak>0?"":" (default 1000)")
           <<" windowsHdr="<<(display.windowsHdr?"on":"off")<<" game format="<<ci.imageFormat<<" colorSpace="<<ci.imageColorSpace
           <<" desktopWhite="<<display.white<<std::endl;
    return r;
}

uint32_t device_memory(uint32_t bits) {
    for (uint32_t i=0;i<rt->memory.memoryTypeCount;++i)
        if ((bits&1u<<i) && (rt->memory.memoryTypes[i].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return i;
    return UINT32_MAX;
}

// Device-wide objects, built at the first HDR swapchain.
bool ensure_shared() {
    auto d=rt->device;
    if (!state.push) state.push=reinterpret_cast<PFN_vkCmdPushConstants>(api.device(d,"vkCmdPushConstants"));
    if (!state.push) return false;
    if (state.vs.empty() || state.ps.empty()) {
        std::string error;
        state.vs=ef::compile_hlsl(ef::hdrShader,VK_SHADER_STAGE_VERTEX_BIT,error);
        if (!state.vs.empty()) state.ps=ef::compile_hlsl(ef::hdrShader,VK_SHADER_STAGE_FRAGMENT_BIT,error);
        if (state.ps.empty()) {
            rt->log<<"HDR shader: "<<error.substr(0,240)<<std::endl;
            return false;
        }
    }
    if (!state.sampler) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter=si.minFilter=VK_FILTER_LINEAR;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (api.CreateSampler(d,&si,nullptr,&state.sampler)!=VK_SUCCESS) return false;
    }
    if (!state.setLayout) {
        // compile_hlsl shifts t0..t2 to 32..34 and s0 to 224.
        const VkDescriptorSetLayoutBinding bindings[]={
            {32,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
            {33,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
            {34,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
            {224,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,&state.sampler}
        };
        VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        di.bindingCount=uint32_t(std::size(bindings));di.pBindings=bindings;
        if (api.CreateDescriptorSetLayout(d,&di,nullptr,&state.setLayout)!=VK_SUCCESS) return false;
    }
    if (!state.layout) {
        const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(Push)};
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount=1;pi.pSetLayouts=&state.setLayout;
        pi.pushConstantRangeCount=1;pi.pPushConstantRanges=&range;
        if (api.CreatePipelineLayout(d,&pi,nullptr,&state.layout)!=VK_SUCCESS) return false;
    }
    return true;
}

bool make_pipeline(Chain &c) {
    auto d=rt->device;
    VkAttachmentDescription colour{};
    colour.format=hdrFormat;colour.samples=VK_SAMPLE_COUNT_1_BIT;
    colour.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;colour.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    colour.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;colour.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colour.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;colour.finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount=1;subpass.pColorAttachments=&ref;
    // The layout transition follows the semaphore wait at this stage.
    VkSubpassDependency dep{};
    dep.srcSubpass=VK_SUBPASS_EXTERNAL;dep.dstSubpass=0;
    dep.srcStageMask=dep.dstStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount=1;rp.pAttachments=&colour;rp.subpassCount=1;rp.pSubpasses=&subpass;
    rp.dependencyCount=1;rp.pDependencies=&dep;
    if (api.CreateRenderPass(d,&rp,nullptr,&c.pass)!=VK_SUCCESS) return false;
    VkShaderModule modules[2]{};
    const std::vector<uint32_t> *words[]={&state.vs,&state.ps};
    for (int i=0;i<2;++i) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize=words[i]->size()*4;mi.pCode=words[i]->data();
        if (api.CreateShaderModule(d,&mi,nullptr,&modules[i])!=VK_SUCCESS) modules[i]=nullptr;
    }
    VkResult result=VK_ERROR_INITIALIZATION_FAILED;
    if (modules[0] && modules[1]) {
        VkPipelineShaderStageCreateInfo stages[]={
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,modules[0],"main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,modules[1],"main"}
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0,0,float(c.extent.width),float(c.extent.height),0,1};
        VkRect2D scissor{{0,0},c.extent};
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vs.viewportCount=1;vs.pViewports=&viewport;vs.scissorCount=1;vs.pScissors=&scissor;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount=1;cb.pAttachments=&blend;
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pi.stageCount=2;pi.pStages=stages;pi.pVertexInputState=&vi;pi.pInputAssemblyState=&ia;pi.pViewportState=&vs;
        pi.pRasterizationState=&rs;pi.pMultisampleState=&ms;pi.pColorBlendState=&cb;
        pi.layout=state.layout;pi.renderPass=c.pass;
        const auto cache=rt->graphicsCache.handle;
        result=api.CreateGraphicsPipelines(d,cache,1,&pi,nullptr,&c.pipeline);
        if (result==VK_SUCCESS) rt->graphicsCache.recorded(cache);
        else c.pipeline=nullptr;
    }
    for (auto m:modules) if (m) api.DestroyShaderModule(d,m,nullptr);
    return result==VK_SUCCESS;
}

// Stand-ins mirror the game's request; the image below keeps the HDR format.
bool build(Chain &c,const VkSwapchainCreateInfoKHR &ci,const std::vector<VkImage> &lower) {
    auto d=rt->device;
    if (!ensure_shared() || !make_pipeline(c)) return false;
    const auto n=uint32_t(lower.size());
    const VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,3*n},{VK_DESCRIPTOR_TYPE_SAMPLER,n}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=n;dp.poolSizeCount=2;dp.pPoolSizes=sizes;
    if (api.CreateDescriptorPool(d,&dp,nullptr,&c.descriptors)!=VK_SUCCESS) return false;
    c.slots.resize(n);
    for (uint32_t i=0;i<n;++i) {
        auto &s=c.slots[i];
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType=VK_IMAGE_TYPE_2D;ii.format=ci.imageFormat;ii.extent={c.extent.width,c.extent.height,1};
        ii.mipLevels=ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.tiling=VK_IMAGE_TILING_OPTIMAL;
        ii.usage=ci.imageUsage|VK_IMAGE_USAGE_SAMPLED_BIT;
        ii.sharingMode=ci.imageSharingMode;
        ii.queueFamilyIndexCount=ci.queueFamilyIndexCount;ii.pQueueFamilyIndices=ci.pQueueFamilyIndices;
        if (api.CreateImage(d,&ii,nullptr,&s.standIn)!=VK_SUCCESS) return false;
        state.standIns.insert(s.standIn);
        VkMemoryRequirements req;
        api.GetImageMemoryRequirements(d,s.standIn,&req);
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ma.allocationSize=req.size;ma.memoryTypeIndex=device_memory(req.memoryTypeBits);
        if (ma.memoryTypeIndex==UINT32_MAX || api.AllocateMemory(d,&ma,nullptr,&s.memory)!=VK_SUCCESS ||
            api.BindImageMemory(d,s.standIn,s.memory,0)!=VK_SUCCESS) return false;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=s.standIn;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ci.imageFormat;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        if (api.CreateImageView(d,&vi,nullptr,&s.sampled)!=VK_SUCCESS) return false;
        vi.image=lower[i];vi.format=hdrFormat;
        if (api.CreateImageView(d,&vi,nullptr,&s.target)!=VK_SUCCESS) return false;
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass=c.pass;fi.attachmentCount=1;fi.pAttachments=&s.target;
        fi.width=c.extent.width;fi.height=c.extent.height;fi.layers=1;
        if (api.CreateFramebuffer(d,&fi,nullptr,&s.framebuffer)!=VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=c.descriptors;ai.descriptorSetCount=1;ai.pSetLayouts=&state.setLayout;
        if (api.AllocateDescriptorSets(d,&ai,&s.set)!=VK_SUCCESS) return false;
    }
    return true;
}

// Command objects need the presenting queue's family, known at the first present.
bool make_commands(Slot &s,uint32_t family) {
    auto d=rt->device;
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex=family;
    if (api.CreateCommandPool(d,&pool,nullptr,&s.pool)!=VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=s.pool;ai.commandBufferCount=1;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return api.AllocateCommandBuffers(d,&ai,&s.command)==VK_SUCCESS &&
           api.CreateSemaphore(d,&si,nullptr,&s.ready)==VK_SUCCESS &&
           api.CreateFence(d,&fi,nullptr,&s.complete)==VK_SUCCESS;
}

void release(Chain &c) {
    auto d=rt->device;
    for (auto &s:c.slots) {
        if (s.submitted) api.WaitForFences(d,1,&s.complete,VK_TRUE,UINT64_MAX);
        if (s.pool) api.DestroyCommandPool(d,s.pool,nullptr);
        if (s.ready) api.DestroySemaphore(d,s.ready,nullptr);
        if (s.complete) api.DestroyFence(d,s.complete,nullptr);
        if (s.framebuffer) api.DestroyFramebuffer(d,s.framebuffer,nullptr);
        if (s.target) api.DestroyImageView(d,s.target,nullptr);
        if (s.sampled) api.DestroyImageView(d,s.sampled,nullptr);
        if (s.standIn) {
            state.standIns.erase(s.standIn);
            api.DestroyImage(d,s.standIn,nullptr);
        }
        if (s.memory) api.FreeMemory(d,s.memory,nullptr);
    }
    if (c.descriptors) api.DestroyDescriptorPool(d,c.descriptors,nullptr);
    if (c.pipeline) api.DestroyPipeline(d,c.pipeline,nullptr);
    if (c.pass) api.DestroyRenderPass(d,c.pass,nullptr);
    c={};
}

// The menu surface holds framebuffers on the stand-ins; close it first.
void drop(VkSwapchainKHR chain) {
    auto it=state.chains.find(chain);
    if (it==state.chains.end()) return;
    if (auto surface=rt->surfaces.find(chain);surface!=rt->surfaces.end()) {
        close_surface(surface->second);
        rt->surfaces.erase(surface);
    }
    release(it->second);
    state.chains.erase(it);
    refresh();
}

// The game's view: its own format and the stand-ins, so tracking and capture
// name them as swapchain images.
void register_surface(VkSwapchainKHR chain,const VkSwapchainCreateInfoKHR &ci,const Chain *c) {
    auto &surface=rt->surfaces[chain];
    surface.format=ci.imageFormat;
    surface.colorSpace=ci.imageColorSpace;
    surface.extent=ci.imageExtent;
    if (c) {
        surface.standIns=true;
        for (const auto &s:c->slots) surface.registered.push_back(s.standIn);
        surface.firstSerial=rt->nextResource+1;
        rt->nextResource+=c->slots.size();
    }
    rt->windowW=ci.imageExtent.width;rt->windowH=ci.imageExtent.height;
    rt->log<<"Vulkan target "<<rt->windowW<<"x"<<rt->windowH<<" format="<<ci.imageFormat<<" hdr="<<(c?1:0)<<std::endl;
}

std::vector<VkImage> query_images(PFN_vkGetSwapchainImagesKHR get,VkDevice d,VkSwapchainKHR chain) {
    uint32_t n=0;
    if (get(d,chain,&n,nullptr)!=VK_SUCCESS || !n) return {};
    std::vector<VkImage> images(n);
    if (get(d,chain,&n,images.data())!=VK_SUCCESS || n!=images.size() ||
        std::any_of(images.begin(),images.end(),[](VkImage i){return !i;})) return {};
    return images;
}

VkResult create(Layer layer,const HdrNext &next,VkDevice d,const VkSwapchainCreateInfoKHR &ci,
                const VkAllocationCallbacks *a,VkSwapchainKHR *out,const Request &request) {
    const Nest nest=layer==Layer::Interposer?Nest::Hdr:Nest::None;
    VkSwapchainKHR chain{};
    VkResult result;
    std::vector<VkImage> lower;
    {
        Nesting scope(nest);
        result=next.create(d,&request.info,a,&chain);
        if (result==VK_SUCCESS) lower=query_images(next.images,d,chain);
    }
    std::string failure;
    if (result!=VK_SUCCESS) failure="create result="+std::to_string(result);
    else if (lower.empty()) failure="no images below";
    else {
        std::unique_lock lock(rt->guard);
        Chain c;
        c.layer=layer;
        c.extent=ci.imageExtent;
        c.displayPeak=request.displayPeak;
        c.displayWhite=request.displayWhite;
        if (build(c,ci,lower)) {
            rt->log<<"HDR swapchain layer="<<name(layer)<<" images="<<lower.size()<<" extent="<<c.extent.width<<'x'
                   <<c.extent.height<<" stand-in format="<<ci.imageFormat<<std::endl;
            auto &kept=state.chains[chain]=std::move(c);
            register_surface(chain,ci,&kept);
            refresh();
            *out=chain;
            return VK_SUCCESS;
        }
        release(c);
        failure="stand-in resources";
    }
    if (chain) {
        Nesting scope(nest);
        next.destroy(d,chain,a);
    }
    {
        std::unique_lock lock(rt->guard);
        state.failed=true;
        refresh();
        rt->log<<"HDR output failed layer="<<name(layer)<<" ("<<failure<<"). SDR for the rest of this session; "
                 "restart the game or set enabled=off"<<std::endl;
    }
    // The first attempt retired the game's old swapchain, even on failure.
    auto retry=ci;
    retry.oldSwapchain=VK_NULL_HANDLE;
    Nesting scope(layer==Layer::Interposer?Nest::Sdr:Nest::None);
    result=next.create(d,&retry,a,out);
    if (result==VK_SUCCESS && layer==Layer::Device) {
        std::unique_lock lock(rt->guard);
        register_surface(*out,ci,nullptr);
    }
    return result;
}

VkResult copy_out(const Chain &c,uint32_t *count,VkImage *images) {
    const auto n=uint32_t(c.slots.size());
    if (!images) {*count=n;return VK_SUCCESS;}
    const auto written=std::min(*count,n);
    for (uint32_t i=0;i<written;++i) images[i]=c.slots[i].standIn;
    *count=written;
    return written<n?VK_INCOMPLETE:VK_SUCCESS;
}
}

void hdr_configure() {
    auto read=hdr::read_settings(rt->base,state.settings);
    if (!read.valid) {
        rt->log<<"HDR settings invalid; keeping the previous selection"<<std::endl;
        return;
    }
    state.settings=read;
    refresh();
    if (!read.present) return;
    rt->log<<"HDR settings enabled="<<(read.enabled?"on":"off")<<" paper_white=";
    if (read.paperWhite>0) rt->log<<read.paperWhite; else rt->log<<"auto";
    rt->log<<" ui_white=";
    if (read.uiWhite>0) rt->log<<read.uiWhite; else rt->log<<"auto";
    rt->log<<" peak=";
    if (read.peak>0) rt->log<<read.peak; else rt->log<<"auto";
    rt->log<<" highlights="<<read.highlights<<" curve="<<(read.curve==hdr::Curve::Srgb?"srgb":"gamma22")<<std::endl;
    if (read.enabled && !state.interposerHooks) state.interposerHooks=hook_streamline_swapchain();
}

void hdr_report(std::ostream &log) {
    auto &c=state.counts;
    if (state.chains.empty() && !c.encoded && !c.failed) return;
    log<<"HDR encoded="<<c.encoded<<" scene="<<c.scene<<" sdrOnly="<<c.sdrOnly<<" failed="<<c.failed;
    hdr_scene_report(log);
    log<<'\n';
    c={};
}

bool hdr_active() {return !state.chains.empty();}
bool hdr_wanted() noexcept {return wanted.load();}
void hdr_assume_layer_for_tests() {state.interposerHooks=state.testDisplay=true;}
bool hdr_engaged() noexcept {return engaged.load();}
bool hdr_stand_in(VkImage image) {return state.standIns.contains(image);}

void hdr_close() {
    for (auto &[_,c]:state.chains) release(c);
    state.chains.clear();
    state.lower.clear();
    state.standIns.clear();
    auto d=rt->device;
    if (state.layout) api.DestroyPipelineLayout(d,state.layout,nullptr);
    if (state.setLayout) api.DestroyDescriptorSetLayout(d,state.setLayout,nullptr);
    if (state.sampler) api.DestroySampler(d,state.sampler,nullptr);
    state.layout={};state.setLayout={};state.sampler={};state.push={};
    state.failed=false;
    state.counts={};
    refresh();
}

VkResult hdr_interposer_create(const HdrNext &next,VkDevice d,const VkSwapchainCreateInfoKHR *ci,
                               const VkAllocationCallbacks *a,VkSwapchainKHR *out) {
    const auto request=decide(Layer::Interposer,*ci,nullptr);
    if (request.hdr) return create(Layer::Interposer,next,d,*ci,a,out,request);
    Nesting scope(Nest::Sdr);
    return next.create(d,ci,a,out);
}

VkResult hdr_interposer_images(const HdrNext &next,VkDevice d,VkSwapchainKHR chain,uint32_t *count,VkImage *images) {
    {
        std::unique_lock lock(rt->guard);
        const auto it=state.chains.find(chain);
        if (it!=state.chains.end() && it->second.layer==Layer::Interposer) return copy_out(it->second,count,images);
    }
    return next.images(d,chain,count,images);
}

VkResult hdr_interposer_present(const HdrNext &next,VkQueue queue,const VkPresentInfoKHR *info) {
    VkPresentInfoKHR display=*info;
    VkSemaphore done{};
    std::optional<SurfacePresent> captured;
    {
        std::unique_lock lock(rt->guard);
        const auto it=info->swapchainCount?state.chains.find(info->pSwapchains[0]):state.chains.end();
        if (it==state.chains.end() || it->second.layer!=Layer::Interposer) {
            lock.unlock();
            return next.present(queue,info);
        }
        // Device-level capture rows only see Streamline's swapchain; name the game's image here.
        if (rt->hunting.active())
            if (auto surface=rt->surfaces.find(info->pSwapchains[0]);surface!=rt->surfaces.end())
                captured=surface->second.presentation(rt->frame,info->pImageIndices[0]);
        done=hdr_encode(queue,*info);
        if (done) {
            display.waitSemaphoreCount=1;
            display.pWaitSemaphores=&done;
        }
    }
    const auto result=next.present(queue,&display);
    if (captured) try {
        std::unique_lock lock(rt->guard);
        captured->write(rt->log,result,display.swapchainCount>1);
        rt->log.flush();
    } catch (...) {}
    return result;
}

void hdr_interposer_destroy(const HdrNext &next,VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks *a) {
    {
        std::unique_lock lock(rt->guard);
        const auto it=state.chains.find(chain);
        if (it!=state.chains.end() && it->second.layer==Layer::Interposer) drop(chain);
    }
    next.destroy(d,chain,a);
}

std::optional<VkResult> hdr_device_create(VkDevice d,const VkSwapchainCreateInfoKHR *ci,
                                          const VkAllocationCallbacks *a,VkSwapchainKHR *out,const char *caller) {
    if (nested==Nest::Sdr) return {};
    if (nested==Nest::Hdr) {
        // Streamline's swapchain for the game's HDR request. It already carries the HDR format.
        const auto result=api.CreateSwapchainKHR(d,ci,a,out);
        std::unique_lock lock(rt->guard);
        if (result==VK_SUCCESS) state.lower.insert(*out);
        refresh();
        rt->log<<"HDR swapchain below Streamline result="<<result<<" images="<<ci->minImageCount<<std::endl;
        return result;
    }
    const auto request=decide(Layer::Device,*ci,caller);
    if (!request.hdr) return {};
    return create(Layer::Device,device_next(),d,*ci,a,out,request);
}

std::optional<VkResult> hdr_device_images(VkDevice d,VkSwapchainKHR chain,uint32_t *count,VkImage *images) {
    {
        std::unique_lock lock(rt->guard);
        const auto it=state.chains.find(chain);
        if (it!=state.chains.end() && it->second.layer==Layer::Device) return copy_out(it->second,count,images);
        if (!state.lower.contains(chain)) return {};
    }
    // Streamline's own images stay out of the registry.
    return api.GetSwapchainImagesKHR(d,chain,count,images);
}

bool hdr_device_destroy(VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks *a) {
    {
        std::unique_lock lock(rt->guard);
        const auto it=state.chains.find(chain);
        const bool own=it!=state.chains.end() && it->second.layer==Layer::Device;
        if (own) drop(chain);
        if (!state.lower.erase(chain) && !own) return false;
        refresh();
    }
    api.DestroySwapchainKHR(d,chain,a);
    return true;
}

HdrRole hdr_role(const VkPresentInfoKHR &info) {
    if (state.chains.empty() && state.lower.empty()) return HdrRole::Sdr;
    for (uint32_t i=0;i<info.swapchainCount;++i) {
        const auto chain=info.pSwapchains[i];
        if (auto it=state.chains.find(chain);it!=state.chains.end() && it->second.layer==Layer::Device) return HdrRole::Game;
        if (state.lower.contains(chain)) return HdrRole::Lower;
    }
    return HdrRole::Sdr;
}

VkSemaphore hdr_encode(VkQueue queue,const VkPresentInfoKHR &info) {
    auto &counts=state.counts;
    const auto it=info.swapchainCount==1?state.chains.find(info.pSwapchains[0]):state.chains.end();
    const auto q=rt->queues.find(queue);
    if (it==state.chains.end() || q==rt->queues.end() || q->second>=rt->families.size() ||
        !(rt->families[q->second].queueFlags&VK_QUEUE_GRAPHICS_BIT)) {++counts.failed;return {};}
    auto &c=it->second;
    const auto index=info.pImageIndices[0];
    if (c.family==UINT32_MAX) c.family=q->second;
    if (index>=c.slots.size() || c.family!=q->second) {++counts.failed;return {};}
    auto &s=c.slots[index];
    auto d=rt->device;
    if (!s.pool && !make_commands(s,c.family)) {++counts.failed;return {};}
    if (s.submitted && api.WaitForFences(d,1,&s.complete,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) {++counts.failed;return {};}
    s.submitted=false;
    // The menu goes onto the stand-in first, so it shares the interface's paper white.
    VkSemaphore menu{};
    try {menu=paint(queue,info);} catch (...) {rt->log<<"Menu rendering failed"<<std::endl;}
    if (menu) {
        ++rt->metrics.painted;
        if (!rt->paintedOnce) {
            rt->paintedOnce=true;
            rt->log<<"Menu submitted"<<std::endl;
        }
    }
    std::optional<HdrScene> scene;
    try {scene=hdr_scene_for(s.standIn);} catch (...) {}
    const VkDescriptorImageInfo views[]={
        {nullptr,s.sampled,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {nullptr,scene?scene->colour:s.sampled,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {nullptr,scene?scene->lut:s.sampled,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
    };
    VkWriteDescriptorSet writes[3]{};
    for (uint32_t i=0;i<3;++i) {
        auto &w=writes[i];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet=s.set;w.dstBinding=32+i;w.descriptorCount=1;
        w.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;w.pImageInfo=&views[i];
    }
    api.UpdateDescriptorSets(d,3,writes,0,nullptr);
    const auto &settings=state.settings;
    const float white=settings.paperWhite>0?settings.paperWhite:c.displayWhite;
    Push push{{1,1,0,0},{float(c.extent.width),float(c.extent.height)},{1,1},white,
              settings.peak>0?settings.peak:c.displayPeak,settings.highlights,settings.curve==hdr::Curve::Gamma22?2u:0u,
              settings.uiWhite>0?settings.uiWhite:white};
    if (scene) {
        std::copy(std::begin(scene->scaleBias),std::end(scene->scaleBias),push.scaleBias);
        push.lutSize[0]=float(scene->lutWidth);push.lutSize[1]=float(scene->lutHeight);
        push.flags|=1;
    }
    auto cmd=s.command;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (api.ResetCommandPool(d,s.pool,0)!=VK_SUCCESS || api.BeginCommandBuffer(cmd,&begin)!=VK_SUCCESS) {
        ++counts.failed;
        return menu;
    }
    constexpr auto waitStages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=s.standIn;barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    // The game leaves its "swapchain image" in the present layout.
    barrier.oldLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    api.CmdPipelineBarrier(cmd,waitStages,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass=c.pass;rp.framebuffer=s.framebuffer;rp.renderArea.extent=c.extent;
    api.CmdBeginRenderPass(cmd,&rp,VK_SUBPASS_CONTENTS_INLINE);
    api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,c.pipeline);
    api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,state.layout,0,1,&s.set,0,nullptr);
    state.push(cmd,state.layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(Push),&push);
    api.CmdDraw(cmd,3,1,0,0);
    api.CmdEndRenderPass(cmd);
    // Hand the stand-in back as the game left it.
    barrier.oldLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;barrier.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask=0;barrier.dstAccessMask=0;
    api.CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                           0,0,nullptr,0,nullptr,1,&barrier);
    if (api.EndCommandBuffer(cmd)!=VK_SUCCESS || api.ResetFences(d,1,&s.complete)!=VK_SUCCESS) {
        ++counts.failed;
        return menu;
    }
    const uint32_t waitCount=menu?1:info.waitSemaphoreCount;
    const std::vector<VkPipelineStageFlags> stages(waitCount,waitStages);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount=waitCount;submit.pWaitSemaphores=menu?&menu:info.pWaitSemaphores;
    submit.pWaitDstStageMask=stages.data();
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&s.ready;
    if (api.QueueSubmit(queue,1,&submit,s.complete)!=VK_SUCCESS) {
        ++counts.failed;
        return menu;
    }
    s.submitted=true;
    ++counts.encoded;
    ++(scene?counts.scene:counts.sdrOnly);
    return s.ready;
}
}
