#include <windows.h>
#include <vulkan/vulkan.h>
#include <spirv-tools/libspirv.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "vulkan/runtime.h"
#include "vulkan/runtime_state.h"
#include "shader/shader.h"
#include "vulkan/frame/hdr_output.h"
#include "vulkan/frame/hdr_scene.h"
#include "postfx_scene_fixture.h"
namespace fs=std::filesystem;
using u32=uint32_t;
#define CHECK(x) do{if (!(x)){std::cerr<<"Line "<<__LINE__<<": " #x "\n";return 1;}}while(0)
#define VK(x) CHECK((x)==VK_SUCCESS)

// The game's last steps, under the validation layer, through the runtime's hooks:
// an UberPost-shaped full-screen draw, a blended interface draw in the same
// pass, a later pass that draws with whatever is still bound, then the blit to
// a stand-in. The passes bind a depth-stencil and the pipelines keep depth,
// stencil and blend constants dynamic, as the game's UberPost does, and their
// values are set before and after the final draw. The same
// draws recorded past the hooks are the reference.
// Later frames insert the copies the game adds while its interface blurs what
// is behind it, or draw with a program that has no twin.
// Checks: the scene image holds the LogC input, game targets are byte-identical
// to the reference, the later pass sees the game's bindings, and the blit's
// mapping is registered for the stand-in.
namespace {
constexpr VkExtent2D extent{64,32};
VkDevice device{};
VkPhysicalDeviceMemoryProperties memory{};
std::vector<VkImage> lower;
std::vector<VkDeviceMemory> lowerMemory;
const auto fakeChain=reinterpret_cast<VkSwapchainKHR>(uintptr_t(0x5158));

u32 memory_type(u32 bits,VkMemoryPropertyFlags flags) {
    for (u32 i=0;i<memory.memoryTypeCount;++i)
        if ((bits&1u<<i) && (memory.memoryTypes[i].propertyFlags&flags)==flags) return i;
    return UINT32_MAX;
}
VkDeviceMemory bind(VkImage image) {
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device,image,&req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize=req.size;ai.memoryTypeIndex=memory_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory m{};
    if (vkAllocateMemory(device,&ai,nullptr,&m)!=VK_SUCCESS || vkBindImageMemory(device,image,m,0)!=VK_SUCCESS) return {};
    return m;
}
VkResult VKAPI_CALL fake_create(VkDevice d,const VkSwapchainCreateInfoKHR *ci,const VkAllocationCallbacks *,VkSwapchainKHR *out) {
    for (u32 i=0;i<3;++i) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType=VK_IMAGE_TYPE_2D;ii.format=ci->imageFormat;ii.extent={ci->imageExtent.width,ci->imageExtent.height,1};
        ii.mipLevels=ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.usage=ci->imageUsage;
        VkImage image{};
        if (vkCreateImage(d,&ii,nullptr,&image)!=VK_SUCCESS) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        lower.push_back(image);
        lowerMemory.push_back(bind(image));
    }
    *out=fakeChain;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL fake_images(VkDevice,VkSwapchainKHR,u32 *count,VkImage *images) {
    if (!images) {*count=u32(lower.size());return VK_SUCCESS;}
    *count=std::min(*count,u32(lower.size()));
    std::copy_n(lower.begin(),*count,images);
    return VK_SUCCESS;
}
VkResult VKAPI_CALL fake_present(VkQueue,const VkPresentInfoKHR *) {return VK_SUCCESS;}
void VKAPI_CALL fake_destroy(VkDevice d,VkSwapchainKHR,const VkAllocationCallbacks *) {
    for (auto i:lower) vkDestroyImage(d,i,nullptr);
    for (auto m:lowerMemory) vkFreeMemory(d,m,nullptr);
    lower.clear();lowerMemory.clear();
}
void barrier(VkCommandBuffer cmd,VkImage image,VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst,
             VkPipelineStageFlags srcStage,VkPipelineStageFlags dstStage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.image=image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    b.oldLayout=from;b.newLayout=to;b.srcAccessMask=src;b.dstAccessMask=dst;
    vkCmdPipelineBarrier(cmd,srcStage,dstStage,0,0,nullptr,0,nullptr,1,&b);
}

const char *fullscreen=R"(
struct O {float4 pos:SV_Position;float2 uv:TEXCOORD0;};
O main(uint id:SV_VertexID) {
    O o;
    float2 p=float2((id<<1)&2,id&2);
    o.pos=float4(p*2-1,0,1);o.uv=p;
    return o;
})";
// A world-space interface draw: premultiplied, reads the same set as the final pass.
const char *interfacePixel=R"(
[[vk::binding(2,3)]] Texture2D lut;
[[vk::binding(1,3)]] SamplerState smp;
float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target {
    return float4(lut.SampleLevel(smp,float2(0.5,0.5),0).rgb*0.5,0.5);
})";
// Hidden/HGRP/Blit pass 24, as in the game.
const char *blitVertex=R"(
[[vk::binding(0,3)]] cbuffer PerPass {float f0;float flipX;float flipY;float f3;float f4;float f5;float f6;float f7;};
[[vk::binding(4,3)]] cbuffer Blit {float4 scaleBias;};
struct O {float4 pos:SV_Position;float2 uv:TEXCOORD0;};
O main(uint id:SV_VertexID) {
    float s=float((id<<1)&2),t=float(id&2);
    float2 c=float2(s,t)*2-1;
    O o;
    o.pos=float4(c.x*(1-2*flipX),-c.y*(1-2*flipY),0,1);
    o.uv=float2(s,1-t)*scaleBias.xy+scaleBias.zw;
    return o;
})";
const char *blitPixel=R"(
[[vk::binding(3,3)]] Texture2D source;
[[vk::binding(1,3)]] SamplerState smp;
float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target {
    return float4(source.SampleLevel(smp,uv,0).rgb,0);
})";

