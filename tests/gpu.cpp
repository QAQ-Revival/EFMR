#include <windows.h>
#include <vulkan/vulkan.h>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include "efmi/rules.h"
#include "vulkan/runtime.h"
#include "vulkan/runtime_state.h"
#include "vulkan/draw/variants.h"
#include "glow_fixture.h"
#include "custom_graphics_fixture.h"
#include "camera_fixture.h"
#include "reload_fixture.h"
#include "iteration_fixture.h"
#include "dispatch_fixture.h"
#include "inline_fixture.h"
#include "pose_gate_fixture.h"
#include "gpu_depth_fixture.h"
#include "gpu_blend_fixture.h"
#include "mask_fixture.h"
#include "fade_fixture.h"

#define CHECK(expr) do { if (!(expr)) { std::cerr << "Failed line " << __LINE__ << ": " #expr "\n"; return 1; } } while (0)
#define VK(expr) CHECK((expr) == VK_SUCCESS)
using ef::u32;

VkShaderModule shader(VkDevice device, std::span<const u32> words) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size()*4;
    info.pCode = words.data();
    VkShaderModule m{};
    auto create = reinterpret_cast<PFN_vkCreateShaderModule>(vkGetDeviceProcAddr(device,"vkCreateShaderModule"));
    return create(device, &info, nullptr, &m) == VK_SUCCESS ? m : nullptr;
}

VkShaderModule shader(VkDevice device, const char *file) {
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    if (!f) return nullptr;
    std::vector<u32> words(size_t(f.tellg())/4);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(words.data()), words.size()*4);
    return shader(device,words);
}

#include "gpu_texel_fixture.h"
#include "indirect_capture_fixture.h"
#include "luminance_fixture.h"

int main(int argc,char **argv) {
    const bool retain=argc==2 && std::string_view(argv[1])=="--retain";
    const uint16_t indices[]{0,0,0, 0,1,2, 0,2,1, 0,0,0, 1,1,1, 1,2,0, 2,0,1, 2,1,0, 1,0,2, 1,0,2, 1,0,2, 2,0,1, 2,0,1, 2,0,1, 2,2,2, 2,0,1};
    const float vertices[]{-1,-1, 1,-1, 0,1};
    std::filesystem::create_directories("gpu-case/Mods");
    std::ofstream input("gpu-case/Mods/source.ini");
    if (retain) input << R"([ResourceSource]
[ResourceTarget]
type=RWTexture2D
width=1
height=1
[CustomShaderCapture]
ResourceSource=ref ps-t0
ResourceTarget=copy_desc ResourceSource
cs-t40=ref ResourceSource
)";
    input.close();
    std::ofstream("gpu-case/Mods/m.ib", std::ios::binary).write(reinterpret_cast<const char*>(indices+3),6);
    std::ofstream("gpu-case/Mods/m.vb", std::ios::binary).write(reinterpret_cast<const char*>(vertices),sizeof(vertices));
    const u32 faces[]{1,2,3, 4,5,6, 7,8,9};
    float records[30]{};
    records[10]=11;records[20]=22;records[29]=99;
    const float factor=1;
    std::ofstream("gpu-case/Mods/field.bin",std::ios::binary).write(reinterpret_cast<const char*>(&factor),4)
        .seekp(524288-4).write(reinterpret_cast<const char*>(&factor),4);
    std::ofstream("gpu-case/Mods/faces.bin",std::ios::binary).write(reinterpret_cast<const char*>(faces),sizeof(faces));
    std::ofstream("gpu-case/Mods/records.bin",std::ios::binary).write(reinterpret_cast<const char*>(records),sizeof(records));
    std::ofstream("gpu-case/Mods/mod.ini") << std::hex << std::setfill('0')
        << "[TextureOverrideReplace]\nhash=" << std::setw(8) << ef::crc32c(indices,6)
        << "\nmatch_first_index=0\nif first_instance==0 && draw_type==4 && source_draw_type==6\n$startFrame=frame_number\nendif\n"
        << "if ib->Format==DXGI_FORMAT_R16_UINT && ib->Stride==2\nhandling=skip\nib=ResourceIB\nvb0=ResourceVB\n"
        << "if first_instance==0 || frame_number==$startFrame+1\ndrawindexed=auto\nendif\nendif\n"
        << "[ResourceIB]\nfilename=m.ib\nformat=R16_UINT\n"
        << "[ResourceVB]\nfilename=m.vb\nstride=8\n"
        << "[TextureOverrideSkip]\nhash=" << std::setw(8) << ef::crc32c(indices+3,6) << "\nhandling=skip\n"
        << "[TextureOverrideMissing]\nhash=" << std::setw(8) << ef::crc32c(indices+6,6)
        << "\nhandling=skip\nib=ResourceMissing\ndrawindexed=3,0,0\n"
        << "[TextureOverrideScript]\nhash="<<std::setw(8)<<ef::crc32c(indices+12,6)
        << "\nmatch_index_count=3\nmatch_first_index=12\nif DRAW_TYPE == 4 && rt_width == 32 && rt_height == 32 && o0->Format == DXGI_FORMAT_R8G8B8A8_UNORM && o1 !== null && o2 === null && od === null\nrun=CommandListTriangle\nendif\n"
        << "[CommandListTriangle]\nhandling=skip\nrun=CustomShaderPacked\n"
        << "store=$second,ResourceRecords,10\nstore=$third,ResourceRecords,20\nstore=$tail,ResourceRecords,29\n"
        << "run=CommandList\\Pose\\CheckPose\nif $second == 16 && $third == 30 && $tail == 99 && $\\Pose\\validPose\n"
        << "run=CustomShaderPosition\nrun=CustomShaderPosition\nib=ResourceIB\nvb0=ref ResourceOutput\ndrawindexed=3,0,0\n"
        << "clear=ResourceField\nrun=CustomShaderPosition\ndrawindexed=3,0,0\nendif\n"
        << "[ResourceField]\ntype=StructuredBuffer\nstride=4\nfilename=field.bin\n"
        << "[ResourceFaces]\ntype=StructuredBuffer\nfilename=faces.bin\nstride=12\n"
        << "[ResourceRecords]\ntype=RWStructuredBuffer\nfilename=records.bin\nstride=40\n"
        << "[CustomShaderPacked]\ncs=packed.hlsl\ncs-t1=ref ResourceFaces\ncs-u5=ref ResourceRecords\ndispatch=3,1,1\n"
        << "[ResourceOutput]\ntype=RWStructuredBuffer\nstride=8\narray=3\n"
        << "[CustomShaderPosition]\ncs=triangle.hlsl\ncs-u0=ref ResourceOutput\ncs-t0=ref ResourceVB\ncs-t2=ref ResourceField\ncs-cb0=ref ResourceField\nx0=1\ndispatch=3,1,1\n"
        << "[TextureOverrideConfig]\nhash="<<std::setw(8)<<ef::crc32c(indices+15,6)
        << "\nmatch_index_count=3\nif vs->cb_size(0)==1 && vs-cb0->Size==16\n"
        << "handling=skip\nps-cb0=copy vs-cb0\nvs-cb0=copy ResourceZero\ndrawindexed=3,15,0\nendif\n"
        << "[ResourceZero]\ntype=RWBuffer\nformat=R32G32B32A32_FLOAT\narray=1\n"
        << "[TextureOverrideTexture]\nhash="<<std::setw(8)<<ef::crc32c(indices+21,6)
        << "\nmatch_index_count=3\nhandling=skip\nResourceMask=copy_desc ResourceLarge\nx0=0.502\nrun=CustomShaderMask\n"
        << "ResourceSrgb=ref ResourceMask\nps-t0=ref ResourceSrgb\ndrawindexed=3,21,0\n"
        << "x0=1\nrun=CustomShaderMask\n"
        << "[TextureOverrideReference]\nhash="<<std::setw(8)<<ef::crc32c(indices+33,6)
        << "\nmatch_index_count=3\nmatch_first_index=33\nps-t[first_instance]=ref ps-t[1-first_instance]\n"
        << "[TextureOverrideRebindVertex]\nhash="<<std::setw(8)<<ef::crc32c(indices+36,6)
        << "\nmatch_index_count=3\nmatch_first_index=36\nvb2=vb0\n"
        << "[TextureOverrideGameTexture]\nhash="<<std::setw(8)<<ef::crc32c(indices+42,6)
        << "\nmatch_index_count=3\nmatch_first_index=42\nhandling=skip\nrun=CustomShaderReadImage\n"
        << "store=$colour,ResourceColour,0\nif $colour==1\nib=ResourceIB\nvb0=ResourceVB\nvb2=ResourceVB\ndrawindexed=auto\nendif\n"
        << "[TextureOverrideReusedUpload]\nhash="<<std::setw(8)<<ef::crc32c(indices+45,6)
        << "\nmatch_index_count=3\nmatch_first_index=45\nhandling=skip\nrun=CustomShaderReadImage\n"
        << "store=$colour,ResourceColour,0\nif $colour==1\nib=ResourceIB\nvb0=ResourceVB\nvb2=ResourceVB\ndrawindexed=auto\nendif\n"
        << "[ResourceColour]\ntype=RWStructuredBuffer\nstride=4\narray=1\n"
        << "[CustomShaderReadImage]\ncs=colour.hlsl\ncs-t0=ref ps-t0\ncs-t1=ref ps-t1\ncs-u0=ResourceColour\ndispatch=1,1,1\n"
        << "[ResourceLarge]\ntype=Texture2D\nwidth=128\nheight=128\n"
        << "[ResourceSrgb]\ntype=Texture2D\nformat=R8G8B8A8_UNORM_SRGB\n"
        << "[ResourceMask]\ntype=RWTexture2D\nformat=R8G8B8A8_UNORM\nwidth=1\nheight=1\n"
        << "[CustomShaderMask]\ncs=mask.hlsl\ncs-u0=ResourceMask\ndispatch=1,1,1\n";
    // Repeating a read can reuse the dispatch. After clearing the input
    // the same descriptor handle and initial UAV must yield a new result.
    std::ofstream("gpu-case/Mods/pose.ini") << R"(namespace=Pose
