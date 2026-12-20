#include "vulkan/frame/hdr_math.h"
#include "vulkan/frame/hdr_settings.h"
#include <cmath>
#include <iostream>
#include <vector>

using namespace ef::hdr;
#define CHECK(x) do {if (!(x)) {std::cerr<<"Failed line "<<__LINE__<<": "<<#x<<"\n";return 1;}}while(0)

namespace {
bool near(float a,float b,float tolerance) {return std::abs(a-b)<=tolerance;}
bool near(Float3 a,Float3 b,float tolerance) {return near(a.r,b.r,tolerance) && near(a.g,b.g,tolerance) && near(a.b,b.b,tolerance);}

// A neutral strip like the game's: LogC in, per-channel curve out.
std::vector<float> neutral_strip() {
    constexpr int size=32,width=size*size;
    std::vector<float> rgba(width*size*4);
    auto linear=[](float logc) {
        return std::max((std::pow(10.f,(logc-0.386036f)/0.244161f)-0.047996f)/5.555556f,0.f);
    };
    for (int y=0;y<size;++y)
        for (int x=0;x<width;++x) {
            float *p=&rgba[(size_t(y)*width+x)*4];
            p[0]=tone(linear((x%size)/float(size-1)));
            p[1]=tone(linear(y/float(size-1)));
            p[2]=tone(linear((x/size)/float(size-1)));
            p[3]=1;
        }
    return rgba;
}
float pq_reference(double nits) {
    const double m1=2610.0/16384,m2=2523.0/4096*128,c1=3424.0/4096,c2=2413.0/4096*32,c3=2392.0/4096*32;
    const double p=std::pow(nits/10000,m1);
    return float(std::pow((c1+c2*p)/(1+c3*p),m2));
}
}