// Hidden/HGRP/Blit pass 0: one block, no flips, alpha kept.
const char *copyVertex=R"(
[[vk::binding(4,3)]] cbuffer Globals {float4 scaleBias;float4 rect;float lod;float2 texels;uint slice;int unused;};
struct O {float4 pos:SV_Position;float2 uv:TEXCOORD0;};
O main(uint id:SV_VertexID) {
    float s=float((id<<1)&2),t=float(id&2);
    float2 c=float2(s,t)*2-1;
    O o;
    o.pos=float4(c.x,-c.y,1,1);
    o.uv=float2(s,1-t)*scaleBias.xy+scaleBias.zw;
    return o;
})";
const char *copyPixel=R"(
[[vk::binding(3,3)]] Texture2D source;
[[vk::binding(1,3)]] SamplerState smp;
float4 main(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target {return source.SampleLevel(smp,uv,0);})";

std::vector<u32> final_pass(std::string_view grade=scene_fixture::encode) {
    auto text=scene_fixture::source;
    auto replace=[&](std::string_view from,std::string_view to) {
        for (auto at=text.find(from);at!=text.npos;at=text.find(from,at+to.size())) text.replace(at,from.size(),to);
    };
    replace("FINAL",grade);
    replace("%user Binding 4","%user Binding 35");
    // compile_hlsl moves textures up by 32 and samplers by 224. Match its numbering.
    replace("%lut Binding 2","%lut Binding 34");
    replace("%scene Binding 3","%scene Binding 35");
    replace("%smp Binding 1","%smp Binding 225");
    std::vector<u32> words;
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_1);
    if (!tools.Assemble(text,&words)) words.clear();
    return words;
}
}

int main() {
    const fs::path root="hdr-scene-case";
    fs::create_directories(root/"Mods");
    std::ofstream(root/"efmr-hdr.ini")<<"[hdr]\nenabled=on\npaper_white=203\npeak=1000\nhighlights=1\ncurve=gamma22\n";
    CHECK(ef::vk::start_runtime(GetModuleHandleW(L"vulkan-1.dll"),root));
    VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    appInfo.apiVersion=VK_API_VERSION_1_2;
    const char *surfaceExtension=VK_KHR_SURFACE_EXTENSION_NAME;
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo=&appInfo;ii.enabledExtensionCount=1;ii.ppEnabledExtensionNames=&surfaceExtension;
    VkInstance instance;
    VK(vkCreateInstance(&ii,nullptr,&instance));
    u32 n=0;
    VK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
    std::vector<VkPhysicalDevice> devices(n);
    VK(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
    VkPhysicalDevice gpu{};
    for (auto candidate:devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(candidate,&p);
        if (p.vendorID==0x10de) {gpu=candidate;break;}
    }
    CHECK(gpu);
    vkGetPhysicalDeviceMemoryProperties(gpu,&memory);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families.data());
    u32 family=0;
    while (family<n && !(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT)) ++family;
    CHECK(family<n);
    float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex=family;qi.queueCount=1;qi.pQueuePriorities=&priority;
    // Stand-in passes end in PRESENT_SRC_KHR, which needs the swapchain extension.
    const char *ext=VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
    auto create=reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(instance,"vkCreateDevice"));
    VK(create(gpu,&di,nullptr,&device));
    CHECK(ef::vk::active.load()==device);
    CHECK(ef::vk::hdr_wanted());
    // Everything the game would call goes through the runtime's device table.
    auto get=reinterpret_cast<PFN_vkGetDeviceProcAddr>(vkGetInstanceProcAddr(instance,"vkGetDeviceProcAddr"));
#define API(x) auto x=reinterpret_cast<PFN_vk##x>(get(device,"vk" #x)); CHECK(x)
    API(CreateImage);API(CreateImageView);API(CreateBuffer);API(BindBufferMemory);API(MapMemory);API(CreateShaderModule);
    API(CreateDescriptorSetLayout);API(CreatePipelineLayout);API(CreateRenderPass);API(CreateFramebuffer);
    API(CreateGraphicsPipelines);API(CreateDescriptorPool);API(AllocateDescriptorSets);API(UpdateDescriptorSets);
    API(CreateCommandPool);API(AllocateCommandBuffers);API(BeginCommandBuffer);API(EndCommandBuffer);
    API(CmdBeginRenderPass);API(CmdEndRenderPass);API(CmdBindPipeline);API(CmdBindDescriptorSets);
    API(CmdSetViewport);API(CmdSetScissor);API(CmdDraw);API(CmdPushConstants);API(CmdExecuteCommands);
    API(CmdBeginQuery);API(CmdEndQuery);
    API(CmdSetStencilReference);API(CmdSetStencilCompareMask);API(CmdSetDepthBias);API(CmdSetBlendConstants);API(DestroyPipeline);API(DestroyDevice);
