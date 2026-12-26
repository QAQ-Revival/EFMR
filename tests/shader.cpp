#include "script/scripts.h"
#include "shader/shader.h"
#include "vulkan/resources/images.h"
#include "vulkan/frame/text_shader.h"
#include "compute/dispatch_cache.h"
#include "shader/patch.h"
#include <fstream>
#include <iostream>
#include <set>
int wmain(int argc,wchar_t **argv) {
    // Same RGBA bytes, different sampling. Menu icons can have a .buf suffix.
    const unsigned char header[]{137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,6,0,0,0,31,21,196,137};
    const unsigned char srgb[]{0,0,0,1,115,82,71,66,0,174,206,28,233};
    const unsigned char gamma[]{0,0,0,4,103,65,77,65,0,0,177,143,11,252,97,5};
    const unsigned char pixels[]{0,0,0,13,73,68,65,84,120,156,99,104,104,104,248,15,0,5,132,2,128,140,205,102,38,0,0,0,0,73,69,78,68,174,66,96,130};
    std::filesystem::create_directories("shader-case");
    for (int tag=0;tag<3;++tag) {
        std::ofstream file("shader-case/sample.buf",std::ios::binary);
        auto put=[&](const auto &part){file.write(reinterpret_cast<const char *>(part),sizeof(part));};
        put(header);
        if (tag==1) put(srgb);
        if (tag==2) put(gamma);
        put(pixels);
        file.close();
        ef::ImagePixels image;
        if (!ef::read_pixels("shader-case/sample.buf",image) || image.bytes!=ef::Bytes{128,128,128,255} ||
            image.format!=(tag?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM)) return 7;
        ef::ImagePixels direct;
        std::array<unsigned char,4> upload{};
        if (!ef::read_pixels("shader-case/sample.buf",direct,[&](size_t) {return std::span(upload);}) ||
            !direct.bytes.empty() || direct.format!=image.format ||
            !std::equal(upload.begin(),upload.end(),image.bytes.begin())) return 41;
        ef::Data source;
        source.file="shader-case/sample.buf";
        source.image=true;
        source.dimensions();
        if (source.width!=image.width || source.height!=image.height ||
            source.format!="dxgi"+std::to_string(ef::dxgi_format(image.format))) return 11;
    }
    {
        // R8, 3x2 followed by 1x1. The file is packed but the second
        // Vulkan copy begins on a four-byte boundary.
        const auto path="shader-case/levels.dds";
        ef::u32 h[37]{};
        h[0]=0x20534444;h[1]=124;h[3]=2;h[4]=3;h[7]=2;h[19]=32;
        h[21]=0x30315844;h[32]=61;h[33]=3;h[35]=1;
        std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char *>(h),sizeof(h)).write("abcdefg",7);
        ef::ImagePixels image;
        std::array<unsigned char,9> bytes{};
        auto into=[&](size_t){return std::span(bytes);};
        if (!ef::read_pixels(path,image,into) || !image.bytes.empty() ||
            image.levels.size()!=2 || image.levels[1].bufferOffset!=8 || bytes[5]!='f' || bytes[8]!='g') return 42;
        if (ef::read_pixels(path,image,[&](size_t){return std::span(bytes).first(8);})) return 43;
        std::filesystem::resize_file(path,sizeof(h)+6);
        if (ef::read_pixels(path,image,into)) return 44;
    }
    {
        // Leading levels are left out only when the stored chain reaches
        // the limit. Block formats keep at least one whole block per side.
        using ef::skipped_levels;
        if (skipped_levels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,4096,4096,13,1024)!=2 ||
            skipped_levels(VK_FORMAT_BC7_SRGB_BLOCK,4096,2048,13,4096) ||
            skipped_levels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,4096,4096,1,1024) ||
            skipped_levels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,4096,4096,2,1024) ||
            skipped_levels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,8192,8,14,1024) ||
            skipped_levels(VK_FORMAT_R8G8B8A8_UNORM,8192,8,14,1024)!=3 ||
            skipped_levels(VK_FORMAT_R32_UINT,4096,4096,13,1024) ||
            skipped_levels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,4096,4096,13,0)) return 45;
        // R8, 8x4 with four levels. Limit 2 starts at the stored 2x1 level.
        const auto path="shader-case/reduced.dds";
        ef::u32 h[37]{};
        h[0]=0x20534444;h[1]=124;h[3]=4;h[4]=8;h[7]=4;h[19]=32;
        h[21]=0x30315844;h[32]=61;h[33]=3;h[35]=1;
        std::string texels(43,'a');
        texels[40]='x';texels[42]='y';
        std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char *>(h),sizeof(h)).write(texels.data(),texels.size());
        ef::ImagePixels image;
        std::array<unsigned char,5> bytes{};
        if (skipped_levels(path,2)!=2 || !ef::read_pixels(path,image,[&](size_t){return std::span(bytes);},2) ||
            image.width!=2 || image.height!=1 || image.levels.size()!=2 || image.levels[1].bufferOffset!=4 ||
            bytes[0]!='x' || bytes[4]!='y') return 46;
        // The script still sees the file's own description.
        ef::Data source;
        source.file=path;source.image=true;
        source.dimensions();
        if (source.width!=8 || source.height!=4 || source.mips!=4) return 47;
    }
    std::string error;
    for (auto stage:{VK_SHADER_STAGE_VERTEX_BIT,VK_SHADER_STAGE_FRAGMENT_BIT}) {
        if (ef::compile_hlsl(ef::textShader,stage,error).empty()) {std::cerr<<error;return 8;}
    }
    auto test=[&](const std::string &src) {
        auto words=ef::compile_hlsl(src,VK_SHADER_STAGE_COMPUTE_BIT,error);
        if (words.empty()) {std::cerr << error.substr(0,180) << '\n';return false;}
        auto bindings=ef::reflect(words);
        for (auto &b:bindings.bindings) std::cout << b.binding << " (" << int(b.type) << ", " << b.stride << ") ";
        std::cout << '\n';
        return true;
    };
    const char *shader=R"(
        cbuffer Config : register(b0) { uint4 Start; }
        Texture1D<float4> IniParams : register(t120);
        StructuredBuffer<float4> Base : register(t0);
        RWStructuredBuffer<float4> Target : register(u0);
        [numthreads(1,1,1)]
        void main(uint3 id:SV_DispatchThreadID) { Target[id.x]=Base[Start.x]+IniParams[0]; }
    )";
    auto words=ef::compile_hlsl(shader,VK_SHADER_STAGE_COMPUTE_BIT,error);
    if(words.empty()){std::cerr<<error;return 1;}
    auto info=ef::reflect(words);
    if (!info.replayable) return 9;
    auto texels=ef::compile_hlsl(R"(
        Buffer<uint> a:register(t0);
        Buffer<int> b:register(t1);
        Buffer<float> c:register(t2);
        float4 main():SV_Target { return float4(a[0],b[0],c[0],1); }
    )",VK_SHADER_STAGE_FRAGMENT_BIT,error,false);
    if (texels.empty()) return 63;
    const auto typed=ef::reflect(texels);
    if (typed.t.size()!=3) return 64;
    for (const auto &r:typed.t) {
        if (r.type!=VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || !r.readOnly ||
            r.uintImage!=(r.binding==32) || r.sintImage!=(r.binding==33)) return 65;
    }
    auto atomic=ef::compile_hlsl(R"(
        RWStructuredBuffer<uint> data : register(u0);
        [numthreads(1,1,1)] void main() { InterlockedAdd(data[0],1); }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    if (atomic.empty() || ef::reflect(atomic).replayable) return 10;
    // Same byte counts, different fields. Only the pair of float3 can be
    // split into two rows of 12 bytes, each padded to 16.
    auto records=ef::compile_hlsl(R"(
        struct Gap {float3 p;float3 n;};
        struct Other {float2 p;float4 n;};
        struct Tail {float3 p;};
        struct Brow40 {float3 p;uint rest[7];};
        RWStructuredBuffer<Gap> gap : register(u0);
        RWStructuredBuffer<Tail> tail : register(u1);
        RWStructuredBuffer<Brow40> dense : register(u2);
        RWStructuredBuffer<Other> other : register(u3);
        [numthreads(1,1,1)] void main() { gap[0].n=gap[0].p;tail[0].p=1;dense[0].rest[6]=2;other[0].n=3; }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    if (records.empty()) {std::cerr<<error;return 66;}
    const auto reflected=ef::reflect(records);
    if (reflected.bindings.size()!=4) return 67;
    for (const auto &r:reflected.bindings) {
        const bool ok=r.binding==192?r.stride==32 && r.packedStride==24 && r.gappedStride==24:
                      r.binding==195?r.stride==32 && !r.packedStride && r.gappedStride==24:
                      r.binding==193?r.stride==16 && r.packedStride==12 && !r.gappedStride:
                      r.stride==48 && r.packedStride==40 && !r.gappedStride;
        if (!ok) {std::cerr<<r.binding<<" "<<r.stride<<" "<<r.packedStride<<" "<<r.gappedStride<<'\n';return 67;}
    }
    ef::DispatchCache reuse;
    auto pipeline=reinterpret_cast<VkPipeline>(1);
    auto scratch=reinterpret_cast<VkBuffer>(2);
    auto file=reinterpret_cast<VkBuffer>(3);
    std::vector<VkDescriptorBufferInfo> buffers{{scratch,0,16},{file,0,1024},{scratch,32,16}};
    unsigned char mapped[48]{};
    auto query=[&](unsigned groups=1){
        return reuse.prepare(pipeline,{groups,1,1},buffers,scratch,mapped,sizeof(mapped),2);
    };
    if (query()) return 11;
    mapped[36]=9;reuse.complete(pipeline,mapped);
    if (query()) return 12; // Different initial UAV contents.
    mapped[36]=0;
    if (!query() || mapped[36]!=9) return 13;
    mapped[36]=0;
    if (query(2)) return 14;
    mapped[0]=7;
    if (query()) return 15;
    mapped[0]=0;
    buffers[1].buffer=reinterpret_cast<VkBuffer>(4);
    if (query()) return 16;
    buffers[1].buffer=file;
    if (!query()) return 17;
    mapped[36]=0;
    reuse.invalidate(reinterpret_cast<VkBuffer>(5));
    if (!query() || mapped[36]!=9) return 19;
    mapped[36]=0;
    reuse.invalidate(file);
    if (query()) return 20;
    mapped[36]=9;reuse.complete(pipeline,mapped);
    mapped[36]=0;reuse.reset();
    if (query()) return 18;
    // Several different meshes share a single program. Retain the working
    // set even when their dispatch groups and byte lengths are identical.
    for (unsigned pass=0;pass<2;++pass) for (unsigned i=0;i<13;++i) {
        mapped[0]=static_cast<unsigned char>(i);
        mapped[36]=0;
        if (query()!=bool(pass)) return 60;
        if (!pass) {
            mapped[36]=static_cast<unsigned char>(91+i);
            reuse.complete(pipeline,mapped);
        } else if (mapped[36]!=91+i) return 61;
    }
    // Each of these in-place dispatches costs exactly 2 MiB. The fifth
    // must evict only the least recently used entry, even after a hit.
    reuse.reset();
    ef::Bytes large(1u<<20);
    std::vector<VkDescriptorBufferInfo> one{{scratch,0,large.size()}};
    auto big=[&](unsigned x){
        return reuse.prepare(pipeline,{x,1,1},one,scratch,large.data(),large.size(),0);
    };
    for (unsigned i=1;i<=4;++i) {
        if (big(i)) return 62;
        reuse.complete(pipeline,large.data());
    }
    if (!big(1) || big(5)) return 63;
    reuse.complete(pipeline,large.data());
    if (!big(1) || !big(3) || !big(4) || !big(5) || big(2)) return 64;
    auto fixed=ef::compile_hlsl(R"(
        Texture1D<float4> IniParams : register(t120);
        RWStructuredBuffer<float> values : register(u2);
        [numthreads(1,1,1)] void main() { values[0]+=IniParams[245].z+IniParams[1].w; }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    auto reads=ef::parameter_reads(fixed,ef::reflect(fixed));
    if (reads.offsets!=std::vector<ef::u32>{28,3928}) return 65;
    ef::Bytes initial(4096),changed(4096);
    changed[27]=17;
    if (!reads.equal(reads.input,initial.data(),changed.data(),4096) ||
        reads.equal(reads.input+1,initial.data(),changed.data(),4096)) return 66;
    changed[3929]=9;
    if (reads.equal(reads.input,initial.data(),changed.data(),4096)) return 67;
    auto dynamic=ef::compile_hlsl(R"(
        Texture1D<float4> IniParams : register(t120);
        RWStructuredBuffer<float> values : register(u2);
        [numthreads(1,1,1)] void main(uint tid:SV_DispatchThreadID) { values[tid]+=IniParams[tid].x; }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    if (dynamic.empty() || !ef::parameter_reads(dynamic,ef::reflect(dynamic)).offsets.empty()) return 68;
    auto named=ef::compile_hlsl(R"(
        Texture1D<float4> Params : register(t120,space0);
        Texture1D<float4> IniParams : register(t119);
        RWStructuredBuffer<float> values : register(u2);
        [numthreads(1,1,1)] void main() {
            values[0]=Params[89].x+Params.Load(uint2(89u,0)).z+IniParams.Load(int2(0,1)).x;
        }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    if (named.empty()) { std::cerr<<error;return 70; }
    auto namedInfo=ef::reflect(named);
    std::set<unsigned> namedSlots;
    for (const auto &b:namedInfo.bindings) namedSlots.insert(b.binding);
    if (namedSlots!=std::set<unsigned>{15,151,194} || namedInfo.replayable) return 71;
    // The image above makes the dispatch non-replayable. Check parameter
    // dependencies on a buffer-only shader, as required by the cache.
    auto tableOnly=ef::compile_hlsl(R"(
        Texture1D<float4> Profile : register(t120);
        RWStructuredBuffer<float> values : register(u2);
        [numthreads(1,1,1)] void main() {
            values[0]=Profile[89].x+Profile.Load(int2(89,0)).z;
        }
    )",VK_SHADER_STAGE_COMPUTE_BIT,error);
    if (tableOnly.empty() || ef::parameter_reads(tableOnly,ef::reflect(tableOnly)).offsets!=
        std::vector<ef::u32>{1424,1432}) return 72;
    std::set<unsigned> slots;
    for (auto &b:info.bindings) slots.insert(b.binding);
    if(slots!=std::set<unsigned>{0,15,32,192}) {test(shader);return 1;}
    auto fragment=ef::compile_hlsl(R"(
        void main(float2 uv:TEXCOORD0, out float4 c:SV_Target0, out float4 d:SV_Target1) {
            c=float4(uv,1,1);d=float4(0,0,0,uv.x);
        })",VK_SHADER_STAGE_FRAGMENT_BIT,error);
    if (fragment.empty()) return 2;
    auto uniforms=ef::compile_hlsl(R"(
        struct Instance { float4 row[16]; };
        cbuffer Objects : register(b2) { Instance items[256]; }
        float4 main(uint id:SV_VertexID) : SV_Position { return items[id].row[10]; }
    )",VK_SHADER_STAGE_VERTEX_BIT,error);
    auto blocks=ef::reflect(uniforms);
    if (blocks.cb.size()!=1 || blocks.cb[0].size!=65536 || !blocks.cb[0].indexed || blocks.cb[0].used!=4091*16) {
        if (!blocks.cb.empty()) std::cerr<<"CB size="<<blocks.cb[0].size<<" used="<<blocks.cb[0].used<<"\n";
        return 6;
    }
    ef::ShaderRule extra{};
    extra.temporaries="flag";
    extra.pattern=R"(dcl_output o1\.xyzw\ndcl_temps 1\n\z)";
    extra.steps.push_back({R"(^%zz_in_loc0 = OpVariable %zz_ptr_Input_v2float Input$)",""});
    extra.steps.push_back({"^@zz_globals$",R"(${flag} = OpConstant %zz_int 1\n@zz_globals)"});
    auto layout=ef::reflect(fragment);
    auto glow=ef::material_fragment(fragment,2,ef::FragmentMode::Glow,error);
    if (glow.words.empty() || !glow.glow || glow.mask) {
        std::cerr<<"Native glow variant: "<<error<<"\n";return 17;
    }
    auto material=ef::reflect(glow.words);
    if (material.outputs!=layout.outputs || material.cb.size()!=1 || material.cb[0].size!=16 ||
        material.cb[0].set!=2 || material.t.size()!=1 || material.t[0].set!=2) return 18;
    auto combined=ef::material_fragment(fragment,2,ef::FragmentMode::MaskedGlow,error);
    if (!layout.uv0 || !layout.color0 || combined.words.empty() || !combined.mask || !combined.glow ||
        ef::reflect(combined.words).t.size()!=2) {std::cerr<<error;return 26;}
    auto depth=ef::compile_hlsl(R"(
        void main(float4 uv:TEXCOORD0) { clip(uv.w-0.5); }
    )",VK_SHADER_STAGE_FRAGMENT_BIT,error);
    auto masked=ef::material_fragment(depth,2,ef::FragmentMode::Cutout,error);
    auto maskedLayout=ef::reflect(masked.words);
    if (!masked.mask || masked.glow || maskedLayout.outputs || maskedLayout.t.size()!=1 ||
        maskedLayout.t[0].binding!=2 || !maskedLayout.cb.empty()) {std::cerr<<error;return 27;}
    auto textureProgram=ef::compile_hlsl(R"(
        Texture2D<float4> diffuse : register(t0);
        Texture2D<float4> lightmap : register(t1);
        float4 main(float2 uv:TEXCOORD0) : SV_Target0 {
            float4 a=lightmap.Load(int3(uv,0));
            return diffuse.Load(int3(a.xy,0));
        }
    )",VK_SHADER_STAGE_FRAGMENT_BIT,error);
    auto sampled=ef::reflect(textureProgram);
    if(sampled.sampled.size()!=2 || !sampled.t[sampled.sampled[0]].sampled2D ||
       sampled.t[sampled.sampled[0]].binding!=33 || sampled.t[sampled.sampled[1]].binding!=32) return 5;
    auto patched=ef::patch_fragment(fragment,layout,2,{extra},error);
    if(patched.words.empty()){std::cerr<<"Patch outputs="<<layout.outputs<<" "<<error<<"\n";return 3;}
    auto rejected=extra;
    rejected.pattern="dcl_output o7";
    auto captured=extra;
    captured.steps[0].search=R"(^%zz_in_loc(0) = (OpVariable) %zz_ptr_Input_v2float Input$)";
    auto equivalent=ef::patch_fragment(fragment,layout,2,{rejected,captured},error);
    if (equivalent.words!=patched.words || equivalent.matched!=1 || !error.empty()) return 21;
    if (!ef::patch_fragment(fragment,layout,2,{rejected},error).words.empty()) return 22;
    auto relaxed=ef::compile_hlsl(R"(
        cbuffer Material : register(b0) { float factor; float3 tint; }
        void main(float2 uv:TEXCOORD0, out float4 c:SV_Target0, out float4 d:SV_Target1) {
            c=float4(tint*factor,1);d=float4(uv,0,1);
        })",VK_SHADER_STAGE_FRAGMENT_BIT,error);
    if (relaxed.empty()) return 23;
    relaxed[1]=0x10000; // The binary version alone does not determine block layout.
    auto relaxedLayout=ef::reflect(relaxed);
    auto compatible=ef::patch_fragment(relaxed,relaxedLayout,2,{extra},error);
    if (compatible.words.empty() || !error.empty()) {std::cerr<<error;return 24;}
    auto invalid=extra;
    invalid.steps.push_back({R"(^OpMemberDecorate (%.+) 1 Offset 4$)",R"(OpMemberDecorate $1 1 Offset 6)"});
    if (!ef::patch_fragment(relaxed,relaxedLayout,2,{invalid},error).words.empty() || error.empty()) return 25;
    error.clear();
    if(argc>2) {
        ef::Scripts mods;
        mods.load(argv[2]);
        error.clear();
        auto result=ef::patch_fragment(fragment,layout,2,mods.shader_rules(),error);
        std::cout<<"Actual Vulkan patch groups "<<mods.shader_rules().size()<<" matched "<<result.matched<<" "<<error.substr(0,300)<<"\n";
        if(!result.matched) return 4;
    }
    if (argc>=2) for(const auto &f:std::filesystem::directory_iterator(argv[1])) {
        if (f.path().extension()!=L".hlsl" || f.path().stem()==L"TextPrinter") continue;
        std::ifstream src(f.path());
        std::cout<<f.path().filename().string()<<' ';
        if (!test({std::istreambuf_iterator<char>(src),{}})) return 1;
    }
}
