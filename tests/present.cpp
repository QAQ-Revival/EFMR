#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <algorithm>

#include "vulkan/runtime.h"
#include "vulkan/runtime_state.h"
#include "overlay_fixture.h"
#include "present_layers.h"
#include "present_palette.h"
namespace fs=std::filesystem;
#define CHECK(x) do{if (!(x)){std::cerr<<"Line "<<__LINE__<<": " #x "\n";return 1;}}while(0)
#define VK(x) CHECK((x)==VK_SUCCESS)
#define API(x) auto x=reinterpret_cast<PFN_vk##x>(get(device,"vk" #x)); CHECK(x)
using u32=uint32_t;
namespace {
// The fixture normally drains the queue for pixel comparisons. Defer only
// the zero-time polls to exercise an in-flight image deterministically.
PFN_vkWaitForFences waitForFences{};
VkFence waited{};
VkResult VKAPI_CALL busy(VkDevice d,u32 count,const VkFence *fences,VkBool32 all,uint64_t timeout) {
    if (!timeout) return VK_TIMEOUT;
    waited=fences[0];
    return waitForFences(d,count,fences,all,timeout);
}
}
int main(int argc,char **argv) {
    const bool native=argc==2 && std::string_view(argv[1])=="--native";
    const bool layers=argc==2 && std::string_view(argv[1])=="--layers";
    const bool passes=argc==2 && std::string_view(argv[1])=="--passes";
    const bool palette=argc==2 && std::string_view(argv[1])=="--palette";
    const bool animate=!native && !layers && !passes && !palette;
    fs::path root=native?"native-present-case":layers?"layered-present-case":passes?"passes-present-case":
        palette?"palette-present-case":"menu-case";
    fs::create_directories(root/"Mods");
    if (native) {
        std::ofstream(root/"Mods/ef-vulkan.mod")<<"version=1\nrequires=base-textures,menu,menu-visuals\nentry=menu.ini\n";
        std::ofstream(root/"Mods/menu.efvk")<<R"([NativeMenuWardrobe]
active=1
design=128,128
toggle=f7
panel=1,40,32,100,64,ResourceIcon
clip=40,32,50,64
[ResourceIcon]
filename=icon.dds
)";
    } else if (layers) overlay_fixture::write(root/"Mods");
    else if (passes) overlay_fixture::multipass(root/"Mods");
    else if (palette) overlay_fixture::palette(root/"Mods");
    else std::ofstream(root/"Mods/menu.ini")<<R"([Constants]
global $opacity=0.75
[Present]
run=CustomShaderUI
$opacity=0.5
[CustomShaderUI]
vs=ui.hlsl
ps=ui.hlsl
x87=$opacity
ps-t100=ResourceIcon
draw=4,0
[ResourceIcon]
filename=icon.dds
)";
    if (animate) std::ofstream(root/"Mods/ui.hlsl")<<R"(
