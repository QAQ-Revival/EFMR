#include "head_field.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <immintrin.h>

namespace ef {
namespace {
using Vector=__m128;
using BytesView=std::span<const unsigned char>;
Vector load(const unsigned char *p) {
    Vector v;
    std::memcpy(&v,p,sizeof(v));
    return v;
}
Vector splat(Vector v,int lane) {
    if (lane==0) return _mm_shuffle_ps(v,v,_MM_SHUFFLE(0,0,0,0));
    if (lane==1) return _mm_shuffle_ps(v,v,_MM_SHUFFLE(1,1,1,1));
    return _mm_shuffle_ps(v,v,_MM_SHUFFLE(2,2,2,2));
}
Vector cross(Vector a,Vector b) {
    auto yzx=[](Vector v){return _mm_shuffle_ps(v,v,_MM_SHUFFLE(3,0,2,1));};
    return yzx(_mm_sub_ps(_mm_mul_ps(a,yzx(b)),_mm_mul_ps(b,yzx(a))));
}
float dot(Vector a,Vector b) {
    auto v=_mm_mul_ps(a,b);
    return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(v,splat(v,1)),splat(v,2)));
}
struct Basis {
    Vector x,y,z;
    Vector apply(Vector v) const {
        return _mm_add_ps(_mm_add_ps(_mm_mul_ps(x,splat(v,0)),_mm_mul_ps(y,splat(v,1))),_mm_mul_ps(z,splat(v,2)));
    }
    void transpose(Vector &last) { _MM_TRANSPOSE4_PS(x,y,z,last); }
};
struct Pose {
    Basis forward,inverse;
    Vector translation;
    bool init(const unsigned char *palette,float scale) {
        alignas(16) unsigned char rows[48];
        copy_mapped(rows,palette,sizeof(rows));
        auto s=_mm_set1_ps(scale);
        forward={_mm_div_ps(load(rows),s),_mm_div_ps(load(rows+16),s),_mm_div_ps(load(rows+32),s)};
        translation=_mm_setzero_ps();
        forward.transpose(translation);
        auto i=cross(forward.y,forward.z);
        float det=dot(forward.x,i);
        if (std::abs(det)<1e-6f || !std::isfinite(det)) return false;
        auto d=_mm_set1_ps(det);
        inverse={_mm_div_ps(i,d),_mm_div_ps(cross(forward.z,forward.x),d),_mm_div_ps(cross(forward.x,forward.y),d)};
        auto zero=_mm_setzero_ps();
        inverse.transpose(zero);
        return true;
    }
};

// The first four float4s describe the bind-space grid. Validate all
// strides and corners before the first write to the vertex stream.
struct Field {
    const unsigned char *cells;
    Vector origin,step,maximum,last;
    size_t row,plane;
    bool init(BytesView data) {
        if (data.size()<12*16 || data.size()%16) return false;
        float h[12];
        std::memcpy(h,data.data(),sizeof(h));
        for (float v:h) if (!std::isfinite(v)) return false;
        if (h[3]<2 || h[7]<2 || h[3]>65536 || h[7]>65536 || h[10]<1 || h[10]>65535) return false;
        row=size_t(h[3]);
        plane=row*size_t(h[7]);
        if (h[8]!=float(row-1) || h[9]!=float(size_t(h[7])-1) || h[10]!=std::floor(h[10]) ||
            plane*(size_t(h[10])+1)>data.size()/16-4) return false;
        cells=data.data()+64;
        origin=load(data.data());
        step=load(data.data()+16);
        maximum=load(data.data()+32);
        last=_mm_sub_ps(maximum,_mm_set1_ps(1.f));
        return true;
    }
    Vector sample(Vector p) const {
        if (!(_mm_movemask_ps(_mm_cmpge_ps(p,origin))&4)) return _mm_setzero_ps();
        auto t=_mm_mul_ps(_mm_sub_ps(p,origin),step);
        t=_mm_min_ps(maximum,_mm_max_ps(t,_mm_setzero_ps()));
        const auto cell=_mm_cvttps_epi32(_mm_min_ps(t,last));
        auto f=_mm_sub_ps(t,_mm_cvtepi32_ps(cell));
        alignas(16) int xyz[4];
        _mm_store_si128(reinterpret_cast<__m128i *>(xyz),cell);
        const auto *start=cells+16*(xyz[0]+row*xyz[1]+plane*xyz[2]);
        auto lerp=[](Vector a,Vector b,Vector w){return _mm_add_ps(_mm_mul_ps(w,_mm_sub_ps(b,a)),a);};
        auto pair=[&](const unsigned char *ptr){return lerp(load(ptr),load(ptr+16),splat(f,0));};
        auto slice=[&](const unsigned char *ptr){return lerp(pair(ptr),pair(ptr+row*16),splat(f,1));};
        return lerp(slice(start),slice(start+plane*16),splat(f,2));
    }
};
}

