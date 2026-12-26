#include "streamline.h"
#include "vulkan/runtime_state.h"
#include "hdr_output.h"
#include <MinHook.h>
#include <windows.h>
#include <cstring>
#include <map>
#include <string_view>
#include <tuple>

namespace ef::vk {
namespace {
// Streamline 2.x x64 layouts (sl_struct.h, sl_core_types.h, sl_dlss_g.h).
// Only fields at these offsets are read, and only after the version check.
struct SlResource {      // sl::Resource, 112 bytes
    unsigned char base[32];
    char type;            // 0 = Tex2d, 6 = Swapchain
    unsigned char pad[7];
    void *native;         // VkImage
    void *memory;
    void *view;
    uint32_t state;       // VkImageLayout
    uint32_t width,height,nativeFormat;
};
struct SlExtent {uint32_t top,left,width,height;};
struct SlTag {           // sl::ResourceTag, 64 bytes
    unsigned char base[32];
    SlResource *resource;
    uint32_t type,lifecycle;
    SlExtent extent;
};
struct SlDlssgOptions {  // sl::DLSSGOptions, fields up to the UI format
    unsigned char base[32];
    uint32_t mode,frames,flags,dynamicWidth,dynamicHeight,backBuffers;
    uint32_t mvecWidth,mvecHeight,colorWidth,colorHeight;
    uint32_t colorFormat,mvecFormat,depthFormat,hudLessFormat,uiFormat;
};

using SetTag=int(*)(const void *frame,const void *viewport,const SlTag *tags,uint32_t count,void *cmd);
using GetFunction=int(*)(uint32_t feature,const char *name,void *&function);
using DlssgOptions=int(*)(const void *viewport,const SlDlssgOptions &options);
// Each original is stored before its hook is enabled.
SetTag setTag{};
GetFunction getFunction{};
std::atomic<DlssgOptions> dlssgOptions{};
PFN_vkCreateSwapchainKHR createSwapchain{};
PFN_vkGetSwapchainImagesKHR getImages{};
PFN_vkQueuePresentKHR presentQueue{};
PFN_vkDestroySwapchainKHR destroySwapchain{};
unsigned lines{};

std::string image_name(uint64_t handle) {
    const auto found=rt->desc.images.find(reinterpret_cast<VkImage>(handle));
    if (found==rt->desc.images.end()) return "-";
    const auto &im=found->second;
    return "i"+std::to_string(im.serial)+'/'+std::to_string(im.width)+'x'+std::to_string(im.height)+'/'+
           std::to_string(im.format);
}

int VKAPI_CALL tag_frame(const void *frame,const void *viewport,const SlTag *tags,uint32_t count,void *cmd) {
    static std::map<uint32_t,std::tuple<uint64_t,uint32_t,uint32_t,uint32_t>> last;
    try {
        std::unique_lock lock(rt->guard);
        for (uint32_t i=0;i<count && tags && lines<256 && rt->hunting.watches_streamline();++i) {
            const auto &t=tags[i];
            const auto *r=t.resource;
            const auto key=std::tuple{r?reinterpret_cast<uint64_t>(r->native):0,r?r->nativeFormat:0u,
                                      t.extent.width,t.lifecycle};
            auto [it,added]=last.try_emplace(t.type,key);
            if (!added && it->second==key) continue;
            it->second=key;
            ++lines;
            rt->log<<"Streamline tag type="<<t.type<<" lifecycle="<<t.lifecycle;
            if (r) rt->log<<" image="<<image_name(reinterpret_cast<uint64_t>(r->native))<<" resource="<<int(r->type)
                          <<" vkFormat="<<r->nativeFormat<<" size="<<r->width<<'x'<<r->height<<" layout="<<r->state;
            else rt->log<<" image=null";
            rt->log<<" extent="<<t.extent.left<<','<<t.extent.top<<','<<t.extent.width<<'x'<<t.extent.height<<std::endl;
        }
    } catch (...) {}
    return setTag(frame,viewport,tags,count,cmd);
}

int dlssg_options(const void *viewport,const SlDlssgOptions &o) {
    try {
        std::unique_lock lock(rt->guard);
        static std::tuple<uint32_t,uint32_t,uint32_t,uint32_t> previous{~0u,~0u,~0u,~0u};
        const std::tuple current{o.mode,o.frames,o.flags,o.colorFormat};
        if (current!=previous && lines<256 && rt->hunting.watches_streamline()) {
            previous=current;
            ++lines;
            rt->log<<"Streamline DLSS-G mode="<<o.mode<<" generated="<<o.frames<<" flags=0x"<<std::hex<<o.flags<<std::dec
                   <<" backBuffers="<<o.backBuffers<<" color="<<o.colorFormat<<'/'<<o.colorWidth<<'x'<<o.colorHeight
                   <<" hudLess="<<o.hudLessFormat<<" ui="<<o.uiFormat<<" depth="<<o.depthFormat<<" mvec="<<o.mvecFormat
                   <<std::endl;
        }
    } catch (...) {}
    return dlssgOptions.load()(viewport,o);
}

int feature_function(uint32_t feature,const char *name,void *&function) {
    const auto result=getFunction(feature,name,function);
    if (!result && function && name && std::string_view(name)=="slDLSSGSetOptions") {
        dlssgOptions.store(reinterpret_cast<DlssgOptions>(function));
        function=reinterpret_cast<void *>(&dlssg_options);
    }
    return result;
}

HdrNext below() {return {createSwapchain,getImages,presentQueue,destroySwapchain};}

VkResult VKAPI_CALL app_create(VkDevice d,const VkSwapchainCreateInfoKHR *ci,const VkAllocationCallbacks *a,VkSwapchainKHR *out) {
    const auto result=hdr_engaged()?hdr_interposer_create(below(),d,ci,a,out):createSwapchain(d,ci,a,out);
    try {
        std::unique_lock lock(rt->guard);
        if (rt->hunting.watches_streamline() && lines++<256)
            rt->log<<"Streamline app swapchain format="<<ci->imageFormat<<" colorSpace="<<ci->imageColorSpace
                   <<" images="<<ci->minImageCount<<" usage=0x"<<std::hex<<ci->imageUsage<<" flags=0x"<<ci->flags<<std::dec
                   <<" extent="<<ci->imageExtent.width<<'x'<<ci->imageExtent.height<<" result="<<result<<std::endl;
    } catch (...) {}
    return result;
}

VkResult VKAPI_CALL app_images(VkDevice d,VkSwapchainKHR chain,uint32_t *count,VkImage *images) {
    const auto result=hdr_engaged()?hdr_interposer_images(below(),d,chain,count,images):getImages(d,chain,count,images);
    if (images && count && result==VK_SUCCESS) try {
        std::unique_lock lock(rt->guard);
        if (rt->hunting.watches_streamline() && lines++<256) {
            rt->log<<"Streamline app images count="<<*count<<" images=";
            for (uint32_t i=0;i<*count;++i) rt->log<<(i?",":"")<<image_name(reinterpret_cast<uint64_t>(images[i]));
            rt->log<<std::endl;
        }
    } catch (...) {}
    return result;
}

// Installed only for HDR output; the game's own present and destruction.
VkResult VKAPI_CALL app_present(VkQueue queue,const VkPresentInfoKHR *info) {
    return hdr_engaged()?hdr_interposer_present(below(),queue,info):presentQueue(queue,info);
}
void VKAPI_CALL app_destroy(VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks *a) {
    if (hdr_engaged()) hdr_interposer_destroy(below(),d,chain,a);
    else destroySwapchain(d,chain,a);
}

template<class Fn,class Detour>
bool hook(HMODULE module,const char *name,Detour detour,Fn &original) {
    auto target=reinterpret_cast<void *>(GetProcAddress(module,name));
    void *next{};
    if (!target || MH_CreateHook(target,reinterpret_cast<void *>(detour),&next)!=MH_OK) return false;
    original=reinterpret_cast<Fn>(next);
    return MH_EnableHook(target)==MH_OK;
}
// Each export is hooked at most once; observation and HDR output share them.
enum class Hook {Untried,Live,Failed};
template<class Fn,class Detour>
bool ensure(Hook &state,HMODULE module,const char *name,Detour detour,Fn &original) {
    if (state==Hook::Untried) state=hook(module,name,detour,original)?Hook::Live:Hook::Failed;
    return state==Hook::Live;
}
Hook createHook{},imagesHook{},presentHook{},destroyHook{},tagHook{},featureHook{};
}

bool watch_streamline() noexcept {
    static bool installed=false;
    if (installed) return tagHook==Hook::Live && featureHook==Hook::Live;
    const auto module=GetModuleHandleW(L"sl.interposer.dll");
    if (!module) return false;
    const bool ok=ensure(createHook,module,"vkCreateSwapchainKHR",&app_create,createSwapchain) &&
        ensure(imagesHook,module,"vkGetSwapchainImagesKHR",&app_images,getImages) &&
        ensure(tagHook,module,"slSetTagForFrame",&tag_frame,setTag) &&
        ensure(featureHook,module,"slGetFeatureFunction",&feature_function,getFunction);
    installed=true; // Hooks that were enabled stay valid; never install twice.
    rt->log<<"Streamline observation "<<(ok?"installed":"unavailable")<<std::endl;
    return ok;
}

bool hook_streamline_swapchain() noexcept {
    static bool installed=false;
    if (installed) return createHook==Hook::Live && imagesHook==Hook::Live && presentHook==Hook::Live &&
                          destroyHook==Hook::Live;
    const auto module=GetModuleHandleW(L"sl.interposer.dll");
    if (!module) return false;
    // Without the present and destroy hooks the game would show unencoded stand-ins.
    bool ok=ensure(presentHook,module,"vkQueuePresentKHR",&app_present,presentQueue);
    ok=ensure(destroyHook,module,"vkDestroySwapchainKHR",&app_destroy,destroySwapchain) && ok;
    ok=ok && ensure(createHook,module,"vkCreateSwapchainKHR",&app_create,createSwapchain) &&
        ensure(imagesHook,module,"vkGetSwapchainImagesKHR",&app_images,getImages);
    installed=true;
    rt->log<<"Streamline swapchain hooks "<<(ok?"installed":"unavailable")<<std::endl;
    return ok;
}
}