Texture1D<float4> IniParams : register(t120);
struct V { float4 pos:SV_Position0; float2 uv:TEXCOORD1; };
#ifdef VERTEX_SHADER
void main(out V o,uint i:SV_VertexID) {
    o.uv=float2(i & 1, i >> 1);
    o.pos=float4(o.uv*2-1,0,1);
}
#endif
#ifdef PIXEL_SHADER
Texture2D<float4> tex : register(t100);
void main(V v,out float4 c:SV_Target0){
    uint w,h,levels;
    tex.GetDimensions(0,w,h,levels);
    c=tex.Load(int3(v.uv,levels-1))*IniParams[87].x;
}
#endif
)";
    u32 dds[37]{};
    dds[0]=0x20534444;dds[1]=124;dds[3]=dds[4]=2;dds[7]=2;dds[19]=32;dds[22]=32;dds[23]=255;
    for (int i=32;i<36;++i) dds[i]=0xff0000ff;
    // The centre pixel is on the left texel after clipping. Stretching the
    // whole image into the visible half would blend red with blue.
    if (native) dds[33]=dds[35]=0xffff0000;
    dds[36]=0xff11dd22;
    std::ofstream(root/"Mods/icon.dds",std::ios::binary).write(reinterpret_cast<char*>(dds),sizeof(dds));
    if (layers) overlay_fixture::textures(root/"Mods",dds);
    HINSTANCE appHandle=GetModuleHandleW(nullptr);
    HWND window=CreateWindowExW(0,L"STATIC",L"EF Vulkan presentation test",WS_POPUP,0,0,128,128,nullptr,nullptr,appHandle,nullptr);
    CHECK(window);
    CHECK(ef::vk::start_runtime(GetModuleHandleW(L"vulkan-1.dll"),root));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=VK_API_VERSION_1_2;
    const char *instanceExtensions[]={VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo=&app;ii.enabledExtensionCount=2;ii.ppEnabledExtensionNames=instanceExtensions;
    VkInstance instance;
    VK(vkCreateInstance(&ii,nullptr,&instance));
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance=appHandle;ci.hwnd=window;
    VkSurfaceKHR surface;
    VK(vkCreateWin32SurfaceKHR(instance,&ci,nullptr,&surface));
    u32 n=0;
    VK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
    std::vector<VkPhysicalDevice> devices(n);
    VK(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
    VkPhysicalDevice gpu{};
    for(auto candidate:devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(candidate,&p);
        if(p.vendorID==0x10de) {gpu=candidate;break;}
    }
    CHECK(gpu);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families.data());
    u32 family=0;
    for(;family<n;++family) {
        VkBool32 supported=VK_FALSE;
        VK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu,family,surface,&supported));
        if ((families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT) && supported) break;
    }
    CHECK(family<n);
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    float priority=1;
    queueInfo.queueFamilyIndex=family;queueInfo.queueCount=1;queueInfo.pQueuePriorities=&priority;
    const char *ext=VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pQueueCreateInfos=&queueInfo;di.queueCreateInfoCount=1;di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    VkDevice device;
    auto create=reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(instance,"vkCreateDevice"));
    VK(create(gpu,&di,nullptr,&device));
    auto get=reinterpret_cast<PFN_vkGetDeviceProcAddr>(vkGetInstanceProcAddr(instance,"vkGetDeviceProcAddr"));
    API(GetDeviceQueue);API(CreateSwapchainKHR);API(QueuePresentKHR);API(DestroySwapchainKHR);API(DestroyDevice);
    API(GetSwapchainImagesKHR);
    VkQueue q;
    GetDeviceQueue(device,family,0,&q);
    VkSurfaceCapabilitiesKHR caps{};
    VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu,surface,&caps));
    VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,nullptr));
    std::vector<VkSurfaceFormatKHR> formats(n);
    VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,formats.data()));
    auto rgba=std::find_if(formats.begin(),formats.end(),[](const auto &f){
        return f.format==VK_FORMAT_R8G8B8A8_UNORM || f.format==VK_FORMAT_B8G8R8A8_UNORM;
    });
    CHECK(rgba!=formats.end());
    auto format=*rgba;
    VkSwapchainCreateInfoKHR si{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    si.surface=surface;si.minImageCount=caps.minImageCount;si.imageFormat=format.format;si.imageColorSpace=format.colorSpace;
    si.imageExtent=caps.currentExtent;si.imageArrayLayers=1;
    si.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    CHECK((caps.supportedUsageFlags&si.imageUsage)==si.imageUsage);
    si.preTransform=caps.currentTransform;si.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    si.presentMode=VK_PRESENT_MODE_FIFO_KHR;si.clipped=VK_FALSE;
    VkSwapchainKHR swap;
    VK(CreateSwapchainKHR(device,&si,nullptr,&swap));
    VK(GetSwapchainImagesKHR(device,swap,&n,nullptr));
    std::vector<VkImage> images(n);
    const auto &registered=ef::vk::rt->surfaces.at(swap);
    CHECK(!registered.firstSerial);
    if (n>1) {
        u32 partial=n-1;
        CHECK(GetSwapchainImagesKHR(device,swap,&partial,images.data())==VK_INCOMPLETE);
        CHECK(!registered.firstSerial);
    }
    VK(GetSwapchainImagesKHR(device,swap,&n,images.data()));
    const auto first=registered.serial(images.front());
    CHECK(first && registered.serial(images.back())==first+n-1 && !registered.trace.first);
    VK(GetSwapchainImagesKHR(device,swap,&n,images.data()));
    CHECK(registered.serial(images.front())==first);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.queueFamilyIndex=family;
    VkCommandPool pool;
    VK(vkCreateCommandPool(device,&pc,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandBufferCount=1;ai.commandPool=pool;
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(device,&ai,&cmd));
    VkSemaphoreCreateInfo createSem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquire{},ready{};
    VK(vkCreateSemaphore(device,&createSem,nullptr,&acquire)); VK(vkCreateSemaphore(device,&createSem,nullptr,&ready));
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=4;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer pixel;
    VK(vkCreateBuffer(device,&bi,nullptr,&pixel));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device,pixel,&requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(gpu,&memory);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ma.allocationSize=requirements.size;
    const auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (;ma.memoryTypeIndex<memory.memoryTypeCount;++ma.memoryTypeIndex)
        if ((requirements.memoryTypeBits&(1u<<ma.memoryTypeIndex)) &&
            (memory.memoryTypes[ma.memoryTypeIndex].propertyFlags&flags)==flags) break;
    CHECK(ma.memoryTypeIndex<memory.memoryTypeCount);
    VkDeviceMemory allocation;
    VK(vkAllocateMemory(device,&ma,nullptr,&allocation));
    VK(vkBindBufferMemory(device,pixel,allocation,0));
    void *mapped{};
    VK(vkMapMemory(device,allocation,0,4,0,&mapped));
    std::vector<bool> shown(n);
    std::vector<bool> dimmed(n);
    u32 checked=0;
    const auto nextFrame=n+4;
    bool sawDimmed=false,sawSpare=false,sawFull=false;
    const auto reloadAt=nextFrame*4;
    for(u32 i=0;i<(animate?reloadAt+nextFrame:nextFrame);++i) {
        u32 index=0;
        VK(vkAcquireNextImageKHR(device,swap,5000000000ull,acquire,nullptr,&index));
        VK(vkResetCommandPool(device,pool,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd,&begin));
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=images[index];b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        // Reacquire the image before reading the result of the previous
        // present. The runtime draws after the application's last submit.
        if (shown[index]) {
            b.oldLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&b);
            VkBufferImageCopy region{};
            region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            region.imageOffset={int(si.imageExtent.width/2),int(si.imageExtent.height/2),0};
            region.imageExtent={1,1,1};
            vkCmdCopyImageToBuffer(cmd,images[index],b.newLayout,pixel,1,&region);
            b.oldLayout=b.newLayout;b.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        }
        b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&b);
        VkClearColorValue black{};
        vkCmdClearColorImage(cmd,images[index],b.newLayout,&black,1,&b.subresourceRange);
        b.oldLayout=b.newLayout;b.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=0;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,nullptr,0,nullptr,1,&b);
        VK(vkEndCommandBuffer(cmd));
        VkPipelineStageFlags wait=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        sub.waitSemaphoreCount=1;sub.pWaitSemaphores=&acquire;sub.pWaitDstStageMask=&wait;
        sub.commandBufferCount=1;sub.pCommandBuffers=&cmd;sub.signalSemaphoreCount=1;sub.pSignalSemaphores=&ready;
        VK(vkQueueSubmit(q,1,&sub,nullptr));
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.swapchainCount=1;pi.pSwapchains=&swap;pi.pImageIndices=&index;
        pi.waitSemaphoreCount=1;pi.pWaitSemaphores=&ready;
        // Extra presents replay the same frame. Once every image can
        // have a recording, advance the game once and change just x87.
        if (animate && i==nextFrame) ef::vk::rt->clock.drew=true;
        const bool defer=animate && i>=nextFrame*2 && i<reloadAt && shown[index];
        if (defer) {
            waited={};
            waitForFences=ef::vk::api.WaitForFences;
            ef::vk::api.WaitForFences=busy;
        }
        if (animate && i==reloadAt) ef::vk::rt->reloadUI.store(true);
        VK(QueuePresentKHR(q,&pi));
        if (defer) {
            ef::vk::api.WaitForFences=waitForFences;
            const auto &image=registered.slots[index];
            const auto &[primary,spare]=image.recordings;
            CHECK(primary.submitted && spare.submitted && primary.command!=spare.command);
            CHECK(primary.complete!=spare.complete && primary.descriptorPool!=spare.descriptorPool);
            CHECK(primary.draws.size()==1 && spare.draws.size()==1 && primary.draws[0].params!=spare.draws[0].params);
            if (!waited) {
                CHECK(image.lastWasSpare);
                sawSpare=true;
            } else {
                CHECK(waited==(image.lastWasSpare?spare.complete:primary.complete));
                sawFull=true;
            }
        }
        if (animate && i==reloadAt) for (const auto &image:registered.slots)
            CHECK(!image.recordings[1].submitted && !image.recordings[1].recordedFrame);
        VK(vkQueueWaitIdle(q));
        if (shown[index]) {
            auto c=static_cast<const unsigned char *>(mapped);
            std::cout<<"Menu center pixel: "<<int(c[0])<<" "<<int(c[1])<<" "<<int(c[2])<<" "<<int(c[3])<<"\n";
            if (native) {
                const int red=format.format==VK_FORMAT_R8G8B8A8_UNORM?0:2;
                CHECK(c[red]>=250 && c[1]<5 && c[2-red]<5);
            } else if (palette) {
                // The sample is inside the red quadrant of the built-in
                // wheel. The untextured panel alone must not satisfy it.
                const auto red=format.format==VK_FORMAT_B8G8R8A8_UNORM?2u:0u;
                CHECK(c[red]>=245 && c[1]>140 && c[1]<191 && c[2-red]>130 && c[2-red]<178);
            } else if (passes) {
                // High=2.0, Low=0.25, High+=Low, Low+=High/9, window=Low+0.125.
                CHECK(c[1]>=158 && c[1]<=162 && !c[0] && !c[2]);
            } else if (dimmed[index]) {
                CHECK(c[1]>=52 && c[1]<=58 && c[0]<24 && c[2]<24);
                sawDimmed=true;
            } else CHECK(c[1]>=120 && c[1]<=128 && c[0]<24 && c[2]<24);
            ++checked;
        }
        // The first present samples real focus. The hidden test window
        // must stay in the background, so feed its synthetic input after it.
        if (native && !i) {
            ef::Frame frame;
            frame.width=frame.height=128;
            frame.pressed=[](auto key){return key=="f7";};
            auto &scripts=ef::vk::rt->scripts;
            scripts.present(frame);
            CHECK(scripts.stats().files==1 && scripts.stats().features.menu && scripts.overlay().size()==1);
        } else shown[index]=true;
        dimmed[index]=i>=nextFrame;
    }
    CHECK(checked);
    if (animate) CHECK(sawDimmed && ef::vk::rt->metrics.menuRefreshes && sawSpare && sawFull);
    if (animate) CHECK(ef::vk::rt->metrics.menuSpare && ef::vk::rt->metrics.menuSaturated);
    if (palette) {
        const auto &scripts=ef::vk::rt->scripts;
        CHECK(!scripts.stats().errors && scripts.stats().features.menuPalette);
        CHECK(scripts.overlay().size()==6 && !scripts.overlay()[1].image.data);
    }
    if (passes) {
        const auto &scripts=ef::vk::rt->scripts;
        CHECK(!scripts.stats().errors && !scripts.stats().invalid && scripts.overlay().size()==11);
        const auto &items=scripts.overlay();
        CHECK(items[0].target.data==items[2].target.data && items[0].target.viewFormat==10);
        CHECK(items[3].textures.size()==1 && items[3].textures[0].view.data==items[0].target.data);
        CHECK(items[3].target.viewFormat==28);
    }
    if (layers) {
        const auto &items=ef::vk::rt->scripts.overlay();
        CHECK(items.size()==1 && items[0].textures.size()==3 && items[0].count==4);
        CHECK(items[0].instances==2 && items[0].start==7 && items[0].firstInstance==3);
    }
    vkUnmapMemory(device,allocation);
    vkDestroyBuffer(device,pixel,nullptr);
    vkFreeMemory(device,allocation,nullptr);
    std::ifstream log(root/"efmr.log");
    std::string lines{std::istreambuf_iterator<char>(log),{}};
    std::cout<<lines;
    CHECK(lines.find("Menu submitted")!=std::string::npos);
    CHECK(lines.find("Menu commands reused")!=std::string::npos);
    vkDestroySemaphore(device,acquire,nullptr);vkDestroySemaphore(device,ready,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    DestroySwapchainKHR(device,swap,nullptr);
    CHECK(!ef::vk::rt->surfaces.contains(swap));
    DestroyDevice(device,nullptr);
    vkDestroySurfaceKHR(instance,surface,nullptr);
    vkDestroyInstance(instance,nullptr);
    DestroyWindow(window);
    if (layers) std::cout<<"Layered overlay textures=3 instances=2 firstVertex=7 firstInstance=3\n";
    if (passes) std::cout<<"Two private layers with feedback rejection and clear recovery\n";
}