[ResourceBones]
type=RWStructuredBuffer
stride=16
array=100992
[ResourceAnswer]
type=RWStructuredBuffer
stride=4
array=1
[ResourceGroups]
type=Buffer
format=R32_UINT
data=0 1 1 1
[CustomShaderInit]
cs=../Core/EFMI/Shaders/MergedSkeleton_BoneDataInitializer.hlsl
cs-u0=ref ResourceBones
dispatch=1,1,1
cs-u0=null
[CustomShaderRead]
cs=pose.hlsl
cs-t0=ref ResourceBones
cs-u0=ref ResourceAnswer
dispatchindirect=ResourceGroups,4
cs-u0=null
cs-t0=null
[CommandListCheckPose]
run=CustomShaderInit
run=CustomShaderRead
store=$first,ResourceAnswer,0
clear=ResourceAnswer
run=CustomShaderRead
store=$second,ResourceAnswer,0
clear=ResourceBones
clear=ResourceAnswer
run=CustomShaderRead
store=$last,ResourceAnswer,0
$validPose=$first==1 && $second==1 && $last==0
)";
    std::ofstream("gpu-case/Mods/pose.hlsl") << R"(
        StructuredBuffer<float4> inputPose : register(t0);
        RWStructuredBuffer<float> answer : register(u0);
        [numthreads(1,1,1)] void main() {
            uint count,stride;
            inputPose.GetDimensions(count,stride);
            answer[0]=(count==100992 && inputPose[100991].x==0)?inputPose[189].x:-1;
        }
    )";
    std::ofstream("gpu-case/Mods/colour.hlsl") << R"(
        Texture2D<float4> a : register(t0);
        Texture2D<float4> b : register(t1);
        RWStructuredBuffer<float> result : register(u0);
        [numthreads(1,1,1)] void main() {
            float4 p=a.Load(int3(0,0,0)), q=b.Load(int3(0,0,0));
            result[0]=(p.r==1 && p.g>.24 && p.g<.26 && p.a==1 && q.r==0 && q.g==p.g)?1:0;
        }
    )";
    std::ofstream("gpu-case/Mods/packed.hlsl") << R"(
        struct Vertex { float3 position; uint rest[7]; };
        StructuredBuffer<uint3> Faces : register(t1);
        RWStructuredBuffer<Vertex> Vertices : register(u5);
        [numthreads(1,1,1)] void main(uint i:SV_DispatchThreadID) {
            uint n,s,m,t;
            Vertices.GetDimensions(n,s);
            Faces.GetDimensions(m,t);
            if (m==3 && n==3 && i<n) Vertices[i].position.x+=Faces[i].y;
        }
    )";
    std::ofstream("gpu-case/Mods/mask.hlsl") <<
        "Texture1D<float4> IniParams : register(t120);\n"
        "RWTexture2D<float4> outputMask : register(u0);\n"
        "[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) { uint w,h; outputMask.GetDimensions(w,h);"
        "outputMask[id.xy] = float4(w==1 && h==1 ? IniParams[0].x : 1,1,0,1); }\n";
    std::ofstream("gpu-case/Mods/triangle.hlsl") << R"(
        Texture1D<float4> Controls : register(t120);
        RWStructuredBuffer<float2> Out : register(u0);
        StructuredBuffer<float2> Base : register(t0);
        StructuredBuffer<float> Field : register(t2);
        cbuffer Config : register(b0) { float4 Scale; }
        [numthreads(1,1,1)]
        void main(uint3 id:SV_DispatchThreadID) {Out[id.x]=Base[id.x]*Controls[0].x*Field[131071]*Scale.x;}
    )";
    std::ofstream("gpu-case/Mods/fx.vkini") << std::hex << std::setfill('0')
        << "[TextureOverrideFX]\nhash="<<std::setw(8)<<ef::crc32c(indices+27,6)
        << "\nmatch_index_count=3\nmatch_first_index=27\nhandling=skip\nx172=1-first_instance\nps-t60=ResourceMask\ndrawindexed=3,27,0\n"
        << R"([ResourceMask]