bool transform_head(HeadLayout layout,Compute &cs) {
    const bool high=layout==HeadLayout::HighSlots16 || layout==HeadLayout::HighSlots40;
    const bool selected=layout==HeadLayout::Selected16 || layout==HeadLayout::Selected40;
    const bool neck=layout==HeadLayout::Neck16;
    const size_t stride=layout==HeadLayout::Packed40 || layout==HeadLayout::HighSlots40 ||
                        layout==HeadLayout::Selected40?40:16;
    const auto &out=cs.uav[5];
    if (!out.data || out.data->mapped || out.data->stride!=stride || cs.groups[1]!=1 || cs.groups[2]!=1)
        return false;
    const auto size=out.size();
    const size_t vertices=std::min(size/stride,size_t(cs.groups[0])*64);
    // The measured win is for small facial streams. Keep large meshes
    // on the parallel Vulkan implementation.
    // Estella's second stream contains 6,520 vertices in the same field.
    if (!vertices || size%stride || vertices>(neck?8192:4096)) return false;
    auto config=cs.cb[0].read();
    if (config.size()<80) return false;
    u32 flags;
    std::memcpy(&flags,config.data()+76,4);
    const bool posed=head_posed(flags);
    const auto *params=cs.params.data()+(high?245*4:0);
    const float scale=params[0],weight=params[high || selected?2:1];
    if (!std::isfinite(weight)) return false;
    Pose pose;
    if (posed && selected) {
        // HeightOwnerHeadSelect stores three rows with scale already
        // removed. This shader has no singular-matrix early return.
        const auto &owner=cs.inputs[1];
        const auto rows=owner.read();
        if (rows.size()<64 || owner.data->stride!=16 || owner.data==out.data ||
            !pose.init(rows.data()+16,1.f)) return false;
    } else if (posed) {
        if (params[high?5:3]==0 || scale==0) return true;
        const float entry=params[high?4:2];
        if (!(entry>=0 && entry<4294967296.f) || !std::isfinite(scale)) return false;
        auto bones=cs.inputs[0].read();
        auto offset=size_t(entry)*16;
        if (offset+48>bones.size() || cs.inputs[0].data->stride!=16) return false;
        if (!pose.init(bones.data()+offset,scale)) return true;
    }
    const auto &source=cs.inputs[high?114:2];
    if (!source.data || source.data==out.data || source.data->mapped || source.data->stride!=16) return false;
    Field field;
    if (!field.init(source.read())) return false;
    auto bytes=out.write();
    if (bytes.size()!=size) return false;
    auto w=_mm_set1_ps(weight);
    for (size_t i=0;i<vertices;++i) {
        auto *v=bytes.data()+i*stride;
        auto p=load(v);
        auto local=posed?pose.inverse.apply(_mm_sub_ps(p,pose.translation)):p;
        auto d=field.sample(local);
        if (neck) {
            // NativeHeadDelta evaluates the neck taper *after* the morph,
            // even at zero head weight, before rotating back to posed space.
            d=_mm_mul_ps(d,w);
            const auto z=_mm_cvtss_f32(splat(_mm_add_ps(local,d),2));
            const float t=std::clamp((z-1.350f)/(1.418f-1.350f),0.f,1.f);
            d=_mm_add_ps(d,_mm_set_ps(0,-.016f*(t*t*(3.f-2.f*t)),0,0));
            if (posed) {
                p=_mm_add_ps(p,_mm_mul_ps(pose.forward.x,splat(d,0)));
                p=_mm_add_ps(p,_mm_mul_ps(pose.forward.y,splat(d,1)));
                p=_mm_add_ps(p,_mm_mul_ps(pose.forward.z,splat(d,2)));
            } else p=_mm_add_ps(p,d);
            std::memcpy(v,&p,3*sizeof(float));
            continue;
        }
        if (posed) d=pose.forward.apply(d);
        auto result=_mm_add_ps(p,_mm_mul_ps(d,w));
        std::memcpy(v,&result,3*sizeof(float));
    }
    return true;
}
}