int main() {
    // The curve and its inverse.
    for (float y=0;y<=0.94f;y+=0.005f) CHECK(near(tone(tone_inverse(y)),y,2e-6f));
    for (float x=0;x<20;x+=0.01f) if (tone(x)<0.94f) CHECK(near(tone_inverse(tone(x)),x,std::max(1e-4f,x*2e-4f)));
    CHECK(near(tone_inverse(0),0,0));
    // The extension continues T with its own slope at the knee.
    CHECK(near(extended(knee-1e-4f),extended(knee),1e-3f));
    const float slope=(tone(knee)-tone(knee-1e-3f))/1e-3f;
    CHECK(near(slope,0.9174704f,2e-3f));
    CHECK(extended(10)>tone(10));

    const auto strip=neutral_strip();
    const Lut lut{1024,32,strip.data()};
    // Below the knee the gain is exactly one, whatever the LUT interpolation did.
    for (float c=0;c<0.26f;c+=0.002f) {
        const Float3 colour{c,c*0.7f,c*0.3f};
        const auto sdr=grade(lut,colour);
        if (max3(sdr)<0.1814f) CHECK(near(gain(lut,colour,sdr,1),1,2e-6f));
    }
    // A bright pixel gains towards the extended curve, through the darkened sample.
    {
        const Float3 colour{40,40,40};
        const auto sdr=grade(lut,colour);
        const float g=gain(lut,colour,sdr,1);
        CHECK(max3(sdr)>0.9f);
        CHECK(near(g*g*max3(sdr),extended(40),extended(40)*0.05f));
        CHECK(near(gain(lut,colour,sdr,2),g*g,g*g*1e-4f));
        CHECK(near(gain(lut,colour,sdr,0),1,0));
        CHECK(near(gain(lut,colour,sdr,0.5f),std::sqrt(g),g*1e-4f));
    }

    // Compare skipped lookups against the previous two-LUT calculation,
    // including the onset of the shoulder and zero highlight strength.
    for (int i=0;i<=1024;++i) {
        const float t=float(i)/512;
        const Float3 c{t,t*0.5f,t*0.8f};
        const auto sdr=grade(lut,c);
        const float v=max3(sdr),m=std::min(1.f,0.5f/std::max(max3(c),1e-6f));
        const float direct=tone_inverse(v),bracket=tone_inverse(max3(grade(lut,c*m)))/m;
        const float x=direct+(bracket-direct)*smoothstep(0.55f,0.8f,v);
        const float original=v>1e-5f?std::max(1.f,extended(x)/v):1.f;
        for (float strength:{0.f,0.5f,1.f,2.f})
            CHECK(near(gain(lut,c,sdr,strength),std::pow(original,strength*0.5f),1e-6f));
    }
    const Params params;
    // SDR white at 203 nits: PQ 0.5807.
    {
        const Pixel white{{1,1,1},0,false,{}};
        const auto code=encode(lut,white,params);
        CHECK(near(code.r,pq_reference(203),2e-5f) && near(code,{code.r,code.r,code.r},2e-5f));
        CHECK(near(code.r,0.5807f,5e-4f));
    }
    // Without a scene the output is the SDR picture at paper white, under either curve.
    for (const bool g22:{true,false}) {
        Params p=params;
        p.gamma22=g22;
        p.paperWhite=120;
        const Pixel pixel{{0.2f,0.5f,0.9f},0.3f,false,{5,5,5}};
        auto linear=pixel.standIn.map(srgb_decode);
        if (g22) linear=linear.map(gamma22);
        const auto expected=(bt2020(linear*120.f)*(1/10000.f)).map(pq);
        CHECK(near(encode(lut,pixel,p),expected,1e-6f));
    }
    // Interface protection.
    {
        const Float3 colour{40,40,40};
        const auto sdr=grade(lut,colour);
        const auto h=sdr*gain(lut,colour,sdr,1);
        const auto matching=sdr.map(srgb_encode);
        const float tolerance=max3(h)*1e-5f;
        // Pure scene: the unquantised HDR value.
        CHECK(near(compose(lut,{matching,0,true,colour},1),h,tolerance));
        // Opaque screen interface: the SDR picture only.
        const Float3 ui{0.3f,0.6f,0.1f};
        CHECK(near(compose(lut,{ui,1,true,colour},1),ui.map(srgb_decode),1e-6f));
        // No screen alpha but a different picture: world-space interface on top.
        CHECK(near(compose(lut,{ui,0,true,colour},1),ui.map(srgb_decode),1e-6f));
        // Within quantisation noise the pixel still counts as scene.
        const auto noisy=matching+Float3{1/255.f,-1/255.f,0};
        CHECK(near(compose(lut,{noisy,0,true,colour},1),h,tolerance));
        // Half coverage: half the highlight on top of the SDR blend.
        const Float3 blended=matching*0.5f+Float3{0.2f,0.2f,0.2f};
        const auto base=blended.map(srgb_decode);
        CHECK(near(compose(lut,{blended,0.5f,true,colour},1),base+(h-sdr)*0.5f,tolerance));
    }
    // A dark scene pixel without interface keeps its SDR value.
    {
        const Float3 colour{0.05f,0.04f,0.03f};
        const auto sdr=grade(lut,colour);
        CHECK(near(compose(lut,{sdr.map(srgb_encode),0,true,colour},1),sdr,2e-6f));
    }
    // Peak compression: identity below the knee, monotonic, never above the peak.
    {
        float last=0;
        for (float nits=0;nits<100000;nits+=nits<1000?1:97) {
            const float out=compress({nits,nits*0.5f,0},1000,280).r;
            // One rounding step of the channel scale is allowed.
            CHECK(out>=last*(1-1e-6f) && out<=1000*(1+1e-6f));
            if (nits<=280) CHECK(out==nits);
            last=out;
        }
        const auto ratio=compress({4000,2000,1000},1000,280);
        CHECK(near(ratio.g/ratio.r,0.5f,1e-6f) && near(ratio.b/ratio.r,0.25f,1e-6f));
    }

    // The UI and the scene each have their own reference white. Bright
    // effects must retain separation on the calibrated high-peak display.
    {
        Params p{280,1970,1,true,320};
        CHECK(near(encode(lut,{{1,1,1},1,true,{40,40,40}},p).r,pq_reference(320),2e-5f));
        CHECK(near(encode(lut,{{1,1,1},0,false,{}},p).r,pq_reference(280),2e-5f));
        float last=0;
        for (float x : {2.f,10.f,40.f,100.f}) {
            const Float3 c{x,x,x};
            const auto y=encode(lut,{grade(lut,c).map(srgb_encode),0,true,c},p).r;
            CHECK(y>last && y<pq_reference(1700));
            last=y;
        }
    }
    // Settings.
    {
        const auto d=parse_settings("[hdr]\n");
        CHECK(d.valid && d.present && !d.enabled && !d.paperWhite && !d.uiWhite && d.peak==0 && d.highlights==1 && d.curve==Curve::Gamma22);
        const auto a=parse_settings("[hdr]\npaper_white=auto\nui_white=280\n");
        CHECK(a.valid && !a.paperWhite && a.uiWhite==280);
        CHECK(!parse_settings("[hdr]\nui_white=501\n").valid);
        const auto s=parse_settings("\xef\xbb\xbf; comment\n[hdr]\nenabled=on\npaper_white=250\npeak=1400\nhighlights=0.5\ncurve=srgb\n");
        CHECK(s.valid && s.enabled && s.paperWhite==250 && s.peak==1400 && s.highlights==0.5f && s.curve==Curve::Srgb);
        CHECK(parse_settings("[hdr]\npeak=auto\n").peak==0);
        CHECK(parse_settings("[hdr]\npaper_white=80\npeak=10000\nhighlights=2\n").valid);
        for (const char *bad:{"","enabled=on\n","[hdr]\nenabled=yes\n","[hdr]\npaper_white=79\n","[hdr]\npaper_white=501\n",
                              "[hdr]\npeak=399\n","[hdr]\npeak=10001\n","[hdr]\nhighlights=2.1\n","[hdr]\nhighlights=-0.1\n",
                              "[hdr]\ncurve=pq\n","[hdr]\nbrightness=1\n","[hdr]\nenabled=on\nenabled=off\n",
                              "[hdr]\npeak=1000nits\n","[hdr]\nhdr\n","[native]\nenabled=on\n"})
            CHECK(!parse_settings(bad).valid);
    }
    std::cout<<"hdr math ok\n";
    return 0;
}