type=RWTexture2D
format=R8G8B8A8_UNORM
width=1
height=1
[ShaderRegexFX]
shader_model = ps_5_0
temps = zero row addr param flag yes end kill
[ShaderRegexFX.Pattern]
dcl_output o1\.xyzw\ndcl_temps 1\n\z
[ShaderRegexFX.SpirvPatternA]
^@zz_globals$
[ShaderRegexFX.SpirvPatternA.Replace]
${zero} = OpConstant %zz_int 0\n
${row} = OpConstant %zz_int 172\n
%efzero = OpConstant %zz_float 0\n
@zz_globals
[ShaderRegexFX.SpirvPatternB]
^@zz_entry$
[ShaderRegexFX.SpirvPatternB.Replace]
${addr} = OpAccessChain %zz_ptr_Uniform_v4float %IniParams ${zero} ${row}\n
${param} = OpLoad %zz_v4float ${addr}\n
${flag} = OpCompositeExtract %zz_float ${param} 0\n
${yes} = OpFOrdGreaterThan %zz_bool ${flag} %efzero\n
OpSelectionMerge ${end} None\n
OpBranchConditional ${yes} ${kill} ${end}\n
${kill} = OpLabel\n
OpKill\n
${end} = OpLabel\n
@zz_entry
)";
    GlowFixture glow;
    glow.write(ef::crc32c(indices+9,6),retain);
    MeshMaskFixture::write(ef::crc32c(indices+30,6),ef::crc32c(indices+9,6));
    custom_graphics_fixture(ef::crc32c(indices+30,6));
    mask_fixture::write("gpu-case/Mods",ef::crc32c(indices+30,6));
    fade_fixture::write("gpu-case/Mods",ef::crc32c(indices+30,6));
    BlendFixture::write(ef::crc32c(indices+30,6));
    vertex_draw_fixture(ef::crc32c(vertices,sizeof(vertices)));
    private_fixture::sources("gpu-case/Mods",!retain);
    CHECK(ef::vk::start_runtime(GetModuleHandleW(L"vulkan-1.dll"),"gpu-case"));
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=VK_API_VERSION_1_2;
    ii.pApplicationInfo=&app;
    VkInstance instance;
    VK(vkCreateInstance(&ii,nullptr,&instance));
    u32 n = 0;
    VK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
    std::vector<VkPhysicalDevice> devices(n);
    VK(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
    VkPhysicalDevice physical{};
    for (auto candidate : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(candidate,&p);
        if (p.vendorID == 0x10de && p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            std::cout << p.deviceName << "\n";
            physical = candidate;
            break;
        }
    }
    CHECK(physical);
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,families.data());
    u32 family=0;
    while (family<n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    CHECK(family<n);
    float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex=family; qi.queueCount=1; qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkPhysicalDeviceFeatures features{};
    features.multiDrawIndirect=VK_TRUE;
    features.independentBlend=VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    v12.drawIndirectCount=VK_TRUE;
    di.pNext=&v12;
    di.pEnabledFeatures=&features;
    const char *bindExtension=VK_KHR_BIND_MEMORY_2_EXTENSION_NAME;
    di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&bindExtension;
    di.queueCreateInfoCount=1; di.pQueueCreateInfos=&qi;
    VkDevice d;
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(vkGetInstanceProcAddr(instance,"vkCreateDevice"));
    VK(create(physical,&di,nullptr,&d));
    CHECK(ef::vk::rt->graphicsCache.handle);
    const auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(vkGetInstanceProcAddr(instance,"vkGetDeviceProcAddr"));
#define API(name) const auto name = reinterpret_cast<PFN_vk##name>(get(d,"vk" #name)); CHECK(name)
    API(CreateImage); API(CreateImageView); API(DestroyImage); API(DestroyImageView);
    API(CmdCopyBufferToImage);
    API(CmdCopyBuffer); API(CmdUpdateBuffer); API(CmdFillBuffer);
    API(CreateBuffer); API(BindBufferMemory2KHR); API(MapMemory); API(UnmapMemory); API(DestroyBuffer);
    API(CreateGraphicsPipelines); API(BeginCommandBuffer); API(CmdBindVertexBuffers); API(CmdBindIndexBuffer);
    API(CmdBindPipeline); API(CmdDrawIndexed); API(CmdDrawIndexedIndirect); API(CmdSetViewport); API(CmdDraw);
    API(CmdDrawIndirect);
    API(DestroyDevice); API(AllocateCommandBuffers); API(DestroyCommandPool);
    API(QueueSubmit);
    API(CreateDescriptorSetLayout); API(AllocateDescriptorSets); API(UpdateDescriptorSets); API(CmdBindDescriptorSets);
    API(CreateDescriptorUpdateTemplate); API(UpdateDescriptorSetWithTemplate); API(DestroyDescriptorUpdateTemplate);
    API(CreatePipelineLayout); API(DestroyPipelineLayout); API(DestroyPipeline); API(DestroyShaderModule);
    API(CreateRenderPass); API(CreateFramebuffer); API(CmdBeginRenderPass); API(DestroyRenderPass); API(DestroyFramebuffer);
    API(DestroyDescriptorPool); API(DestroyDescriptorSetLayout);
    VkQueue queue;
    vkGetDeviceQueue(d,family,0,&queue);
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.queueFamilyIndex=family;
    VkCommandPool pool;
    VK(vkCreateCommandPool(d,&poolInfo,nullptr,&pool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandBufferCount=1; ca.commandPool=pool;
    VkCommandBuffer cmd;
    VK(AllocateCommandBuffers(d,&ca,&cmd));
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.usage=VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.size=528;
    VkBuffer b;
    VK(CreateBuffer(d,&bi,nullptr,&b));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(d,b,&requirements);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(physical,&mem);
    VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ma.allocationSize=requirements.size;
    const auto flags=VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    for (; ma.memoryTypeIndex<mem.memoryTypeCount; ++ma.memoryTypeIndex)
        if ((requirements.memoryTypeBits&(1u<<ma.memoryTypeIndex)) && (mem.memoryTypes[ma.memoryTypeIndex].propertyFlags&flags)==flags) break;
    CHECK(ma.memoryTypeIndex<mem.memoryTypeCount);
    VkDeviceMemory memory;
    VK(vkAllocateMemory(d,&ma,nullptr,&memory));
    VkBindBufferMemoryInfo binding{VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO};
    binding.buffer=b;binding.memory=memory;
    VK(BindBufferMemory2KHR(d,1,&binding));
    void *dst;
    VK(MapMemory(d,memory,0,bi.size,0,&dst));
    memcpy(dst,indices,sizeof(indices));
    memcpy(static_cast<char*>(dst)+sizeof(indices),vertices,sizeof(vertices));
    memset(static_cast<char*>(dst)+sizeof(indices)+sizeof(vertices),0,sizeof(vertices));
    *reinterpret_cast<float*>(static_cast<char*>(dst)+256)=0;
    *reinterpret_cast<u32*>(static_cast<char*>(dst)+320)=0xff8040ff;
    *reinterpret_cast<float*>(static_cast<char*>(dst)+512)=1;
    *reinterpret_cast<float*>(static_cast<char*>(dst)+516)=2;
    *reinterpret_cast<float*>(static_cast<char*>(dst)+520)=2;
    VkBuffer deviceIB;
    VkDeviceMemory indexMemory;
    bi.size=1024;
    bi.usage=VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|
             VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VK(CreateBuffer(d,&bi,nullptr,&deviceIB));
    vkGetBufferMemoryRequirements(d,deviceIB,&requirements);
    ma.allocationSize=requirements.size;
    for(ma.memoryTypeIndex=0;ma.memoryTypeIndex<mem.memoryTypeCount;++ma.memoryTypeIndex)
        if (requirements.memoryTypeBits&(1u<<ma.memoryTypeIndex)) break;
    VK(vkAllocateMemory(d,&ma,nullptr,&indexMemory));
    binding.buffer=deviceIB;binding.memory=indexMemory;
    VK(BindBufferMemory2KHR(d,1,&binding));
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType=VK_IMAGE_TYPE_2D;imageInfo.extent={1,1,1};imageInfo.arrayLayers=imageInfo.mipLevels=1;
    imageInfo.format=VK_FORMAT_R8G8B8A8_UNORM;imageInfo.samples=VK_SAMPLE_COUNT_1_BIT;
    imageInfo.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage original;
    VK(CreateImage(d,&imageInfo,nullptr,&original));
    vkGetImageMemoryRequirements(d,original,&requirements);
    ma.allocationSize=requirements.size;
    for(ma.memoryTypeIndex=0;ma.memoryTypeIndex<mem.memoryTypeCount;++ma.memoryTypeIndex)
        if(requirements.memoryTypeBits&(1u<<ma.memoryTypeIndex)) break;
    VkDeviceMemory pixels;
    VK(vkAllocateMemory(d,&ma,nullptr,&pixels));
    VK(vkBindImageMemory(d,original,pixels,0));
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image=original;viewInfo.viewType=VK_IMAGE_VIEW_TYPE_2D;viewInfo.format=imageInfo.format;
    viewInfo.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageView originalView;
    VK(CreateImageView(d,&viewInfo,nullptr,&originalView));
    VkImageView blackView;
    viewInfo.components.r=VK_COMPONENT_SWIZZLE_ZERO;
    VK(CreateImageView(d,&viewInfo,nullptr,&blackView));
    viewInfo.components.r=VK_COMPONENT_SWIZZLE_IDENTITY;
    VkDescriptorSetLayoutBinding ub[]={{4,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT},
        {6,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {7,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {5,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT},
        {8,VK_DESCRIPTOR_TYPE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT}};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount=5; dl.pBindings=ub;
    VkDescriptorSetLayout sl;
    VK(CreateDescriptorSetLayout(d,&dl,nullptr,&sl));
    VkDescriptorPoolSize poolSize[]={{ub[0].descriptorType,3},{ub[1].descriptorType,6},{ub[3].descriptorType,3},{ub[4].descriptorType,3}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets=3; dp.poolSizeCount=4; dp.pPoolSizes=poolSize;
    VkDescriptorPool descriptors;
    VK(vkCreateDescriptorPool(d,&dp,nullptr,&descriptors));
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorSetLayout layouts[]{sl,sl,sl};
    alloc.descriptorPool=descriptors;alloc.descriptorSetCount=3;alloc.pSetLayouts=layouts;
    VkDescriptorSet sets[3];
    VK(AllocateDescriptorSets(d,&alloc,sets));
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkDescriptorImageInfo sampler{};
    VK(vkCreateSampler(d,&samplerInfo,nullptr,&sampler.sampler));
    VkWriteDescriptorSet samplerWrite{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    samplerWrite.dstBinding=8;samplerWrite.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;
    samplerWrite.descriptorCount=1;samplerWrite.pImageInfo=&sampler;
    for (auto set:sets) {samplerWrite.dstSet=set;UpdateDescriptorSets(d,1,&samplerWrite,0,nullptr);}
    VkDescriptorBufferInfo cbInfo{b,0,16};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstBinding=4;write.descriptorCount=1;write.descriptorType=ub[0].descriptorType;write.pBufferInfo=&cbInfo;
    for (auto set:sets) {
        cbInfo.buffer=set==sets[0]?deviceIB:b;
        write.dstSet=set;
        UpdateDescriptorSets(d,1,&write,0,nullptr);
    }
    cbInfo={deviceIB,0,272};
    write.dstBinding=5;write.descriptorType=ub[3].descriptorType;
    for (auto set:sets) {
        write.dstSet=set;
        UpdateDescriptorSets(d,1,&write,0,nullptr);
    }
    // Both sampled images are singletons. All three update paths must
    // advance to binding 7 for the second image seen through ps-t1.
    VkDescriptorImageInfo images[]={{nullptr,originalView,VK_IMAGE_LAYOUT_GENERAL},{nullptr,blackView,VK_IMAGE_LAYOUT_GENERAL}};
    write.dstSet=sets[0];write.dstBinding=6;write.descriptorType=ub[1].descriptorType;
    write.descriptorCount=2;write.pImageInfo=images;
    UpdateDescriptorSets(d,1,&write,0,nullptr);
    VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
    copy.srcSet=sets[0];copy.dstSet=sets[1];copy.srcBinding=copy.dstBinding=6;copy.descriptorCount=2;
    UpdateDescriptorSets(d,0,nullptr,1,&copy);
    VkDescriptorUpdateTemplateEntry entry{6,0,2,ub[1].descriptorType,0,sizeof(images[0])};
    VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    ti.descriptorUpdateEntryCount=1;ti.pDescriptorUpdateEntries=&entry;ti.descriptorSetLayout=sl;
    VkDescriptorUpdateTemplate pattern;
    VK(CreateDescriptorUpdateTemplate(d,&ti,nullptr,&pattern));
    UpdateDescriptorSetWithTemplate(d,sets[2],pattern,images);
    DestroyDescriptorUpdateTemplate(d,pattern,nullptr);
    VkImage targets[2]{};
    VkDeviceMemory storage[2]{};
    VkImageView views[2]{};
    VkAttachmentDescription attachments[2]{};
    VkAttachmentReference refs[2]{};
    imageInfo.extent={32,32,1};
    imageInfo.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for (u32 i=0;i<2;++i) {
        VK(CreateImage(d,&imageInfo,nullptr,&targets[i]));
        vkGetImageMemoryRequirements(d,targets[i],&requirements);
        ma.allocationSize=requirements.size;
        for(ma.memoryTypeIndex=0;ma.memoryTypeIndex<mem.memoryTypeCount;++ma.memoryTypeIndex)
            if(requirements.memoryTypeBits&(1u<<ma.memoryTypeIndex)) break;
        VK(vkAllocateMemory(d,&ma,nullptr,&storage[i]));
        VK(vkBindImageMemory(d,targets[i],storage[i],0));
        viewInfo.image=targets[i];
        VK(CreateImageView(d,&viewInfo,nullptr,&views[i]));
        refs[i]={i,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        attachments[i].format=imageInfo.format;
        attachments[i].samples=VK_SAMPLE_COUNT_1_BIT;
        attachments[i].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[i].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        attachments[i].finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    VkSubpassDescription subpass{};
    subpass.colorAttachmentCount=2;subpass.pColorAttachments=refs;
    VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ri.subpassCount=1; ri.pSubpasses=&subpass;
    ri.attachmentCount=2; ri.pAttachments=attachments;
    VkRenderPass pass;
    VK(CreateRenderPass(d,&ri,nullptr,&pass));
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass=pass; fi.width=32; fi.height=32; fi.layers=1;
    fi.attachmentCount=2;fi.pAttachments=views;
    VkFramebuffer fb;
    VK(CreateFramebuffer(d,&fi,nullptr,&fb));
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout;
    li.setLayoutCount=1;li.pSetLayouts=&sl;
    VK(CreatePipelineLayout(d,&li,nullptr,&layout));
    VkPipelineShaderStageCreateInfo stages[]={
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,shader(d,"triangle.vert.spv"),"main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,shader(d,"triangle.frag.spv"),"main"}
    };
    CHECK(stages[0].module && stages[1].module);
    VkVertexInputBindingDescription vb[]={{0,8,VK_VERTEX_INPUT_RATE_VERTEX},{2,8,VK_VERTEX_INPUT_RATE_VERTEX}};
    // Two attributes point into one game stream. After the Mod clears
    // its replacement both reads must see the degenerate triangle.
    VkVertexInputAttributeDescription attr[]={{0,0,VK_FORMAT_R32G32_SFLOAT,0},{1,2,VK_FORMAT_R32G32_SFLOAT,0}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount=2; vi.pVertexBindingDescriptions=vb;
    vi.vertexAttributeDescriptionCount=2; vi.pVertexAttributeDescriptions=attr;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0,0,32,32,0,1};
    VkRect2D scissor{{0,0},{32,32}};
    VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vs.viewportCount=1; vs.pViewports=&viewport; vs.scissorCount=1; vs.pScissors=&scissor;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend[2]{};
    blend[0].colorWriteMask=blend[1].colorWriteMask=15;
    cb.attachmentCount=2;cb.pAttachments=blend;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pi.stageCount=2; pi.pStages=stages; pi.pVertexInputState=&vi; pi.pInputAssemblyState=&ia;
    pi.pViewportState=&vs; pi.pRasterizationState=&rs; pi.pMultisampleState=&ms;
    pi.pColorBlendState=&cb; pi.layout=layout; pi.renderPass=pass;
    VkPipeline pipeline;
    VK(CreateGraphicsPipelines(d,nullptr,1,&pi,nullptr,&pipeline));
    const auto &metrics=ef::vk::rt->metrics;
    CHECK(metrics.deferred==1 && !metrics.builtVariants && !metrics.patched);
    ViewportFixture orientation;
    CHECK(orientation.create(d,CreateGraphicsPipelines,pi));
    DestroyShaderModule(d,stages[1].module,nullptr);
    stages[1].module=shader(d,camera_fixture::assemble());
    CHECK(stages[1].module);
    VkPipeline camera;
    VkPipelineCacheCreateInfo cacheInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache gameCache{};
    VK(vkCreatePipelineCache(d,&cacheInfo,nullptr,&gameCache));
    const auto beforeCache=metrics.currentPipelines;
    VK(CreateGraphicsPipelines(d,gameCache,1,&pi,nullptr,&camera));
    CHECK(metrics.currentPipelines.gameCache==beforeCache.gameCache+1);
    CHECK(metrics.deferred==4 && !metrics.builtVariants && !metrics.patched);
    auto screenStage=shader(d,camera_fixture::assemble(camera_fixture::screen_fixture()));
    CHECK(screenStage && metrics.screenFade==1);
    auto screenInfo=pi;
    VkPipelineShaderStageCreateInfo screenStages[]{stages[0],stages[1]};
    screenStages[1].module=screenStage;screenInfo.pStages=screenStages;
    VkPipeline visibleCamera{};
    VK(CreateGraphicsPipelines(d,gameCache,1,&screenInfo,nullptr,&visibleCamera));
    CHECK(metrics.currentPipelines.gameCache==beforeCache.gameCache+1);
    CHECK(metrics.currentPipelines.editedPrivate==beforeCache.editedPrivate+1);
    vkDestroyPipelineCache(d,gameCache,nullptr);
    ef::vk::rt->graphicsCache.checkpoint(d,ef::vk::rt->log,GetTickCount64());
    CHECK(ef::vk::rt->graphicsCache.pending);
    DestroyShaderModule(d,screenStage,nullptr);
    TexelFixture texels;
    CHECK(!texels.create(d,mem,pi));
    DepthFixture depth;
    std::string clipError;
    auto clip=shader(d,ef::compile_hlsl("void main(float4 p:SV_Position){if (p.y<16) discard;}",
        VK_SHADER_STAGE_FRAGMENT_BIT,clipError,false));
    auto fadeShader=shader(d,camera_fixture::depth_only());
    CHECK(clip && fadeShader && depth.create(d,mem,pi,clip,fadeShader));
    auto colourPS=shader(d,"triangle.frag.spv");
    CHECK(colourPS && depth.mesh.create(d,pi,colourPS,depth.pass));
    DestroyShaderModule(d,colourPS,nullptr);
    DestroyShaderModule(d,fadeShader,nullptr);
    DestroyShaderModule(d,clip,nullptr);
    // Only the original pipeline survives. A later Mod draw must use
    // private copies, even after the game releases its shader modules.
    for (auto &stage:stages) {
        DestroyShaderModule(d,stage.module,nullptr);
        stage={};
    }
    viewport.width=0;
    vb[0].stride=0;
    attr[0].location=7;
    blend[0].colorWriteMask=0;
    VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    constexpr u32 queries=25,fadeQuery=queries+5,meshQuery=fadeQuery+4,topQuery=meshQuery+1;
    constexpr u32 refQuery=topQuery+ViewportFixture::queries,vertexQuery=refQuery+2,poseQuery=vertexQuery+6;
    constexpr u32 depthQuery=poseQuery+4,maskQuery=depthQuery+5,visibleQuery=maskQuery+3;
    constexpr u32 meshUVQuery=visibleQuery+2,mixedQuery=meshUVQuery+4,typedQuery=mixedQuery+1;
    constexpr u32 shadowQuery=typedQuery+5,totalQueries=shadowQuery+4;
    qpi.queryType=VK_QUERY_TYPE_OCCLUSION;qpi.queryCount=totalQueries;
    VkQueryPool qp;
    VK(vkCreateQueryPool(d,&qpi,nullptr,&qp));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(BeginCommandBuffer(cmd,&begin));
    vkCmdResetQueryPool(cmd,qp,0,totalQueries);
    texels.upload(cmd);
    inline_fixture::record(cmd,b,deviceIB,indices,dst,CmdFillBuffer,CmdCopyBuffer,CmdUpdateBuffer);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image=original;barrier.subresourceRange=viewInfo.subresourceRange;
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.newLayout=VK_IMAGE_LAYOUT_GENERAL;barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy upload{};
    upload.bufferOffset=320;upload.imageExtent={1,1,1};
    upload.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    CmdCopyBufferToImage(cmd,b,original,barrier.newLayout,1,&upload);
    barrier.oldLayout=barrier.newLayout;barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass=pass; rbi.framebuffer=fb; rbi.renderArea=scissor;
    CmdBeginRenderPass(cmd,&rbi,VK_SUBPASS_CONTENTS_INLINE);
    CHECK(!texels.draw(cmd,qp,typedQuery));
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    u32 dynamic=512;
    CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,sets,1,&dynamic);
    CHECK(inline_fixture::check(cmd,deviceIB,dynamic));
    CHECK(inline_fixture::references(cmd,deviceIB));
    VkDeviceSize offset=sizeof(indices);
    CmdBindVertexBuffers(cmd,0,1,&b,&offset);
    CmdBindVertexBuffers(cmd,2,1,&b,&offset);
    CmdBindIndexBuffer(cmd,deviceIB,0,VK_INDEX_TYPE_UINT16);
    vkCmdBeginQuery(cmd,qp,mixedQuery,0);
    CmdDrawIndexedIndirect(cmd,deviceIB,384,2,24);
    vkCmdEndQuery(cmd,qp,mixedQuery);
    for (u32 i=0;i<queries-2;++i) {
        if (i==2) CmdBindIndexBuffer(cmd,b,0,VK_INDEX_TYPE_UINT16);
        if (i==12) {
            VkDeviceSize empty=sizeof(indices)+sizeof(vertices);
            CmdBindVertexBuffers(cmd,2,1,&b,&empty);
        }
        if (i==14 || i==15) CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[i-13],1,&dynamic);
        if (i==19 || i==20) {
            dynamic=i==19?256:512;
            CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&sets[2],1,&dynamic);
        }
        // Change a byte outside the EFMI matching prefix. Restore it
        // before the driver's transfer, after the script's attempted read.
        if (i==22) static_cast<unsigned char*>(dst)[323]=0;
        const auto first=i<14?i*3:(i==16 || i==17)?27u:i>=21?42u+3*(i-21):33u;
        vkCmdBeginQuery(cmd,qp,i,0);
        if (i<2) CmdDrawIndexedIndirect(cmd,deviceIB,24+i*sizeof(VkDrawIndexedIndirectCommand),1,0);
        else CmdDrawIndexed(cmd,3,1,first,0,i>=17?1:0);
        vkCmdEndQuery(cmd,qp,i);
        if (i==22) static_cast<unsigned char*>(dst)[323]=255;
    }
    vkCmdEndRenderPass(cmd);
    VK(vkEndCommandBuffer(cmd));
    memset(static_cast<char*>(dst)+288,0,8);
    const VkDrawIndexedIndirectCommand tail{3,1,3,0,0};
    std::memcpy(static_cast<char*>(dst)+352,&tail,sizeof(tail));
    // Reload after recording but before queue submission. An unchanged
    // ruleset shares the pipeline. A changed one must leave this recording
    // valid even though the original shader handles were destroyed earlier.
    auto &savedLayout=ef::vk::rt->pipelines.at(pipeline);
    auto oldPipeline=savedLayout.script.get(false,false);
    std::weak_ptr oldOwner=savedLayout.scriptOwners[0];
    CHECK(oldPipeline && !oldOwner.expired());
    auto &meshFiles=ef::vk::rt->uploads;
    CHECK(meshFiles.uploaded>0);
    meshFiles.reload(ef::vk::rt->frame);
    ef::vk::reload_graphics(false);
    CHECK(savedLayout.script.get(false,false)==oldPipeline);
    ef::vk::reload_graphics(true);
    CHECK(!oldOwner.expired() && !savedLayout.script.get(false,false));
    auto rebuilt=ef::vk::effect_pipeline(savedLayout,savedLayout.script,false,false);
    CHECK(rebuilt && rebuilt!=oldPipeline);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1; submit.pCommandBuffers=&cmd;
    VkSemaphoreCreateInfo semInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore ready;
    VK(vkCreateSemaphore(d,&semInfo,nullptr,&ready));
    submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&ready;
    VK(QueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    // Recording another fill without submitting it must leave the
    // previous upload visible to both draws in the next command buffer.
    VkCommandBuffer discarded;
    VK(AllocateCommandBuffers(d,&ca,&discarded));
    VK(BeginCommandBuffer(discarded,&begin));
    CmdFillBuffer(discarded,deviceIB,0,VK_WHOLE_SIZE,0x10001);
    VK(vkEndCommandBuffer(discarded));
    // Record both passes of a second frame before the first presentation.
    // They must both see the incremented frame number exactly once.
    std::filesystem::create_directories("gpu-case/hunting");
    std::ofstream("gpu-case/hunting/efmr-hunting.ini")<<"[hunting]\nenabled=1\n";
    std::ofstream diagnostics("gpu-case/hunting/frame.log");
    auto &hunt=ef::vk::rt->hunting;
    hunt.configure("gpu-case/hunting",diagnostics);
    VK(AllocateCommandBuffers(d,&ca,&cmd));
    VK(BeginCommandBuffer(cmd,&begin));
    VkDrawIndirectCommand viaBuffer{3,1,0,32};
    CmdUpdateBuffer(cmd,deviceIB,128,sizeof(viaBuffer),&viaBuffer);
    VkMemoryBarrier drawReady{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    drawReady.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;drawReady.dstAccessMask=VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0,1,&drawReady,0,nullptr,0,nullptr);
    CmdBeginRenderPass(cmd,&rbi,VK_SUBPASS_CONTENTS_INLINE);
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,sets,1,&dynamic);
    CmdBindVertexBuffers(cmd,0,1,&b,&offset);
    CmdBindVertexBuffers(cmd,2,1,&b,&offset);
    CmdBindIndexBuffer(cmd,deviceIB,12,VK_INDEX_TYPE_UINT16);
    for (u32 i=queries-2;i<queries;++i) {
        vkCmdBeginQuery(cmd,qp,i,0);
        CmdDrawIndexed(cmd,3,1,0,0,i-(queries-2)+1);
        vkCmdEndQuery(cmd,qp,i);
    }
    // The preceding script advances the frame and samples window focus.
    // Start the isolated capture after that boundary.
    hunt.advance(1,diagnostics,true,true,false);
    CmdBindIndexBuffer(cmd,b,0,VK_INDEX_TYPE_UINT16);
    // Keep the UV stream distinct from the position aliases in slots 0 and 2.
    const VkDeviceSize coordsOffset=offset+sizeof(vertices);
    CmdBindVertexBuffers(cmd,1,1,&b,&coordsOffset);
    depth.mesh.draw(cmd,qp,meshUVQuery,false);
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,camera);
    for (u32 i=0;i<4;++i) {
        vkCmdBeginQuery(cmd,qp,fadeQuery+i,0);
        CmdDrawIndexed(cmd,3,1,9,0,20+i);
        vkCmdEndQuery(cmd,qp,fadeQuery+i);
    }
    // First bypass all script dispatch, then verify that the separate
    // material cutout still works on a derived pipeline.
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,visibleCamera);
    vkCmdBeginQuery(cmd,qp,visibleQuery,0);
    ef::vk::api.CmdDrawIndexed(cmd,3,1,3,0,0);
    vkCmdEndQuery(cmd,qp,visibleQuery);
    vkCmdBeginQuery(cmd,qp,visibleQuery+1,0);
    CmdDrawIndexed(cmd,3,1,9,0,22);
    vkCmdEndQuery(cmd,qp,visibleQuery+1);
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    // One ordinary draw and one incompatible vertex-only override. Both
    // should keep the replacement mesh, the second with the native cutout.
    vkCmdBeginQuery(cmd,qp,meshQuery,0);
    CmdDrawIndexed(cmd,3,1,9,0,15);
    vkCmdEndQuery(cmd,qp,meshQuery);
    orientation.record(cmd,qp,topQuery,CmdBindPipeline,CmdSetViewport,CmdDrawIndexed);
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
    CHECK(ef::vk::game_view({deviceIB,256},16,16,0,&ef::vk::rt->commands.at(cmd)).read().empty());
    const auto directBefore=metrics.directBufferRefs,bytesBefore=metrics.streamBytes;
    for (u32 i=0;i<2;++i) {
        vkCmdBeginQuery(cmd,qp,refQuery+i,0);
        CmdDrawIndexed(cmd,3,1,30,0,i?11:16);
        vkCmdEndQuery(cmd,qp,refQuery+i);
    }
    CHECK(metrics.directBufferRefs==directBefore+1 && metrics.streamBytes==bytesBefore);
    const auto failedBefore=metrics.fallback.load();
    for (u32 i=0;i<5;++i) {
        vkCmdBeginQuery(cmd,qp,vertexQuery+i,0);
        CmdDraw(cmd,3,1,0,30+i);
        vkCmdEndQuery(cmd,qp,vertexQuery+i);
    }
    CHECK(metrics.fallback.load()==failedBefore+1);
    vkCmdBeginQuery(cmd,qp,vertexQuery+5,0);
    CmdDrawIndirect(cmd,deviceIB,128,1,sizeof(viaBuffer));
    vkCmdEndQuery(cmd,qp,vertexQuery+5);
    CHECK(pose_fixture::record(cmd,qp,poseQuery));
    for (u32 i=0;i<3;++i) {
        vkCmdBeginQuery(cmd,qp,maskQuery+i,0);
        CmdDrawIndexed(cmd,3,1,30,0,41+i);
        vkCmdEndQuery(cmd,qp,maskQuery+i);
    }
    // Restore the base colour and alpha behind the emission cutout.
    for (u32 i=0;i<4;++i) {
        vkCmdBeginQuery(cmd,qp,queries+1+i,0);
        CmdDrawIndexed(cmd,3,1,30,0,10+i);
        vkCmdEndQuery(cmd,qp,queries+1+i);
    }
    vkCmdBeginQuery(cmd,qp,queries,0);
    CmdDrawIndexed(cmd,3,1,9,0,4);
    vkCmdEndQuery(cmd,qp,queries);
    CmdDrawIndexed(cmd,3,1,9,0,3);
    hunt.advance(2,diagnostics,true,false,false);
    diagnostics.close();
    std::ifstream recorded("gpu-case/hunting/frame.log");
    const std::string rows(std::istreambuf_iterator<char>{recorded},{});
    CHECK(rows.find("action=replace game=1 variant=0 custom=0 retained=1")!=rows.npos);
    CHECK(rows.find("action=fallback failure=vertex packet=1")!=rows.npos);
    CHECK(rows.find("action=fallback failure=custom packet=0")!=rows.npos);
    CHECK(rows.find("custom=1 retained=0")!=rows.npos && rows.find("dropped=0")!=rows.npos);
    CHECK(rows.find("target0=i")!=rows.npos && rows.find("target1=i")!=rows.npos);
    const auto indirectRow=rows.find("indirect=0 recording=");
    CHECK(indirectRow!=rows.npos);
    CHECK(rows.find("action=replace game=3",indirectRow)<rows.find('\n',indirectRow));
    vkCmdEndRenderPass(cmd);
    depth.record(cmd,qp,depthQuery,meshUVQuery+1,shadowQuery);
    CHECK(glow.record(d,mem,cmd,targets[0]));
    BlendFixture blendReadback;
    BlendFixture::draw(cmd,rbi,pipeline);
    CHECK(blendReadback.record(d,mem,cmd,targets[0]));
    VK(vkEndCommandBuffer(cmd));
    VkPipelineStageFlags wait=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    submit.signalSemaphoreCount=0;
    submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&ready;submit.pWaitDstStageMask=&wait;
    VK(QueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(queue));
    CHECK(glow.check(d));
    CHECK(meshFiles.reused && meshFiles.savedBytes);
    std::cout<<"Reloaded meshes="<<meshFiles.reused<<" savedBytes="<<meshFiles.savedBytes<<'\n';
    CHECK(blendReadback.check(d));
    CHECK(metrics.builtVariants && !metrics.failedVariants);
    CHECK(metrics.indirectCalls==4 && metrics.indirectDraws==4 && !metrics.indirectUnresolved);
    CHECK(metrics.indirectKnown==3 && metrics.indirectMiss.partial==1 && metrics.indirectMiss.preserved==1);
    std::cout<<"deferred pipelines="<<metrics.deferred<<" candidates="<<metrics.possibleVariants
             <<" built="<<metrics.builtVariants<<'\n';
    vkDestroySemaphore(d,ready,nullptr);
    u32 samples[totalQueries]{};
    VK(vkGetQueryPoolResults(d,qp,0,totalQueries,sizeof(samples),samples,sizeof(u32),VK_QUERY_RESULT_WAIT_BIT));
    std::cout << "replace, skip, missing, unmatched, compute, constant, restore, image, restore, shader, restore, ref, rebind, restore, copy, template, same FX, new FX, ref, move, restore, game texture, stale upload, next frame (two passes), cutout, custom graphics, camera fade, retained mesh, four viewport checks, device ref, restore:";
    for(auto value:samples) std::cout << ' ' << value;
    std::cout << '\n';
    CHECK(samples[0] && !samples[1] && samples[2] && !samples[3] && samples[4]==samples[0] && !samples[5] && samples[6] && !samples[7] && samples[8] && !samples[9] && samples[10]);
    CHECK(!samples[11] && samples[12]==samples[0] && samples[13]>0 && samples[13]<samples[0]);
    CHECK(!samples[14] && !samples[15]);
    CHECK(!samples[16] && samples[17]==samples[13]);
    CHECK(samples[18]==samples[13] && !samples[19] && samples[20]==samples[13]);
    CHECK(samples[21]==samples[0] && samples[22]==(retain?samples[0]:samples[13]));
    CHECK(samples[23]==samples[0] && samples[24]==samples[0]);
    CHECK(samples[queries]*2==samples[0]);
    CHECK(samples[queries+1]*2==samples[0] && samples[queries+2]==samples[0]);
    CHECK(samples[queries+3]*4==samples[0] && samples[queries+4]==samples[0]);
    CHECK(!samples[fadeQuery] && samples[fadeQuery+1]==samples[0]);
    CHECK(samples[fadeQuery+2]*2==samples[0] && !samples[fadeQuery+3]);
    CHECK(metrics.noFade==3 && ef::vk::rt->pipelines.at(camera).noFade.size()==2);
    CHECK(samples[visibleQuery]==samples[0] && samples[visibleQuery+1]*2==samples[0]);
    CHECK(ef::vk::rt->pipelines.at(visibleCamera).noFade.empty());
    CHECK(samples[meshQuery]==samples[0]+samples[0]/2);
    CHECK(ef::vk::rt->pipelines.at(pipeline).custom.size()==4);
    for (u32 i=topQuery;i<refQuery;++i) CHECK(samples[i]*4==samples[queries+3]);
    CHECK(samples[refQuery]*4==samples[0] && samples[refQuery+1]==samples[0]);
    CHECK(samples[vertexQuery]==samples[0] && samples[vertexQuery+1]==samples[0]);
    CHECK(samples[vertexQuery+2]==2*samples[0] && !samples[vertexQuery+3] && samples[vertexQuery+4]==samples[0]);
    CHECK(samples[vertexQuery+5]==3*samples[0]);
    std::cout<<"Vertex draw direct="<<samples[vertexQuery+2]<<" indirect="<<samples[vertexQuery+5]<<'\n';
    CHECK(samples[poseQuery]==samples[0] && samples[poseQuery+1]==samples[0]);
    CHECK(samples[poseQuery+2]*4==samples[0] && samples[poseQuery+3]*2==samples[0]);
    CHECK(samples[depthQuery]*2==samples[0] && samples[depthQuery+1]*8==samples[0]);
    CHECK(!samples[depthQuery+2] && samples[depthQuery+3]==samples[0] && !samples[depthQuery+4]);
    const auto half=samples[shadowQuery],clipped=samples[shadowQuery+3];
    CHECK(half*10>samples[0]*4 && half*10<samples[0]*6);
    CHECK(!samples[shadowQuery+1] && samples[shadowQuery+2]==samples[0]);
    CHECK(clipped>0 && clipped<half && clipped*4<samples[0]);
    CHECK(samples[maskQuery]*2==samples[0] && samples[maskQuery+1]==samples[0] && samples[maskQuery+2]==samples[0]);
    CHECK(samples[meshUVQuery]*2==samples[0] && samples[meshUVQuery+1]==samples[meshUVQuery]);
    CHECK(samples[meshUVQuery+2]==samples[0] && samples[meshUVQuery+3]==samples[meshUVQuery]);
    CHECK(samples[mixedQuery]==samples[0]*2);
    CHECK(samples[typedQuery]*4==samples[0] && samples[typedQuery+1]*16==samples[0]);
    CHECK(!samples[typedQuery+2] && samples[typedQuery+3]*16==samples[0]*9 && samples[typedQuery+4]==samples[0]);
    std::cout<<"Typed buffer whole="<<samples[typedQuery]<<" region="<<samples[typedQuery+1]
             <<" packed="<<samples[typedQuery+2]<<" uploaded="<<samples[typedQuery+3]
             <<" restored="<<samples[typedQuery+4]<<'\n';
    std::cout<<"Mixed indirect samples="<<samples[mixedQuery]<<" regular="<<samples[0]<<'\n';
    CHECK(ef::vk::rt->pipelines.at(orientation.dynamic).custom.size()==2);
    CHECK(metrics.customBuilt==6 && metrics.customRejected==2 && metrics.customDraws==8 && metrics.customKept==1);
    if (!retain) CHECK(!arguments_fixture::run(d,get,queue,ca,rbi,qp,pipeline,targets,[&](VkCommandBuffer probe) {
        CmdBindPipeline(probe,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        CmdBindDescriptorSets(probe,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,sets,1,&dynamic);
        CmdBindVertexBuffers(probe,0,1,&b,&offset);
        CmdBindVertexBuffers(probe,2,1,&b,&offset);
        CmdBindIndexBuffer(probe,deviceIB,0,VK_INDEX_TYPE_UINT16);
    }));
    if (!retain) CHECK(!luminance_fixture::run(d,get,queue,ca,rbi,pipeline,sl,sets[0],[&](VkCommandBuffer probe,VkDescriptorSet set) {
        CmdBindPipeline(probe,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        CmdBindDescriptorSets(probe,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,1,&dynamic);
        CmdBindVertexBuffers(probe,0,1,&b,&offset);
        CmdBindVertexBuffers(probe,2,1,&b,&offset);
    }));
    DestroyPipeline(d,orientation.dynamic,nullptr);
    DestroyPipeline(d,orientation.fixed,nullptr);
    vkDestroyQueryPool(d,qp,nullptr);
    DestroyCommandPool(d,pool,nullptr);
    texels.release(d);
    CHECK(oldOwner.expired());
    {
        // Force a small budget only in this test device. The first trim
        // must preserve a draw pin, the second can reclaim and re-upload.
        auto &k=ef::vk::rt->kernels;
        ef::View one{std::make_shared<ef::Data>()},two{std::make_shared<ef::Data>()};
        one.data->file=two.data->file=std::filesystem::absolute("gpu-case/Mods/glow.dds");
        auto pin=k.image(one);
        CHECK(pin && pin==k.image(two));
        const auto tick=GetTickCount64();
        k.advance_images(tick+3000);
        k.image_budget(1ull<<30,1ull<<30,1ull<<30);
        k.advance_images(tick+3010);
        CHECK(pin==two.data->uploaded());
        pin.reset();
        k.image_budget(1ull<<30,1ull<<30,1ull<<30);
        k.advance_images(tick+3020);
        CHECK(!one.data->uploaded() && !two.data->uploaded());
        CHECK(k.image(two) && two.data->width==2 && two.data->height==1);
        CHECK(reload_fixture::texture_aliases(k));
        CHECK(reload_fixture::verify(k));
        CHECK(iteration_fixture::verify(k));
        CHECK(dispatch_fixture::verify(k));
        CHECK(dispatch_fixture::sparse_poses(k));
        CHECK(dispatch_fixture::vector_pairs(k));
        CHECK(dispatch_fixture::signed_loads(k));
    }
    depth.release(d);
    DestroyPipeline(d,camera,nullptr);
    DestroyPipeline(d,visibleCamera,nullptr);
    DestroyPipeline(d,pipeline,nullptr);
    DestroyPipelineLayout(d,layout,nullptr);
    DestroyDescriptorPool(d,descriptors,nullptr);
    vkDestroySampler(d,sampler.sampler,nullptr);
    DestroyDescriptorSetLayout(d,sl,nullptr);
    DestroyFramebuffer(d,fb,nullptr);
    for (u32 i=0;i<2;++i) {
        DestroyImageView(d,views[i],nullptr);
        DestroyImage(d,targets[i],nullptr);
        vkFreeMemory(d,storage[i],nullptr);
    }
    DestroyRenderPass(d,pass,nullptr);
    DestroyImageView(d,blackView,nullptr);
    DestroyImageView(d,originalView,nullptr);
    DestroyImage(d,original,nullptr);
    vkFreeMemory(d,pixels,nullptr);
    UnmapMemory(d,memory);
    DestroyBuffer(d,deviceIB,nullptr);
    vkFreeMemory(d,indexMemory,nullptr);
    DestroyBuffer(d,b,nullptr);
    vkFreeMemory(d,memory,nullptr);
    DestroyDevice(d,nullptr);
    CHECK(!ef::vk::rt->graphicsCache.handle);
    if (!retain) {
        // Alternate public procedure lookups and direct loader exports in
        // the same process. The second device must get a fresh runtime.
        VkDevice direct{};
        VK(vkCreateDevice(physical,&di,nullptr,&direct));
        CHECK(ef::vk::active.load()==direct && ef::vk::rt->graphicsCache.handle);
        const auto indirectGet=reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            vkGetDeviceProcAddr(direct,"vkGetDeviceProcAddr"));
        CHECK(indirectGet && indirectGet(direct,"vkCmdDrawIndexed")==vkGetDeviceProcAddr(direct,"vkCmdDrawIndexed"));
        vkDestroyDevice(direct,nullptr);
        CHECK(!ef::vk::active.load() && !ef::vk::rt->graphicsCache.handle);
    }
    vkDestroyInstance(instance,nullptr);
}
