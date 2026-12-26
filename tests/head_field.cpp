#include "efmi/small_kernels.h"
#include <cmath>
#include <cstring>
#include <iostream>

#define CHECK(x) do { if (!(x)) { std::cerr<<"Line "<<__LINE__<<": " #x "\n";return 1; } } while (0)

namespace {
ef::View buffer(size_t count,ef::u32 stride) {
    ef::View v{std::make_shared<ef::Data>()};
    v.data->bytes=std::make_shared<ef::Bytes>(count*stride);
    v.data->stride=stride;
    return v;
}
using Point=std::array<float,4>;
void put(ef::View &v,size_t i,Point p) {std::memcpy(v.write().data()+i*v.data->stride,p.data(),16);}
Point get(const ef::View &v,size_t i) {
    Point p;
    std::memcpy(p.data(),v.read().data()+i*v.data->stride,16);
    return p;
}
}

int main() {
    using enum ef::SmallKernel;
    for (auto kernel:{Head16,Head40,HeadHigh16,HeadHigh40,SelectedMorph,SelectedMorph40,NeckMorph}) {
        ef::Compute cs;
        bool high=kernel==HeadHigh16 || kernel==HeadHigh40;
        bool selected=kernel==SelectedMorph || kernel==SelectedMorph40;
        unsigned stride=kernel==Head40 || kernel==HeadHigh40 || kernel==SelectedMorph40?40:16;
        cs.groups={1,1,1};
        cs.cb[0]=buffer(16,16);
        auto &grid=cs.inputs[high?114:2];
        grid=buffer(12,16);
        put(grid,0,{0,0,0,2});put(grid,1,{1,1,1,2});put(grid,2,{1,1,1,0});
        for (unsigned i=0;i<8;++i) put(grid,4+i,{float(i&1),float((i>>1)&1),float(i>>2),0});
        auto p=cs.params.data()+(high?980:0);
        p[0]=2;p[high?2:1]=.5f;p[high?4:2]=1;p[high?5:3]=1;
        cs.inputs[0]=buffer(4,16);
        auto &bones=cs.inputs[0];
        // Rotation around Z with translation (2,1,0) after removing scale.
        put(bones,1,{0,-2,0,4});put(bones,2,{2,0,0,2});put(bones,3,{0,0,2,0});
        if (selected) {
            auto &owner=cs.inputs[1];
            owner=buffer(4,16);
            put(owner,0,{1,1,0,0});
            put(owner,1,{0,-1,0,2});put(owner,2,{1,0,0,1});put(owner,3,{0,0,1,0});
            cs.inputs[0]={};
            p[0]=p[1]=p[3]=0;
            p[2]=.5f;
        }
        auto &v=cs.uav[5];
        v=buffer(65,stride);
        std::fill(v.data->bytes->begin(),v.data->bytes->end(),0x55);
        put(v,0,{1.5f,1.25f,.75f,33});put(v,1,{1,1,-.1f,42});put(v,64,{2,2,2,1});
        const auto before=v.record();
        CHECK(ef::run_small(kernel,cs));
        CHECK((get(v,0)==Point{1.25f,1.375f,1.125f,33}));
        CHECK((get(before,0)==Point{1.5f,1.25f,.75f,33}));
        CHECK(get(v,1)==get(before,1) && get(v,64)==get(before,64));
        for (size_t i=0;i<65;++i)
            CHECK(!std::memcmp(v.read().data()+i*stride+12,before.read().data()+i*stride+12,stride-12));
        auto saved=*v.data->bytes;
        p[high?5:3]=0;
        if (selected) put(cs.inputs[1],0,{1,0,0,0});
        CHECK(ef::run_small(kernel,cs) && *v.data->bytes==saved);
        if (selected) {
            put(cs.inputs[1],0,{1,1,0,0});
            put(cs.inputs[1],3,{0,0,0,0});
            CHECK(!ef::run_small(kernel,cs) && *v.data->bytes==saved);
        }
        ef::u32 flags=33;
        std::memcpy(cs.cb[0].write().data()+76,&flags,4);
        put(v,0,{.5f,2,.25f,7});
        CHECK(ef::run_small(kernel,cs));
        CHECK((get(v,0)==Point{.75f,2.5f,.375f,7}));
        if (kernel==NeckMorph) {
            p[1]=0;
            v=buffer(6520,16);
            cs.groups={102,1,1};
            put(v,6519,{1,2,1.384f,12});
            CHECK(ef::run_small(kernel,cs));
            CHECK(std::abs(get(v,6519)[2]-1.376f)<1e-6f && get(v,6519)[3]==12);
            p[1]=.5f;
            put(v,0,{0,0,1,3});
            CHECK(ef::run_small(kernel,cs) && std::abs(get(v,0)[2]-1.484f)<1e-6f);
        }
        saved=*v.data->bytes;
        grid.length=16*11;
        CHECK(!ef::run_small(kernel,cs) && *v.data->bytes==saved);
        grid.length=0;
        cs.groups[0]=150;
        v=buffer(kernel==NeckMorph?8193:4097,stride);
        CHECK(!ef::run_small(kernel,cs));
    }
    // Mimino's brow programs. A zero head weight leaves the neck offset of
    // the mapped body triangle, exact for these binary fractions.
    for (auto kernel:{Brow16,Brow40}) {
        const unsigned stride=kernel==Brow16?16:40;
        ef::Compute cs;
        cs.groups={1,1,1};
        cs.params[0]=1;cs.params[1]=0;cs.params[2]=1;cs.params[3]=1;
        cs.cb[0]=buffer(16,16);
        const ef::u32 skinned=33;
        std::memcpy(cs.cb[0].write().data()+76,&skinned,4);
        cs.inputs[1]=buffer(3,16);cs.inputs[2]=buffer(3,16);
        put(cs.inputs[1],0,{1.25f,0,0,0});put(cs.inputs[1],1,{0,.5f,0,0});put(cs.inputs[1],2,{0,0,2,0});
        put(cs.inputs[2],0,{1,0,0,0});put(cs.inputs[2],2,{0,0,1,0});
        cs.inputs[3]=buffer(1,64);
        const ef::u32 tri[3]{0,1,2};
        const float bary[3]{.5f,.25f,.25f};
        std::memcpy(cs.inputs[3].write().data(),tri,12);
        std::memcpy(cs.inputs[3].write().data()+16,bary,12);
        auto &v=cs.uav[5];
        v=buffer(3,stride);
        std::fill(v.data->bytes->begin(),v.data->bytes->end(),0x55);
        put(v,0,{.1f,-.05f,1.5f,7});put(v,2,{0,0,0,9});
        const auto before=v.record();
        CHECK(ef::run_small(kernel,cs));
        CHECK((get(v,0)==Point{.1f+.125f,-.05f+.125f,1.5f+.25f,7}));
        CHECK((get(v,2)==Point{.125f,.125f,.25f,9}));
        for (size_t i=0;i<3;++i)
            CHECK(!std::memcmp(v.read().data()+i*stride+12,before.read().data()+i*stride+12,stride-12));
        // A posed brow without a head pose this frame stays as it is.
        cs.params[2]=0;cs.params[3]=0;
        const ef::u32 posed=0;
        std::memcpy(cs.cb[0].write().data()+76,&posed,4);
        auto saved=*v.data->bytes;
        CHECK(ef::run_small(kernel,cs) && *v.data->bytes==saved);
        // The packed frame is re-encoded under a head weight: Vulkan only.
        cs.params[1]=1.2f;
        CHECK(ef::run_small(kernel,cs)==(kernel==Brow40) && *v.data->bytes==saved);
        cs.params[1]=0;
        const ef::u32 outside[3]{0,1,3};
        std::memcpy(cs.inputs[3].write().data(),outside,12);
        CHECK(!ef::run_small(kernel,cs) && *v.data->bytes==saved);
    }
}
