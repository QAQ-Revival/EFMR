#include "brow_field.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace ef {
namespace {
// Scalar float in the HLSL evaluation order. The constants are the
// float values of the shader's literals.
struct V3 {
    float x,y,z;
    V3 operator+(V3 b) const {return {x+b.x,y+b.y,z+b.z};}
    V3 operator-(V3 b) const {return {x-b.x,y-b.y,z-b.z};}
    V3 operator*(V3 b) const {return {x*b.x,y*b.y,z*b.z};}
    V3 operator/(V3 b) const {return {x/b.x,y/b.y,z/b.z};}
    V3 operator*(float s) const {return {x*s,y*s,z*s};}
    V3 operator/(float s) const {return {x/s,y/s,z/s};}
};
float dot(V3 a,V3 b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
V3 cross(V3 a,V3 b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
float saturate(float x) {return std::min(std::max(x,0.f),1.f);}
float sign(float x) {return float((x>0)-(x<0));}
V3 transform3(V3 x,V3 y,V3 z,V3 v) {return x*v.x+y*v.y+z*v.z;}

// Mimino's HeadField.hlsli. The fingerprints in small_kernels.cpp cover
// these literals, so an edited field runs on Vulkan instead.
float ss(float a,float b,float x) {
    const float t=saturate((x-a)/(b-a));
    return t*t*(3-2*t);
}
V3 field(V3 p) {
    const V3 e{0.0f,-0.0628f,1.519f};
    const float h=0.0842f;
    const V3 u=(p-e)/h;
    V3 d{0,0,0};
    const float sx=0.125f+float(-0.009999999999999995)*ss(-0.45f,0,u.z)+float(-0.04000000000000001)*ss(0.15f,0.7f,u.z);
    const float ax=std::abs(u.x),t=ax-1.0f,w=0.2f;
    const float knee=t<-w?0:(t>w?t:(t+w)*(t+w)/(4*w));
    d.x+=sx*sign(u.x)*(ax-0.7f*knee);
    d.x+=sign(u.x)*0.0f*ss(0.08f,0.32f,ax)*(1-ss(-0.32f,-0.12f,u.z))*ss(-1.15f,-0.85f,u.z);
    d.y+=-0.048f*(1-ss(-0.3f,0.9f,u.z))*ss(-1.15f,-0.9f,u.z)*(1-ss(0.1f,0.5f,u.y));
    d.z+=0.0f+0.0f*u.z+0.03f*ss(0.3f,1.0f,u.z)*(u.z-0.3f);
    d.y+=0.03f*ss(0.3f,1.0f,u.z)*(u.y-0.45f);
    for (int s=-1;s<=1;s+=2) {
        const V3 q=u-V3{float(s)*0.449f,0.0f,0.0f};
        const V3 r=q/V3{0.3f,0.25f,0.22f};
        const float k=1-ss(1,2,std::sqrt(dot(r,r)));
        d=d+q*k*V3{0.0f,0.0f,0.12f};
    }
    return d*h*ss(1.34f,1.46f,p.z);
}

struct Inputs {
    float args[4];
    V3 rows[3];float origin[3];
    V3 neck;
};
// BrowDeform.hlsli displacement_as without the Jacobian, which only
// rotates normals and frames.
bool displacement(const Inputs &in,V3 p,bool skinned,V3 &delta) {
    const float *args=in.args;
    V3 x{1,0,0},y{0,1,0},z{0,0,1};
    V3 q=p;
    if (!skinned) {
        if (args[3]==0 || args[0]<=0) return false;
        const V3 r0=in.rows[0]/args[0],r1=in.rows[1]/args[0],r2=in.rows[2]/args[0];
        const float w0=in.origin[0]/args[0],w1=in.origin[1]/args[0],w2=in.origin[2]/args[0];
        x={r0.x,r1.x,r2.x};y={r0.y,r1.y,r2.y};z={r0.z,r1.z,r2.z};
        const float det=dot(x,cross(y,z));
        if (std::abs(det)<1e-6f || !std::isfinite(det)) return false;
        const V3 ix=cross(y,z)/det,iy=cross(z,x)/det,iz=cross(x,y)/det;
        const V3 relative=p-V3{w0,w1,w2};
        q={dot(ix,relative),dot(iy,relative),dot(iz,relative)};
    }
    const V3 d=field(q)*args[1]+in.neck;
    delta=transform3(x,y,z,d);
    return true;
}

V3 vec(const unsigned char *p) {
    V3 v;
    std::memcpy(&v,p,sizeof(v));
    return v;
}
}

bool deform_brow(BrowLayout layout,Compute &cs) {
    const size_t stride=layout==BrowLayout::Frame16?16:40;
    const auto &out=cs.uav[5];
    if (!out.data || out.data->mapped || out.data->stride!=stride || cs.groups[1]!=1 || cs.groups[2]!=1)
        return false;
    const auto size=out.size();
    const size_t vertices=std::min(size/stride,size_t(cs.groups[0])*64);
    // The same bound as the other head programs on the CPU.
    if (!vertices || size%stride || vertices>4096) return false;
    Inputs in;
    std::memcpy(in.args,cs.params.data(),sizeof(in.args));
    for (float v:in.args) if (!std::isfinite(v)) return false;
    // A head weight also re-encodes the packed frame. Its 10-bit codes can
    // differ from the Vulkan result at sign and fold boundaries.
    if (layout==BrowLayout::Frame16 && in.args[1]!=0) return false;
    bool skinned=in.args[2]!=0;
    if (layout==BrowLayout::Config40) {
        const auto config=cs.cb[0].read();
        if (config.size()<80) return false;
        u32 flags;
        std::memcpy(&flags,config.data()+76,4);
        skinned=!(!(flags&32) || !(flags&~48u));
    }
    if (!skinned && in.args[3]!=0 && in.args[0]>0) {
        const auto head=cs.inputs[0].read();
        if (head.size()<48) return false;
        for (int r=0;r<3;++r) {
            float row[4];
            copy_mapped(row,head.data()+16*r,sizeof(row));
            in.rows[r]={row[0],row[1],row[2]};in.origin[r]=row[3];
        }
    }
    // The neck offset comes from one mapping record and three body vertices.
    const auto body=cs.inputs[1].read(),bind=cs.inputs[2].read(),map=cs.inputs[3].read();
    if (map.size()<64) return false;
    u32 tri[3];float bary[3];
    std::memcpy(tri,map.data(),sizeof(tri));
    std::memcpy(bary,map.data()+16,sizeof(bary));
    in.neck={0,0,0};
    for (int i=0;i<3;++i) {
        const auto at=size_t(tri[i])*16;
        if (at+12>body.size() || at+12>bind.size()) return false;
        const V3 offset=vec(body.data()+at)-vec(bind.data()+at);
        in.neck=i?in.neck+offset*bary[i]:offset*bary[i];
    }
    auto bytes=out.write();
    if (bytes.size()!=size) return false;
    for (size_t i=0;i<vertices;++i) {
        auto *v=bytes.data()+i*stride;
        V3 p=vec(v),d;
        if (!displacement(in,p,skinned,d)) continue;
        p=p+d;
        std::memcpy(v,&p,sizeof(p));
    }
    return true;
}
}
