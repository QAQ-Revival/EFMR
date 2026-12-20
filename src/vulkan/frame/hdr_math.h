#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// CPU reference of the HDR10 encoding pass (hdr_shader.h). Same order of
// operations and single precision, so tests can compare code values.
namespace ef::hdr {
struct Float3 {
    float r{},g{},b{};
    friend Float3 operator+(Float3 a,Float3 b) {return {a.r+b.r,a.g+b.g,a.b+b.b};}
    friend Float3 operator-(Float3 a,Float3 b) {return {a.r-b.r,a.g-b.g,a.b-b.b};}
    friend Float3 operator*(Float3 a,float s) {return {a.r*s,a.g*s,a.b*s};}
    template<class F> Float3 map(F f) const {return {f(r),f(g),f(b)};}
};
inline float max3(Float3 v) {return std::max(v.r,std::max(v.g,v.b));}
inline float smoothstep(float a,float b,float x) {
    const float t=std::clamp((x-a)/(b-a),0.f,1.f);
    return t*t*(3-2*t);
}

inline float srgb_decode(float v) {return v<=0.04045f?v/12.92f:std::pow((v+0.055f)/1.055f,2.4f);}
inline float srgb_encode(float v) {return v<=0.0031308f?v*12.92f:1.055f*std::pow(v,1/2.4f)-0.055f;}

// The game's per-channel curve: Unity's ACES fit, asymptote 0.9486.
inline float tone(float x) {return x*(2.785085f*x+0.107772f)/(x*(2.936045f*x+0.887122f)+0.806889f);}
// Positive root of (d-y a)x^2+(e-y b)x-y c = 0, defined below the asymptote.
// Rationalised while the linear term is positive, where -b+sqrt cancels.
inline float tone_inverse(float y) {
    y=std::clamp(y,0.f,0.94f);
    const float a=2.785085f-y*2.936045f,b=0.107772f-y*0.887122f,c=y*0.806889f;
    const float root=std::sqrt(b*b+4*a*c);
    return b>=0?2*c/(b+root):(root-b)/(2*a);
}
// T below the knee, then its tangent line.
constexpr float knee=0.267010625f;
inline float extended(float x) {return x<knee?tone(x):0.9174704430474515f*x-0.06355161968502177f;}

// 1024x32 strip of 32 slices, RGBA float, row-major. Bilinear, clamp to edge.
struct Lut {
    uint32_t width{},height{};
    const float *rgba{};
    Float3 texel(int x,int y) const {
        x=std::clamp(x,0,int(width)-1);y=std::clamp(y,0,int(height)-1);
        const float *p=rgba+(size_t(y)*width+x)*4;
        return {p[0],p[1],p[2]};
    }
    Float3 sample(float u,float v) const {
        const float x=u*width-0.5f,y=v*height-0.5f;
        const float x0=std::floor(x),y0=std::floor(y),fx=x-x0,fy=y-y0;
        const int i=int(x0),j=int(y0);
        const auto top=texel(i,j)*(1-fx)+texel(i+1,j)*fx;
        const auto bottom=texel(i,j+1)*(1-fx)+texel(i+1,j+1)*fx;
        return top*(1-fy)+bottom*fy;
    }
};
inline float logc(float x) {
    return std::clamp(std::log2(std::max(x*5.555556f+0.047996f,0.f))*0.30103f*0.244161f+0.386036f,0.f,1.f);
}
// The game's lookup, as in its last post-processing program.
inline Float3 grade(const Lut &lut,Float3 c) {
    const auto l=c.map(logc);
    const float px=1.f/lut.width,py=1.f/lut.height,pz=lut.height-1.f;
    const float slice=l.b*pz,shift=std::floor(slice);
    float u=l.r*pz*px+px*0.5f;
    const float v=l.g*pz*py+py*0.5f;
    u+=shift*py;
    const auto a=lut.sample(u,v),b=lut.sample(u+py,v);
    return a+(b-a)*(slice-shift);
}

struct Params {
    float paperWhite=203,peak=1000,highlights=1;
    bool gamma22=true;
    float uiWhite{};
};
struct Pixel {
    Float3 standIn;   // sRGB-encoded SDR picture
    float coverage{}; // screen interface alpha
    bool scene{};
    Float3 colour;    // linear scene colour before LogC
};

// Highlight gain for one graded pixel.
inline float gain(const Lut &lut,Float3 c,Float3 sdr,float highlights) {
    const float v=max3(sdr);
    if (v<=1e-5f || highlights==0) return 1;
    float x=tone_inverse(v);
    if (v>0.55f && max3(c)>0.5f) {
        const float m=0.5f/max3(c);
        const float bracket=tone_inverse(max3(grade(lut,c*m)))/m;
        x+=(bracket-x)*smoothstep(0.55f,0.8f,v);
    }
    const float g=std::max(extended(x)/v,1.f);
    // The reconstructed values are scene-referred, not display light.
    // Expand half as many stops at the default strength.
    return std::pow(g,0.5f*highlights);
}

// Linear BT.709, SDR white = 1, before the curve choice.
inline Float3 compose(const Lut &lut,const Pixel &p,float highlights,float *sceneWeight=nullptr) {
    const auto base=p.standIn.map(srgb_decode);
    if (sceneWeight) *sceneWeight=1-p.coverage;
    if (!p.scene || p.coverage==1) return base;
    const auto sdr=grade(lut,p.colour);
    const auto pred=sdr.map(srgb_encode);
    const auto diff=(p.standIn-pred).map([](float v){return std::abs(v);});
    const float w=p.coverage<1/255.f?1-smoothstep(2/255.f,8/255.f,max3(diff)):1;
    const float k=(1-p.coverage)*w;
    if (sceneWeight) *sceneWeight=k;
    if (k==0) return base;
    const auto h=sdr*gain(lut,p.colour,sdr,highlights);
    return base+(h-sdr)*k+(sdr-base)*smoothstep(0.98f,1.f,k);
}

inline float gamma22(float v) {
    v=std::max(v,0.f);
    return v<=1?std::pow(srgb_encode(v),2.2f):v;
}
// Maximum-channel Hermite shoulder in stops, with unit slope at diffuse
// white and zero slope at the peak. Scale RGB together to retain hue.
inline Float3 compress(Float3 nits,float peak,float white) {
    const float mx=max3(nits),ks=std::min(white,0.75f*peak);
    if (mx<=ks) return nits;
    const float span=std::log2(peak/ks);
    const float t=std::min(std::log2(mx/ks)/(3*span),1.f);
    const float stops=span*t*(3+t*(t-3));
    return nits*(std::min(ks*std::exp2(stops),peak)/mx);
}
inline Float3 bt2020(Float3 c) {
    return {0.627403896f*c.r+0.329283039f*c.g+0.0433130657f*c.b,
            0.0690972894f*c.r+0.919540395f*c.g+0.0113623156f*c.b,
            0.0163914389f*c.r+0.0880133077f*c.g+0.895595253f*c.b};
}
inline float pq(float y) {
    constexpr float m1=0.1593017578125f,m2=78.84375f,c1=0.8359375f,c2=18.8515625f,c3=18.6875f;
    const float p=std::pow(std::max(y,0.f),m1);
    return std::pow((c1+c2*p)/(1+c3*p),m2);
}
// Normalised PQ code values written to the HDR10 image.
inline Float3 encode(const Lut &lut,const Pixel &p,const Params &params) {
    float sceneWeight{};
    auto out=compose(lut,p,params.highlights,&sceneWeight);
    if (params.gamma22) out=out.map(gamma22);
    const float ui=params.uiWhite>0?params.uiWhite:params.paperWhite;
    const float white=ui+(params.paperWhite-ui)*sceneWeight;
    const auto nits=compress(out*white,params.peak,white);
    return (bt2020(nits)*(1/10000.f)).map(pq);
}
}
