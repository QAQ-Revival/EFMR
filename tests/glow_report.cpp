#include "vulkan/runtime_state.h"
#include "vulkan/draw/packet.h"
#include "shader/patch.h"
#include <fstream>
#include <iostream>
#include <sstream>

#define CHECK(x) do { if (!(x)) {std::cerr<<"Line "<<__LINE__<<": " #x "\n";return 1;} } while (0)
int main() {
    using namespace ef::vk;
    auto runtime=std::make_unique<Runtime>();
    rt=runtime.get();
    const fs::path mods="glow-report-case/Mods";
    fs::create_directories(mods);
    std::ofstream(mods/"ef-vulkan.mod")<<"version=1\nrequires=base-textures,glow\nentry=effect.ini\n";
    std::ofstream(mods/"effect.ini")<<"[TextureOverrideOld]\nhash=00000001\n";
    std::ofstream(mods/"effect.efvk")<<R"([TextureOverrideEffect]
hash=12345678
if first_instance == 1
handling=skip
drawindexed=3,0,0
endif
material.glow=ResourceLight
material=effects
if first_instance == 1
drawindexed=3,0,0
endif
if first_instance == 2
material.diffuse=ResourceLight
material=textures
endif
[ResourceLight]
filename=light.dds
)";
    rt->scripts.load(mods);
    CHECK(!rt->scripts.stats().fallbackPacks && rt->scripts.stats().features.glow);
    ef::Input input{0x12345678,3};
    input.outputs=3;
    auto result=rt->scripts.execute(input);
    CHECK(!result.failed && result.skip && result.draws.size()==1 && result.draws[0].glow);
    input.allowImplicitGlow=false;
    result=rt->scripts.execute(input);
    CHECK(!result.failed && result.matched && !result.skip && result.draws.empty());
    input.start=1;
    result=rt->scripts.execute(input);
    CHECK(!result.failed && result.skip && result.draws.size()==2);
    CHECK(!result.draws[0].glow && result.draws[1].glow);
    GraphicsPipeline layout;
    layout.ps.stage=VK_SHADER_STAGE_FRAGMENT_BIT;
    layout.ps.outputs=3;layout.ps.color0=true;
    layout.ps.outputFormat[0]=VK_FORMAT_R32G32B32A32_SFLOAT;
    BatchDraw draw{};
    prepare_fx(nullptr,layout,input,result.draws[1],draw);
    CHECK(!draw.extra && !draw.pipeline && rt->metrics.unavailableGlow==1 && !rt->metrics.emissions);
    auto &misses=rt->metrics.glowMisses;
    auto report=[&] {std::ostringstream text;misses.append(text);return text.str();};
    CHECK(report().find("/no-uv0/1")!=std::string::npos && report().empty());
    // The same mesh participates in a volume pass and a surface pass.
    // A full bone CB or a missing texture role alone cannot distinguish them.
    auto fragment=[&](const char *source) {
        auto module=std::make_shared<GraphicsShader>();
        std::string error;
        module->original=ef::compile_hlsl(source,VK_SHADER_STAGE_FRAGMENT_BIT,error);
        layout.pixelSource=module;
        layout.ps=ef::reflect(module->original);
        layout.vs.stage=VK_SHADER_STAGE_VERTEX_BIT;
        layout.vs.outputFormat=layout.ps.inputFormat;
        return layout.ps.outputs==3 && layout.ps.color0;
    };
    CHECK(fragment(R"(
        Texture3D<float4> volume : register(t1);
        SamplerState state : register(s0);
        void main([[vk::location(4)]] float3 pos:TEXCOORD4, out float4 a:SV_Target0, out float4 b:SV_Target1) {
            a=volume.SampleLevel(state,pos,0); b=1;
        }
    )"));
    auto probe=[&] {
        route_glow(layout,input);
        result=rt->scripts.execute(input);
        if (result.failed || !result.skip || result.draws.size()!=2 ||
            result.draws.front().glow || result.draws.front().auxiliaryGlow) return std::string{};
        const auto &last=result.draws[1];
        if (last.glow && !last.auxiliaryGlow) prepare_fx(nullptr,layout,input,last,draw);
        else if (last.auxiliaryGlow && !last.glow) misses.note_auxiliary(0x12);
        else return std::string{};
        return report();
    };
    CHECK(probe().find("no-uv0")!=std::string::npos);
    input.vsSize[4]=4096;
    CHECK(probe()==" glowAuxiliary=1 glowAuxPS=12/1" && report().empty() && !draw.pipeline && !draw.extra);
    input.vsSize[4]=0;input.vsSize[3]=4096;
    CHECK(probe()==" glowAuxiliary=1 glowAuxPS=12/1");
    input.pixelFilter=14;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    input.pixelFilter=-1;
    input.materials[0]=1;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    input.materials[0]=-1;
    input.vertex.stride[0]=16;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    // Rolling bones use a separate palette and an indexed 64 KiB CB.
    // Reflect a real partial final instance, as in the stencil pass.
    std::string error;
    layout.vs=ef::reflect(ef::compile_hlsl(R"(
        cbuffer Scene : register(b0) { float4 scene[82]; }
        cbuffer Camera : register(b1) { float4 camera[20]; }
        struct Instance { float4 row[16]; };
        cbuffer Objects : register(b2) { Instance items[256]; }
        cbuffer Effect : register(b3) { float4 effect[3]; }
        StructuredBuffer<float4> bones : register(t0);
        float4 main(uint id:SV_InstanceID, [[vk::location(4)]] out float3 pos:TEXCOORD4) : SV_Position {
            float4 p=scene[81]+camera[19]+items[id].row[10]+effect[2];
            pos=bones[asuint(items[id].row[5].x)].xyz;
            return p+float4(pos,0);
        }
    )",VK_SHADER_STAGE_VERTEX_BIT,error));
    CHECK(layout.vs.cb.size()==4 && layout.vs.t.size()==1);
    for (size_t i=0;i<4;++i) input.vsSize[i]=(layout.vs.cb[i].used+15)/16;
    CHECK(input.vsSize[2]==4091 && layout.vs.cb[2].indexed);
    input.depth=true;
    layout.depthTest=layout.stencil=true;
    layout.depthCompare=VK_COMPARE_OP_GREATER_OR_EQUAL;
    CHECK(probe()==" glowAuxiliary=1 glowAuxPS=12/1");
    layout.depthWrite=true;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    layout.depthWrite=false;
    layout.dynamicDepth=1u<<ef::SampledDepth::Stencil;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    layout.dynamicDepth=0;
    layout.vs.cb[2].indexed=false;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    layout.vs.cb[2].indexed=true;
    input.materials[0]=14;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    input.materials[0]=-1;
    layout.vs.outputFormat[4]=VK_FORMAT_UNDEFINED;
    CHECK(probe().find("no-uv0")!=std::string::npos);
    CHECK(fragment(R"(
        Texture2D<float4> light : register(t2);
        SamplerState state : register(s0);
        void main([[vk::location(3)]] float2 uv:TEXCOORD3, out float4 a:SV_Target0, out float4 b:SV_Target1) {
            a=light.Sample(state,uv); b=1;
        }
    )"));
    auto alternate=probe();
    CHECK(alternate.find("glowInputs=8/8")!=alternate.npos && alternate.find("glowOtherUV=1")!=alternate.npos);
    for (int i=0;i<10;++i) {
        input.hash=i;
        misses.note(input,layout,false,false,CutoutError::Pipeline);
    }
    input.hash=0x12345678;
    auto all=report();
    CHECK(all.find("glowMissingUV=10 glowOtherUV=10")!=all.npos && all.find("glowOther=2")!=all.npos);
    CHECK(fragment(R"(
        Texture2D<float4> depth : register(t3);
        void main(float4 screen:SV_Position, out float4 a:SV_Target0, out float4 b:SV_Target1) {
            a=depth.Load(int3(screen.xy,0)); b=1;
        }
    )"));
    CHECK(probe().find("no-uv0")!=std::string::npos);
    CHECK(fragment(R"(
        void main(float2 uv:TEXCOORD0, out float4 a:SV_Target0, out float4 b:SV_Target1) {
            a=float4(uv,0,1); b=1;
        }
    )"));
    CHECK(layout.ps.uv0 && !ef::glow_input(layout.pixelSource->original,layout.ps).noSurface);
    route_glow(layout,input);
    CHECK(input.allowImplicitGlow && !input.auxiliaryGlow);
    result=rt->scripts.execute(input);
    CHECK(result.draws.size()==2 && result.draws[1].glow && !result.draws[1].auxiliaryGlow);
    CHECK(ef::material_fragment(layout.pixelSource->original,4,ef::FragmentMode::Glow,error).glow);
    input.start=2;input.pixelViews=1;input.materials[0]=0;
    result=rt->scripts.execute(input);
    CHECK(!result.failed && result.skip && result.draws.size()==1);
    CHECK(result.draws[0].slots.get(ef::DrawSlots::PixelViews,0).data);
    layout.ps.outputs=1;
    for (int i=0;i<10;++i) {
        input.hash=i;
        misses.note(input,layout,false,false,CutoutError::Pipeline);
    }
    input.hash=0;
    misses.note(input,layout,false,false,CutoutError::Pipeline);
    auto summary=report();
    CHECK(summary.find("/outputs/2")!=summary.npos && summary.find("glowOther=2")!=summary.npos);
    misses.note(input,layout,false,true,CutoutError::Pipeline);
    misses.note(input,layout,false,false,CutoutError::Texture);
    summary=report();
    CHECK(summary.find("mask-only/1")!=summary.npos && summary.find("texture/1")!=summary.npos);
    std::cout<<"implicit=original explicit=preserved auxiliary=isolated alternate=tracked diffuse=preserved overflow=2\n";
}