#undef API
    VkQueue queue{};
    vkGetDeviceQueue(device,family,0,&queue);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.queueFamilyIndex=family;
    VkCommandPool pool{};
    VK(CreateCommandPool(device,&pc,nullptr,&pool));
    auto command=[&](bool hooked) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=pool;ai.commandBufferCount=1;
        VkCommandBuffer cmd{};
        (hooked?AllocateCommandBuffers:ef::vk::api.AllocateCommandBuffers)(device,&ai,&cmd);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        (hooked?BeginCommandBuffer:ef::vk::api.BeginCommandBuffer)(cmd,&bi);
        return cmd;
    };
    auto submit=[&](VkCommandBuffer cmd) {
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount=1;si.pCommandBuffers=&cmd;
        return vkQueueSubmit(queue,1,&si,nullptr)==VK_SUCCESS && vkQueueWaitIdle(queue)==VK_SUCCESS;
    };

    // Stand-ins behind a fake lower layer, as with Streamline's proxy images.
    {
        std::unique_lock lock(ef::vk::rt->guard);
        ef::vk::hdr_assume_layer_for_tests();
    }
    const ef::vk::HdrNext next{fake_create,fake_images,fake_present,fake_destroy};
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.minImageCount=3;sci.imageFormat=VK_FORMAT_R8G8B8A8_UNORM;sci.imageColorSpace=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sci.imageExtent=extent;sci.imageArrayLayers=1;
    sci.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkSwapchainKHR chain{};
    VK(ef::vk::hdr_interposer_create(next,device,&sci,nullptr,&chain));
    u32 count=3;
    std::vector<VkImage> standIns(3);
    VK(ef::vk::hdr_interposer_images(next,device,chain,&count,standIns.data()));
    const auto standIn=standIns[0];
    {
        std::unique_lock lock(ef::vk::rt->guard);
        CHECK(ef::vk::hdr_active() && ef::vk::hdr_stand_in(standIn));
    }

    // Images, created like the game's so the runtime registers them.
    std::vector<VkDeviceMemory> memories;
    auto image=[&](VkFormat format,VkExtent2D size,VkImageUsageFlags usage,VkImageView &view) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=format;ci.extent={size.width,size.height,1};
        ci.mipLevels=ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.usage=usage;
        VkImage out{};
        if (CreateImage(device,&ci,nullptr,&out)!=VK_SUCCESS) return out;
        memories.push_back(bind(out));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=out;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        CreateImageView(device,&vi,nullptr,&view);
        return out;
    };
    constexpr auto sampledDst=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr auto target=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageView sceneView{},lutView{},uberView{},nextView{},uberRefView{},nextRefView{},standInView{},middleView{};
    const auto scene=image(VK_FORMAT_R16G16B16A16_SFLOAT,extent,sampledDst,sceneView);
    const auto lut=image(VK_FORMAT_R16G16B16A16_SFLOAT,{64,4},sampledDst,lutView);
    const auto uber=image(VK_FORMAT_R8G8B8A8_UNORM,extent,target,uberView);
    const auto after=image(VK_FORMAT_R8G8B8A8_UNORM,extent,target,nextView);
    const auto uberRef=image(VK_FORMAT_R8G8B8A8_UNORM,extent,target,uberRefView);
    const auto afterRef=image(VK_FORMAT_R8G8B8A8_UNORM,extent,target,nextRefView);
    const auto middle=image(VK_FORMAT_R8G8B8A8_UNORM,extent,target,middleView);
    CHECK(scene && lut && uber && after && uberRef && afterRef && middle);
    {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=standIn;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=VK_FORMAT_R8G8B8A8_UNORM;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        VK(CreateImageView(device,&vi,nullptr,&standInView));
    }
    {
        auto cmd=command(false);
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        for (auto [img,value]:{std::pair{scene,VkClearColorValue{{8,4,2,1}}},std::pair{lut,VkClearColorValue{{0.5f,0.25f,1,1}}}}) {
            barrier(cmd,img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,0,VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
            vkCmdClearColorImage(cmd,img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&range);
            barrier(cmd,img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
        CHECK(submit(cmd));
    }

    // Uniform blocks of the blit: flipY=1, scale 1, bias 0. Then two of the plain copy.
    VkBuffer uniforms{};
    {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=512;bi.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VK(CreateBuffer(device,&bi,nullptr,&uniforms));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device,uniforms,&req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize=req.size;
        ai.memoryTypeIndex=memory_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkDeviceMemory m{};
        VK(vkAllocateMemory(device,&ai,nullptr,&m));
        memories.push_back(m);
        VK(BindBufferMemory(device,uniforms,m,0));
        void *data{};
        VK(MapMemory(device,m,0,VK_WHOLE_SIZE,0,&data));
        const float flips[8]{0,0,1,0,0,0,0,0},scaleBias[4]{1,1,0,0},part[4]{0.5f,1,0.25f,0};
        std::memset(data,0,512);
        std::memcpy(data,flips,sizeof(flips));
        std::memcpy(static_cast<char *>(data)+256,scaleBias,sizeof(scaleBias));
        std::memcpy(static_cast<char *>(data)+384,part,sizeof(part));
    }

    // Set 3 of a four-set layout, as in the game.
    const VkDescriptorSetLayoutBinding bindings[]{
        {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_ALL_GRAPHICS},
        {4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_ALL_GRAPHICS},
        {34,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_ALL_GRAPHICS},
        {35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_ALL_GRAPHICS},
        {225,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_ALL_GRAPHICS}};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout empty{},setLayout{};
    VK(CreateDescriptorSetLayout(device,&sl,nullptr,&empty));
    sl.bindingCount=5;sl.pBindings=bindings;
    VK(CreateDescriptorSetLayout(device,&sl,nullptr,&setLayout));
    const VkDescriptorSetLayout sets[]{empty,empty,empty,setLayout};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount=4;pl.pSetLayouts=sets;
    VkPipelineLayout layout{},uiLayout{};
    VK(CreatePipelineLayout(device,&pl,nullptr,&layout));
    // A second layout with push constants, as later interface passes may use.
    VkPushConstantRange pushRange{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};
    auto uiPl=pl;
    uiPl.pushConstantRangeCount=1;uiPl.pPushConstantRanges=&pushRange;
    VK(CreatePipelineLayout(device,&uiPl,nullptr,&uiLayout));
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,10},{VK_DESCRIPTOR_TYPE_SAMPLER,5},
                                       {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,10}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=6;dp.poolSizeCount=3;dp.pPoolSizes=sizes;
    VkDescriptorPool descriptorPool{};
    VK(CreateDescriptorPool(device,&dp,nullptr,&descriptorPool));
    // Final pass, last copy, nothing; last copy of the middle image, copies onto it.
    const VkDescriptorSetLayout six[]{setLayout,setLayout,empty,setLayout,setLayout,setLayout};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=descriptorPool;ai.descriptorSetCount=6;ai.pSetLayouts=six;
    VkDescriptorSet gameSet[6]{};
    VK(AllocateDescriptorSets(device,&ai,gameSet));
    VkSamplerCreateInfo smp{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    smp.addressModeU=smp.addressModeV=smp.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler sampler{};
    VK(vkCreateSampler(device,&smp,nullptr,&sampler));
    {
        const VkDescriptorImageInfo sampled{sampler},lutInfo{nullptr,lutView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            sceneInfo{nullptr,sceneView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            uberInfo{nullptr,uberView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            middleInfo{nullptr,middleView,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo flipInfo{uniforms,0,32},blitInfo{uniforms,256,64},partInfo{uniforms,384,64};
        auto write=[](VkDescriptorSet set,u32 binding,VkDescriptorType type,const VkDescriptorImageInfo *image,
                      const VkDescriptorBufferInfo *buffer) {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=set;w.dstBinding=binding;w.descriptorCount=1;w.descriptorType=type;w.pImageInfo=image;w.pBufferInfo=buffer;
            return w;
        };
        const VkWriteDescriptorSet writes[]{
            write(gameSet[0],225,VK_DESCRIPTOR_TYPE_SAMPLER,&sampled,nullptr),
            write(gameSet[0],34,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&lutInfo,nullptr),
            write(gameSet[0],35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&sceneInfo,nullptr),
            write(gameSet[1],0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&flipInfo),
            write(gameSet[1],225,VK_DESCRIPTOR_TYPE_SAMPLER,&sampled,nullptr),
            write(gameSet[1],35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&uberInfo,nullptr),
            write(gameSet[1],4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&blitInfo),
            write(gameSet[3],0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&flipInfo),
            write(gameSet[3],225,VK_DESCRIPTOR_TYPE_SAMPLER,&sampled,nullptr),
            write(gameSet[3],35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&middleInfo,nullptr),
            write(gameSet[3],4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&blitInfo),
            write(gameSet[4],225,VK_DESCRIPTOR_TYPE_SAMPLER,&sampled,nullptr),
            write(gameSet[4],35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&uberInfo,nullptr),
            write(gameSet[4],4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&blitInfo),
            write(gameSet[5],225,VK_DESCRIPTOR_TYPE_SAMPLER,&sampled,nullptr),
            write(gameSet[5],35,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,&uberInfo,nullptr),
            write(gameSet[5],4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,nullptr,&partInfo)};
        UpdateDescriptorSets(device,u32(std::size(writes)),writes,0,nullptr);
    }

    // Passes: the game's 8-bit target ends readable; the stand-in ends readable for the test.
    auto pass=[&](VkImageLayout final,VkAttachmentLoadOp load) {
        VkAttachmentDescription colour{};
        colour.format=VK_FORMAT_R8G8B8A8_UNORM;colour.samples=VK_SAMPLE_COUNT_1_BIT;
        colour.loadOp=load;colour.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        colour.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colour.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colour.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;colour.finalLayout=final;
        // Every game pass here also binds a D24S8 depth-stencil, as the game's do.
        VkAttachmentDescription attachments[2]{colour,{}};
        auto &depth=attachments[1];
        depth.format=VK_FORMAT_D24_UNORM_S8_UINT;depth.samples=VK_SAMPLE_COUNT_1_BIT;
        depth.loadOp=depth.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp=depth.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        depth.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;depth.finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},depthRef{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        sub.pDepthStencilAttachment=&depthRef;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto depthAccess=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        const VkSubpassDependency deps[]{
            {VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|tests,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|tests,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|depthAccess},
            {0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|tests,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|tests,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|depthAccess}};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=2;rp.pAttachments=attachments;rp.subpassCount=1;rp.pSubpasses=&sub;
        rp.dependencyCount=2;rp.pDependencies=deps;
        VkRenderPass out{};
        CreateRenderPass(device,&rp,nullptr,&out);
        return out;
    };
    const auto gamePass=pass(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ATTACHMENT_LOAD_OP_CLEAR);
    const auto blitPass=pass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ATTACHMENT_LOAD_OP_DONT_CARE);
    CHECK(gamePass && blitPass);
    VkImageView depthView{};
    VkImage depthImage{};
    {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=VK_FORMAT_D24_UNORM_S8_UINT;ci.extent={extent.width,extent.height,1};
        ci.mipLevels=ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VK(CreateImage(device,&ci,nullptr,&depthImage));
        memories.push_back(bind(depthImage));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=depthImage;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ci.format;
        vi.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1};
        VK(CreateImageView(device,&vi,nullptr,&depthView));
    }
    auto framebuffer=[&](VkRenderPass rp,VkImageView view) {
        const VkImageView views[]{view,depthView};
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass=rp;fi.attachmentCount=2;fi.pAttachments=views;fi.width=extent.width;fi.height=extent.height;fi.layers=1;
        VkFramebuffer out{};
        CreateFramebuffer(device,&fi,nullptr,&out);
        return out;
    };
    const auto fbUber=framebuffer(gamePass,uberView),fbNext=framebuffer(gamePass,nextView);
    const auto fbUberRef=framebuffer(gamePass,uberRefView),fbNextRef=framebuffer(gamePass,nextRefView);
    const auto fbStandIn=framebuffer(blitPass,standInView),fbMiddle=framebuffer(gamePass,middleView);

    auto module=[&](const std::vector<u32> &words) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize=words.size()*4;mi.pCode=words.data();
        VkShaderModule out{};
        if (!words.empty()) CreateShaderModule(device,&mi,nullptr,&out);
        return out;
    };
    auto hlsl=[&](const char *src,VkShaderStageFlagBits stage) {
        std::string error;
        auto words=ef::compile_hlsl(src,stage,error);
        if (words.empty()) std::cerr<<error<<'\n';
        return module(words);
    };
    const auto vsFull=hlsl(fullscreen,VK_SHADER_STAGE_VERTEX_BIT),psUi=hlsl(interfacePixel,VK_SHADER_STAGE_FRAGMENT_BIT);
    const auto vsBlit=hlsl(blitVertex,VK_SHADER_STAGE_VERTEX_BIT),psBlit=hlsl(blitPixel,VK_SHADER_STAGE_FRAGMENT_BIT);
    const auto vsCopy=hlsl(copyVertex,VK_SHADER_STAGE_VERTEX_BIT),psCopy=hlsl(copyPixel,VK_SHADER_STAGE_FRAGMENT_BIT);
    const auto psUber=module(final_pass()),psUser=module(final_pass(scene_fixture::userLut));
    CHECK(vsFull && psUi && vsBlit && psBlit && vsCopy && psCopy && psUber && psUser);
    auto pipeline=[&](VkShaderModule vs,VkShaderModule ps,VkRenderPass rp,bool blend,VkPipelineLayout pipeLayout) {
        VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                  {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=vs;stages[0].pName="main";
        stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=ps;stages[1].pName="main";
        VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount=viewport.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.cullMode=VK_CULL_MODE_NONE;raster.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.blendEnable=blend;
        attachment.srcColorBlendFactor=attachment.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor=attachment.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo colour{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        colour.attachmentCount=1;colour.pAttachments=&attachment;
        // Depth, stencil and blend constants stay dynamic but unused, as Unity declares them.
        const VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_DEPTH_BIAS,VK_DYNAMIC_STATE_DEPTH_BOUNDS,VK_DYNAMIC_STATE_BLEND_CONSTANTS,
            VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK};
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.maxDepthBounds=1;
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount=7;dynamic.pDynamicStates=states;
        VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.stageCount=2;gi.pStages=stages;gi.pVertexInputState=&input;gi.pInputAssemblyState=&assembly;
        gi.pViewportState=&viewport;gi.pRasterizationState=&raster;gi.pMultisampleState=&multisample;
        gi.pColorBlendState=&colour;gi.pDynamicState=&dynamic;gi.pDepthStencilState=&depth;gi.layout=pipeLayout;gi.renderPass=rp;
        VkPipeline out{};
        CreateGraphicsPipelines(device,nullptr,1,&gi,nullptr,&out);
        return out;
    };
    const auto uberPipe=pipeline(vsFull,psUber,gamePass,false,layout);
    const auto uiPipe=pipeline(vsFull,psUi,gamePass,true,uiLayout);
    const auto blitPipe=pipeline(vsBlit,psBlit,blitPass,false,layout);
    const auto copyPipe=pipeline(vsCopy,psCopy,gamePass,false,layout),userPipe=pipeline(vsFull,psUser,gamePass,false,layout);
    CHECK(uberPipe && uiPipe && blitPipe && copyPipe && userPipe);
    {
        std::unique_lock lock(ef::vk::rt->guard);
        const auto &p=ef::vk::rt->pipelines.at(uberPipe);
        CHECK(p.scene[0] && !p.scene[1]);
        CHECK(!ef::vk::rt->pipelines.at(uiPipe).scene[0] && !ef::vk::rt->pipelines.at(blitPipe).scene[0]);
    }

    // Earlier-frame work inside the same primary command buffer: paired query,
    // push constants, empty descriptor set and an executed secondary.
    VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qpi.queryType=VK_QUERY_TYPE_OCCLUSION;qpi.queryCount=1;
    VkQueryPool queryPool{};
    VK(vkCreateQueryPool(device,&qpi,nullptr,&queryPool));
    VkCommandBuffer secondary{};
    {
        VkCommandBufferAllocateInfo sai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        sai.commandPool=pool;sai.level=VK_COMMAND_BUFFER_LEVEL_SECONDARY;sai.commandBufferCount=1;
        VK(AllocateCommandBuffers(device,&sai,&secondary));
        VkCommandBufferInheritanceInfo inh{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo sbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        sbi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;sbi.pInheritanceInfo=&inh;
        VK(BeginCommandBuffer(secondary,&sbi));
        VK(EndCommandBuffer(secondary));
    }

    // One frame of the game's last steps, with either function table.
    const VkViewport full{0,0,float(extent.width),float(extent.height),0,1};
    const VkRect2D whole{{0,0},extent},top{{0,0},{extent.width,extent.height/2}};
    const VkClearValue clear[2]{{},{.depthStencil={1,0}}};
    struct Table {
        PFN_vkCmdBeginRenderPass begin;PFN_vkCmdEndRenderPass end;PFN_vkCmdBindPipeline pipeline;
        PFN_vkCmdBindDescriptorSets sets;PFN_vkCmdSetViewport viewport;PFN_vkCmdSetScissor scissor;PFN_vkCmdDraw draw;
        PFN_vkCmdSetStencilReference reference;PFN_vkCmdSetStencilCompareMask compare;PFN_vkCmdSetDepthBias bias;
        PFN_vkCmdSetBlendConstants constants;PFN_vkCmdPushConstants push;PFN_vkCmdExecuteCommands exec;
        PFN_vkCmdBeginQuery beginQuery;PFN_vkCmdEndQuery endQuery;
    };
    // The game sets its dynamic depth, stencil and blend values around the final pass.
    const float constants[4]{0.25f,0.5f,0.75f,1};
    auto dynamic=[&](VkCommandBuffer cmd,const Table &t,u32 reference) {
        t.reference(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,reference);
        t.compare(cmd,VK_STENCIL_FACE_FRONT_AND_BACK,0xff);
        t.bias(cmd,0,0,0);
        t.constants(cmd,constants);
    };
    auto frame=[&](VkCommandBuffer cmd,const Table &t,VkFramebuffer first,VkFramebuffer second,bool blit,bool prelude) {
        VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rb.renderPass=gamePass;rb.framebuffer=first;rb.renderArea=whole;rb.clearValueCount=2;rb.pClearValues=clear;
        if (prelude) {
            vkCmdResetQueryPool(cmd,queryPool,0,1);
            t.begin(cmd,&rb,VK_SUBPASS_CONTENTS_INLINE);
            t.beginQuery(cmd,queryPool,0,0);
            t.endQuery(cmd,queryPool,0);
            t.end(cmd);
            t.push(cmd,uiLayout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(constants),constants);
            t.exec(cmd,1,&secondary);
        }
        t.begin(cmd,&rb,VK_SUBPASS_CONTENTS_INLINE);
        t.pipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,uberPipe);
        t.sets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&gameSet[2],0,nullptr);
        t.sets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,3,1,&gameSet[0],0,nullptr);
        t.viewport(cmd,0,1,&full);
        t.scissor(cmd,0,1,&whole);
        dynamic(cmd,t,1);
        t.draw(cmd,3,1,0,0);
        dynamic(cmd,t,2);
        t.pipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,uiPipe);
        t.sets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,uiLayout,3,1,&gameSet[0],0,nullptr);
        t.scissor(cmd,0,1,&top);
        t.draw(cmd,3,1,0,0);
        t.end(cmd);
        // The next pass relies on the interface pipeline, set and scissor still bound.
        rb.framebuffer=second;
        t.begin(cmd,&rb,VK_SUBPASS_CONTENTS_INLINE);
        t.draw(cmd,3,1,0,0);
        t.end(cmd);
        if (!blit) return;
        rb.renderPass=blitPass;rb.framebuffer=fbStandIn;
        t.begin(cmd,&rb,VK_SUBPASS_CONTENTS_INLINE);
        t.pipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,blitPipe);
        t.sets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,3,1,&gameSet[1],0,nullptr);
        t.scissor(cmd,0,1,&whole);
        t.draw(cmd,3,1,0,0);
        t.end(cmd);
    };
    // The runtime's own entries bypass its hooks.
    const auto &api=ef::vk::api;
    const Table direct{api.CmdBeginRenderPass,api.CmdEndRenderPass,api.CmdBindPipeline,api.CmdBindDescriptorSets,
                       api.CmdSetViewport,api.CmdSetScissor,api.CmdDraw,vkCmdSetStencilReference,vkCmdSetStencilCompareMask,
                       vkCmdSetDepthBias,api.CmdSetBlendConstants,vkCmdPushConstants,vkCmdExecuteCommands,vkCmdBeginQuery,vkCmdEndQuery};
    const Table hooked{CmdBeginRenderPass,CmdEndRenderPass,CmdBindPipeline,CmdBindDescriptorSets,
                       CmdSetViewport,CmdSetScissor,CmdDraw,CmdSetStencilReference,CmdSetStencilCompareMask,
                       CmdSetDepthBias,CmdSetBlendConstants,CmdPushConstants,CmdExecuteCommands,CmdBeginQuery,CmdEndQuery};
    {
        auto cmd=command(false);
        frame(cmd,direct,fbUberRef,fbNextRef,false,false);
        CHECK(submit(cmd));
    }
    // Readback of all targets.
    constexpr VkDeviceSize plane=extent.width*extent.height*4;
    VkBuffer readback{};
    void *mapped{};
    {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=plane*7;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VK(vkCreateBuffer(device,&bi,nullptr,&readback));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device,readback,&req);
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mi.allocationSize=req.size;
        mi.memoryTypeIndex=memory_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkDeviceMemory m{};
        VK(vkAllocateMemory(device,&mi,nullptr,&m));
        memories.push_back(m);
        VK(vkBindBufferMemory(device,readback,m,0));
        VK(vkMapMemory(device,m,0,VK_WHOLE_SIZE,0,&mapped));
    }
    auto copy=[&](VkCommandBuffer cmd,VkImage img,VkImageLayout layout,VkDeviceSize offset) {
        if (layout!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            barrier(cmd,img,layout,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.bufferOffset=offset;
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageExtent={extent.width,extent.height,1};
        vkCmdCopyImageToBuffer(cmd,img,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback,1,&region);
    };

    auto cmd=command(true);
    frame(cmd,hooked,fbUber,fbNext,true,true);
    std::optional<ef::vk::HdrScene> found;
    VkImage sceneImage{};
    {
        std::unique_lock lock(ef::vk::rt->guard);
        found=ef::vk::hdr_scene_for(standIn);
        CHECK(found && !ef::vk::hdr_scene_for(standIn));
        sceneImage=ef::vk::hdr_scene_target(extent)->image;
    }
    CHECK(found->extent.width==extent.width && found->extent.height==extent.height && found->lut==lutView &&
          found->lutWidth==64 && found->lutHeight==4);
    // flipY=1: the stand-in's top row shows the target's bottom row.
    std::cout<<"scaleBias "<<found->scaleBias[0]<<' '<<found->scaleBias[1]<<' '<<found->scaleBias[2]<<' '<<found->scaleBias[3]<<'\n';
    CHECK(found->scaleBias[0]==1 && found->scaleBias[1]==-1 && found->scaleBias[2]==0 && found->scaleBias[3]==1);
    copy(cmd,uberRef,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,0);
    copy(cmd,afterRef,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,plane);
    copy(cmd,uber,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,plane*2);
    copy(cmd,after,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,plane*3);
    copy(cmd,standIn,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,plane*4);
    copy(cmd,sceneImage,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,plane*5); // 8 bytes per texel: two planes
    VK(EndCommandBuffer(cmd));
    {
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount=1;si.pCommandBuffers=&cmd;
        VK(vkQueueSubmit(queue,1,&si,nullptr));
        VK(vkQueueWaitIdle(queue));
    }
    const auto *bytes=static_cast<const unsigned char *>(mapped);
    auto pixel=[&](VkDeviceSize base,u32 x,u32 y) {u32 v;std::memcpy(&v,bytes+base+(size_t(y)*extent.width+x)*4,4);return v;};
    CHECK(!std::memcmp(bytes,bytes+plane*2,plane));
    CHECK(!std::memcmp(bytes+plane,bytes+plane*3,plane));
    // The interface covers the top half, so the two halves differ.
    CHECK(pixel(0,1,1)!=pixel(0,1,extent.height-2));
    // The next pass drew the interface alone, in the top half only.
    CHECK(pixel(plane,1,1)!=0 && pixel(plane,1,extent.height-2)==0);
    CHECK((pixel(plane*4,5,0)&0xffffff)==(pixel(plane*2,5,extent.height-1)&0xffffff));
    CHECK((pixel(plane*4,5,extent.height-1)&0xffffff)==(pixel(plane*2,5,0)&0xffffff));
    uint16_t texel[4];
    std::memcpy(texel,bytes+plane*5+(size_t(9)*extent.width+17)*8,8);
    std::cout<<"scene texel "<<std::hex<<texel[0]<<' '<<texel[1]<<' '<<texel[2]<<' '<<texel[3]<<std::dec<<'\n';
    // The LogC input: the scene sample (8,4,2) times the fixture's exposure 0.5, alpha 1.
    CHECK(texel[0]==0x4400 && texel[1]==0x4000 && texel[2]==0x3c00 && texel[3]==0x3c00);
    {
        std::ifstream log(root/"efmr.log");
        const std::string lines{std::istreambuf_iterator<char>(log),{}};
        CHECK(lines.find("HDR scene twin ready")!=std::string::npos);
        CHECK(lines.find("HDR scene blit scale=1,1 bias=0,0 flip=0,1")!=std::string::npos);
        CHECK(lines.find("HDR scene skipped")==std::string::npos);
    }

    // Further frames through the hooks: each picture, then the copy onto the stand-in.
    auto draw=[&](VkCommandBuffer cmd,VkFramebuffer fb,VkPipeline pipe,VkDescriptorSet set) {
        VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rb.renderPass=fb==fbStandIn?blitPass:gamePass;rb.framebuffer=fb;rb.renderArea=whole;
        rb.clearValueCount=2;rb.pClearValues=clear;
        CmdBeginRenderPass(cmd,&rb,VK_SUBPASS_CONTENTS_INLINE);
        CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
        CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe==uiPipe?uiLayout:layout,3,1,&set,0,nullptr);
        CmdSetViewport(cmd,0,1,&full);
        CmdSetScissor(cmd,0,1,&whole);
        dynamic(cmd,hooked,1);
        CmdDraw(cmd,3,1,0,0);
        // Interface above the copy, as the game draws it below a blurred panel.
        if (fb==fbMiddle && pipe==copyPipe) {
            CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,uiPipe);
            CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,uiLayout,3,1,&gameSet[0],0,nullptr);
            CmdSetScissor(cmd,0,1,&top);
            CmdDraw(cmd,3,1,0,0);
        }
        CmdEndRenderPass(cmd);
    };
    auto present=[&] {
        std::unique_lock lock(ef::vk::rt->guard);
        return ef::vk::hdr_scene_for(standIn);
    };
    auto same=[](const std::optional<ef::vk::HdrScene> &s,std::array<float,4> map) {
        return s && std::equal(map.begin(),map.end(),s->scaleBias);
    };
    cmd=command(true);
    draw(cmd,fbUber,uberPipe,gameSet[0]);
    draw(cmd,fbMiddle,copyPipe,gameSet[4]);
    draw(cmd,fbStandIn,blitPipe,gameSet[3]);
    CHECK(same(present(),{1,-1,0,1}));
    // The first copy's mapping applies after the last one's.
    draw(cmd,fbUber,uberPipe,gameSet[0]);
    draw(cmd,fbMiddle,copyPipe,gameSet[5]);
    draw(cmd,fbStandIn,blitPipe,gameSet[3]);
    CHECK(same(present(),{0.5f,-1,0.25f,1}));
    // A final pass without a twin, an interface alone, and a pass that never reaches the screen.
    draw(cmd,fbUber,userPipe,gameSet[0]);
    draw(cmd,fbMiddle,copyPipe,gameSet[4]);
    draw(cmd,fbStandIn,blitPipe,gameSet[3]);
    CHECK(!present());
    draw(cmd,fbUber,uiPipe,gameSet[0]);
    draw(cmd,fbStandIn,blitPipe,gameSet[1]);
    CHECK(!present());
    draw(cmd,fbUber,uberPipe,gameSet[0]);
    CHECK(!present());
    CHECK(submit(cmd));
    {
        std::ostringstream report;
        std::unique_lock lock(ef::vk::rt->guard);
        ef::vk::hdr_report(report);
        std::cout<<report.str();
        // The second query of the first frame is the one without a scene.
        CHECK(report.str().find(" copied=2 lost=copy:1,interface:1,no-scene:1,program:1\n")!=std::string::npos);
    }
    {
        std::ifstream log(root/"efmr.log");
        const std::string lines{std::istreambuf_iterator<char>(log),{}};
        CHECK(lines.find("HDR scene skipped reason=program(ps=")!=std::string::npos && lines.find(" lut)")!=std::string::npos);
        CHECK(lines.find("HDR scene skipped reason=interface(ps=")!=std::string::npos);
    }
    // Everything goes, so the device's own teardown runs under the layer too.
    for (auto p:{uberPipe,uiPipe,blitPipe,copyPipe,userPipe}) DestroyPipeline(device,p,nullptr);
    for (auto fb:{fbUber,fbNext,fbUberRef,fbNextRef,fbStandIn,fbMiddle}) vkDestroyFramebuffer(device,fb,nullptr);
    for (auto rp:{gamePass,blitPass}) vkDestroyRenderPass(device,rp,nullptr);
    for (auto m:{vsFull,psUi,vsBlit,psBlit,vsCopy,psCopy,psUber,psUser}) vkDestroyShaderModule(device,m,nullptr);
    vkDestroyQueryPool(device,queryPool,nullptr);
    for (auto l:{layout,uiLayout}) vkDestroyPipelineLayout(device,l,nullptr);
    for (auto l:{empty,setLayout}) vkDestroyDescriptorSetLayout(device,l,nullptr);
    vkDestroyDescriptorPool(device,descriptorPool,nullptr);
    vkDestroySampler(device,sampler,nullptr);
    vkDestroyImageView(device,depthView,nullptr);
    vkDestroyImage(device,depthImage,nullptr);
    for (auto v:{sceneView,lutView,uberView,nextView,uberRefView,nextRefView,standInView,middleView}) vkDestroyImageView(device,v,nullptr);
    for (auto i:{scene,lut,uber,after,uberRef,afterRef,middle}) vkDestroyImage(device,i,nullptr);
    for (auto b:{uniforms,readback}) vkDestroyBuffer(device,b,nullptr);
    for (auto m:memories) vkFreeMemory(device,m,nullptr);
    vkDestroyCommandPool(device,pool,nullptr);
    ef::vk::hdr_interposer_destroy(next,device,chain,nullptr);
    DestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::cout<<"HDR scene checked\n";
    return 0;
}
