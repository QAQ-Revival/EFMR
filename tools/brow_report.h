#pragma once
#include "compute/kernels.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>

namespace ef::audit {
// PackedFrame.hlsli: normal and tangent of a 10/10/10 frame code.
inline std::array<float,6> decode_frame(u32 packed) {
    auto s10=[](u32 v){int x=int(v&1023u);return float(x>=512?x-1024:x)/511.f;};
    auto sgn=[](float v){return v<0?-1.f:1.f;};
    auto norm=[](std::array<float,3> v){const float l=std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);return std::array{v[0]/l,v[1]/l,v[2]/l};};
    float x=s10(packed),y=s10(packed>>10);
    const float z=1-std::abs(x)-std::abs(y);
    if (z<0) {const float nx=(1-std::abs(y))*sgn(x),ny=(1-std::abs(x))*sgn(y);x=nx;y=ny;}
    const auto n=norm({x,y,z});
    std::array<float,3> r{n[1]-n[2],n[2]-n[0],n[0]-n[1]};
    if (r[0]*r[0]+r[1]*r[1]+r[2]*r[2]<1e-12f) {
        const std::array<float,3> o=std::abs(n[0])<0.9f?std::array{1.f,0.f,0.f}:std::array{0.f,1.f,0.f};
        r={n[1]*o[2]-n[2]*o[1],n[2]*o[0]-n[0]*o[2],n[0]*o[1]-n[1]*o[0]};
    }
    r=norm(r);
    const float angle=s10(packed>>20),c=2*std::abs(angle)-1,s=sgn(angle)*(1-std::abs(c));
    const std::array<float,3> rn{r[1]*n[2]-r[2]*n[1],r[2]*n[0]-r[0]*n[2],r[0]*n[1]-r[1]*n[0]};
    const auto t=norm({c*r[0]+s*rn[0],c*r[1]+s*rn[1],c*r[2]+s*rn[2]});
    return {n[0],n[1],n[2],t[0],t[1],t[2]};
}
// Compare the CPU BrowDeform programs with the same HLSL on Vulkan. The
// reference copy only adds one unused declaration, so its fingerprint no
// longer selects the CPU path. Inputs follow Mimino's Height.efvk.
inline int brow_report(const std::filesystem::path &shaders,Kernels &kernels) {
    namespace fs=std::filesystem;
    const auto reference=fs::temp_directory_path()/"efmr-brow-reference";
    fs::create_directories(reference);
    for (const auto &entry:fs::directory_iterator(shaders)) {
        const auto ext=entry.path().extension();
        if (ext!=".hlsl" && ext!=".hlsli") continue;
        fs::copy_file(entry.path(),reference/entry.path().filename(),fs::copy_options::overwrite_existing);
        if (ext==".hlsl") std::ofstream(reference/entry.path().filename(),std::ios::app)<<"\nstatic const uint efReference=1;\n";
    }
    auto buffer=[](size_t count,u32 stride) {
        View v{std::make_shared<Data>()};
        v.data->bytes=std::make_shared<Bytes>(count*stride);
        v.data->stride=stride;
        return v;
    };
    auto put=[](View &v,size_t offset,const void *p,size_t n){std::memcpy(v.write().data()+offset,p,n);};
    std::mt19937 random(20261220);
    auto uniform=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(random);};
    struct Variant { const char *file; u32 stride; };
    const Variant variants[]{{"Brow16.hlsl",16},{"Brow40.hlsl",40}};
    const u32 vertices=1180;
    int status=0;
    for (const auto &variant:variants) for (float head:{0.f,1.2f,-0.25f}) for (int skinned:{0,1})
        for (float scale:{1.f,0.75f}) for (float valid:{1.f,0.f}) {
        Compute cs{};
        cs.groups={(vertices+63)/64,1,1};
        cs.params[0]=scale;cs.params[1]=head;cs.params[2]=float(skinned);cs.params[3]=valid;
        cs.cb[0]=buffer(16,16);
        const u32 flags=skinned?33:0;
        put(cs.cb[0],76,&flags,4);
        // Head bone rows: rotation about Z by 0.3, palette scale, translation.
        const float c=std::cos(0.3f),s=std::sin(0.3f),t[3]{0.02f,-0.05f,0.1f};
        const float rows[12]{c*scale,-s*scale,0,t[0]*scale, s*scale,c*scale,0,t[1]*scale, 0,0,scale,t[2]*scale};
        cs.inputs[0]=buffer(3,16);
        put(cs.inputs[0],0,rows,sizeof(rows));
        cs.inputs[1]=buffer(4,16);cs.inputs[2]=buffer(4,16);
        for (u32 i=0;i<4;++i) {
            const float body[4]{uniform(-1,1),uniform(-1,1),uniform(0,2),0};
            const float bind[4]{body[0]+uniform(-.01f,.01f),body[1]+uniform(-.01f,.01f),body[2]+uniform(-.01f,.01f),0};
            put(cs.inputs[1],16*i,body,16);put(cs.inputs[2],16*i,bind,16);
        }
        cs.inputs[3]=buffer(1,64);
        const u32 tri[3]{3,1,2};
        const float bary[3]{.2f,.3f,.5f};
        put(cs.inputs[3],0,tri,12);put(cs.inputs[3],16,bary,12);
        auto &out=cs.uav[5];
        out=buffer(vertices,variant.stride);
        for (u32 i=0;i<vertices;++i) {
            // Around Mimino's field centre (0,-0.0628,1.519), scale 0.0842, and past the neck fade.
            float local[3]{uniform(-.25f,.25f),uniform(-.3f,.15f),uniform(1.25f,1.75f)};
            float p[3];
            if (skinned) std::copy(local,local+3,p);
            else for (int k=0;k<3;++k) p[k]=rows[4*k]*local[0]+rows[4*k+1]*local[1]+rows[4*k+2]*local[2]+rows[4*k+3];
            put(out,size_t(i)*variant.stride,p,12);
            u32 rest[7];
            for (auto &x:rest) x=random();
            put(out,size_t(i)*variant.stride+12,rest,variant.stride-12);
        }
        auto device=cs;
        device.uav[5]=out.copy();
        device.uav[5].data->stride=variant.stride;
        const auto start=std::chrono::steady_clock::now();
        if (!kernels.execute(shaders/variant.file,cs)) return 4;
        const auto hostMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        const auto cpu=kernels.take_stats();
        if (!kernels.execute(reference/variant.file,device)) return 4;
        const auto gpu=kernels.take_stats();
        // A head weight on the packed-frame layout stays on Vulkan.
        const bool host=variant.stride==40 || head==0;
        if (cpu.small!=u32(host) || cpu.dispatches!=u32(!host) || gpu.small || gpu.dispatches!=1) {
            std::cerr<<"Path mismatch "<<variant.file<<" small="<<cpu.small<<"/"<<gpu.small
                     <<" GPU="<<cpu.dispatches<<"/"<<gpu.dispatches<<'\n';
            return 5;
        }
        const auto a=out.read(),b=device.uav[5].read();
        float position=0,decoded=0;
        u32 frames=0,frameBits=0,other=0;
        for (u32 i=0;i<vertices;++i) {
            const auto *x=a.data()+size_t(i)*variant.stride,*y=b.data()+size_t(i)*variant.stride;
            float px[3],py[3];
            std::memcpy(px,x,12);std::memcpy(py,y,12);
            for (int k=0;k<3;++k) position=std::max(position,std::abs(px[k]-py[k]));
            if (variant.stride==16) {
                u32 fx,fy;
                std::memcpy(&fx,x+12,4);std::memcpy(&fy,y+12,4);
                if (fx!=fy) {
                    ++frames;
                    for (int k=0;k<3;++k) {
                        auto field=[&](u32 f){int v=int((f>>(10*k))&1023u);return v>=512?v-1024:v;};
                        frameBits=std::max<u32>(frameBits,u32(std::abs(field(fx)-field(fy))));
                    }
                    if ((fx^fy)&0xc0000000u) ++other;
                    const auto fa=decode_frame(fx),fb=decode_frame(fy);
                    for (int k=0;k<6;++k) decoded=std::max(decoded,std::abs(fa[k]-fb[k]));
                }
            } else other+=std::memcmp(x+12,y+12,28)!=0;
        }
        std::cout<<variant.file<<" head="<<head<<" skinned="<<skinned<<" scale="<<scale<<" valid="<<valid
                 <<" maxPosition="<<position<<" frameDiffs="<<frames<<" maxFrameStep="<<frameBits<<" maxFrameVector="<<decoded
                 <<" otherBytes="<<other<<" identical="<<(std::memcmp(a.data(),b.data(),a.size())==0)
                 <<" host="<<host<<" ms="<<hostMs<<'\n';
        // Positions are metres near 1.5: allow a few float steps. Normals are
        // unit vectors. A packed frame may pick another code for nearly the
        // same normal and tangent at a sign or fold boundary; compare what
        // the codes decode to. The untouched words and top bits never change.
        if (!(position<=1e-6f) || !(decoded<=0.01f) || other) status=6;
    }
    std::cout<<"Brow probe "<<(status?"failed":"passed")<<'\n';
    return status;
}
} // namespace ef::audit
