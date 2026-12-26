#include "small_kernels.h"
#include "head_field.h"
#include "brow_field.h"
#include "shape_key.h"
#include "weighted_bones.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace ef {
// Only specialize the reviewed programs. Matching a filename is unsafe:
// two Mods can call different programs by the same name. Whitespace and
// line comments may differ. Any change in the computation uses Vulkan.
SmallKernel recognize_kernel(std::string_view s) {
    uint64_t h=14695981039346656037ull;
    for (size_t i=0;i<s.size();++i) {
        if (s[i]=='/' && i+1<s.size() && s[i+1]=='/') {
            auto end=s.find('\n',i);
            if (end==s.npos) break;
            i=end;continue;
        }
        if (s[i]==' ' || s[i]=='\t' || s[i]=='\r' || s[i]=='\n') continue;
        h=(h^static_cast<unsigned char>(s[i]))*1099511628211ull;
    }
    switch(h) {
    case 0x8ae08df12b30ba48ull: return SmallKernel::TextLayout;
    case 0xd08f0d46ea461137ull: return SmallKernel::WeightedBones;
    case 0x841ce14b52c275d0ull: return SmallKernel::PositionDelta;
    // Equivalent structured and typed variants with an unsigned t52 index.
    case 0x19e8bf092a1ed052ull:
    case 0x7398c290533cad37ull: return SmallKernel::SparsePositionDelta;
    case 0xb65014fd016a80b2ull: return SmallKernel::Face;
    case 0x809c2fc0bdb071e4ull: return SmallKernel::Height;
    case 0x0ca8729f5e4fa4f3ull: return SmallKernel::HeightSelected;
    case 0x7aa8a69433208f91ull: return SmallKernel::HeightRows;
    case 0x6344b1cc401f9efdull: return SmallKernel::HeightRows245;
    case 0x94821f15e7a2015dull: return SmallKernel::Hide;
    case 0xaa6ef394125c1fc2ull: return SmallKernel::Owner;
    case 0x8b512770452e5e91ull: return SmallKernel::OwnerOffset;
    case 0xa4d1ff8b7cee77f9ull: return SmallKernel::OwnerSelect;
    case 0x54477ff739362acbull: return SmallKernel::SelectedMorph;
    case 0x88ad643830416223ull: return SmallKernel::SelectedMorph40;
    case 0xe9072335734d90f3ull: return SmallKernel::NeckMorph;
    // HeadField at t2 with row 0, or t114 with rows 245 and 246.
    // These fingerprints include the expanded interpolation function.
    case 0x2866dba8e2048236ull: // Kay, one untouched word after position
    case 0x4516ae4b96b752ecull: return SmallKernel::Head16;
    case 0xb764b162f8e25640ull: // Kay, seven untouched words
    case 0x9c4c5a66072b296aull:
    case 0x060f58213809555cull: return SmallKernel::Head40;
    case 0xa303fa7613dac1e9ull:
    case 0x2baa1e1140801927ull: return SmallKernel::HeadHigh16;
    case 0xfc620b41d9eb35f9ull:
    case 0xac23c485e9e0293full: return SmallKernel::HeadHigh40;
    // Mimino's BrowDeform with its analytic head field (16 and 40 bytes).
    // Brow.hlsl (24 bytes) uses the Vulkan path with paired vec3 packing.
    case 0xf43289acabcee899ull: return SmallKernel::Brow16;
    case 0x82af6e3ede3e492full: return SmallKernel::Brow40;
    default:return SmallKernel::None;
    }
}
static u32 as_uint(float x) {
    return x>=0 && x<4294967296.f ? static_cast<u32>(x) : 0;
}

// Match one of 32 spatial records without a queue round trip. The short
// camera layout shares its current camera with the previous-frame test.
static bool select_owner(Compute &cs) {
    const auto config=cs.cb[0].read(), camera=cs.cb[1].read(), records=cs.inputs[1].read();
    const bool shortCamera=cs.params[4]==45;
    if (config.size()<10*16 || camera.size()<(shortCamera?45:82)*16 ||
        records.size()<32*6*16 || cs.uav[6].size()<4*16) return false;
    const auto dst=cs.uav[6].write();
    if (dst.size()<4*16) return false;
    auto matches=[](const unsigned char *a,const unsigned char *b) {
        float x[3],y[3];
        memcpy(x,a,12);memcpy(y,b,12);
        float sum=0;
        for (int i=0;i<3;++i) sum+=(x[i]-y[i])*(x[i]-y[i]);
        return sum<1e-6f;
    };
    memset(dst.data(),0,4*16);
    for (unsigned slot=0;slot<32;++slot) {
        const auto *row=records.data()+slot*6*16;
        float frame;
        memcpy(&frame,row+12,4);
        const auto age=cs.params[1]-frame;
        if (!(age>=0 && age<=1)) continue;
        if (!matches(config.data()+(age==0?3:9)*16,row) ||
            !matches(camera.data()+(age==0 || shortCamera?44:81)*16,row+16)) continue;
        const float owned=1;
        memcpy(dst.data(),&owned,4);
        memcpy(dst.data()+4,row+28,4);
        memcpy(dst.data()+16,row+32,48);
        break;
    }
    return true;
}

bool run_small(SmallKernel kernel,Compute &cs) {
    if (kernel==SmallKernel::None || kernel==SmallKernel::TextLayout) return false;
    if (!cs.groups[0] || !cs.groups[1] || !cs.groups[2]) return true;
    if (kernel==SmallKernel::WeightedBones) return weighted_bones(cs);
    if (kernel==SmallKernel::PositionDelta || kernel==SmallKernel::SparsePositionDelta)
        return cs.groups[1]==1 && cs.groups[2]==1 &&
               apply_shape_key(cs.uav[5],cs.inputs[50],cs.inputs[51],cs.params[88*4],size_t(cs.groups[0])*64,
                               kernel==SmallKernel::SparsePositionDelta?&cs.inputs[52]:nullptr);
    if (kernel==SmallKernel::Head16) return transform_head(HeadLayout::Packed16,cs);
    if (kernel==SmallKernel::Head40) return transform_head(HeadLayout::Packed40,cs);
    if (kernel==SmallKernel::HeadHigh16) return transform_head(HeadLayout::HighSlots16,cs);
    if (kernel==SmallKernel::HeadHigh40) return transform_head(HeadLayout::HighSlots40,cs);
    if (kernel==SmallKernel::Brow16) return deform_brow(BrowLayout::Frame16,cs);
    if (kernel==SmallKernel::Brow40) return deform_brow(BrowLayout::Config40,cs);
    if (kernel==SmallKernel::OwnerSelect) return select_owner(cs);
    if (kernel==SmallKernel::NeckMorph) return transform_head(HeadLayout::Neck16,cs);
    if (kernel==SmallKernel::SelectedMorph || kernel==SmallKernel::SelectedMorph40) {
        const auto selected=cs.inputs[1].read();
        float flags[2];
        if (selected.size()<sizeof(flags) || !cs.uav[5].data || cs.uav[5].data->mapped || !cs.uav[5].size()) return false;
        memcpy(flags,selected.data(),sizeof(flags));
        if (flags[0]==0 || flags[1]==0) return true;
        return transform_head(kernel==SmallKernel::SelectedMorph?HeadLayout::Selected16:HeadLayout::Selected40,cs);
    }
    const bool owner=kernel==SmallKernel::Owner || kernel==SmallKernel::OwnerOffset;
    auto &output=cs.uav[owner?6:0];
    if (!output.data || output.data->mapped || output.read().empty()) return false;
    auto *dst=output.write().data();
    auto size=output.size()/16;
    const auto *p=cs.params.data();
    if (kernel==SmallKernel::Hide) {
        auto row=size_t(as_uint(p[0]))*16;
        for (auto i:{0,1,2,6,7,8}) if (row+i<size) memset(dst+(row+i)*16,0,12);
    } else {
        auto cfg=cs.cb[0].read();
        if (cfg.size()<256) return false;
        if (owner || kernel==SmallKernel::Face) {
            auto bones=cs.inputs[0].read();
            const auto row=owner ? size_t(as_uint(p[0])&31)*6 : size_t(as_uint(p[1]));
            if (row+(owner?5:3)>size) return true;
            u32 base=0;
            if (kernel==SmallKernel::OwnerOffset) base=as_uint(p[4]);
            else memcpy(&base,cfg.data()+80,4);
            const auto entry=uint64_t(base)+3ull*(1ull+as_uint(p[2]));
            alignas(16) float matrix[12]{};
            bool valid=entry+3<=bones.size()/16 && (!owner || (base>=1533 && p[3]!=0));
            if (valid) {
                // Only three float4 rows, even for a multi-megabyte palette.
                copy_mapped(matrix,bones.data()+entry*16,sizeof(matrix));
                for (auto &v:matrix) v=owner?v/p[3]:v*p[0];
            }
            auto *out=dst+row*16;
            if (owner) {
                auto camera=cs.cb[1].read();
                if (camera.size()<45*16) return false;
                const float *m=matrix;
                float determinant=m[0]*(m[5]*m[10]-m[6]*m[9])-m[1]*(m[4]*m[10]-m[6]*m[8])+m[2]*(m[4]*m[9]-m[5]*m[8]);
                float flag=valid && std::isfinite(determinant) && std::abs(determinant)>=1e-6f &&
                    std::isfinite(m[3]) && std::isfinite(m[7]) && std::isfinite(m[11]) ? 1.f:0.f;
                memcpy(out,cfg.data()+48,12);
                memcpy(out+12,p+1,4);
                memcpy(out+16,camera.data()+44*16,12);
                memcpy(out+28,&flag,4);
                out+=32;
            }
            memcpy(out,matrix,sizeof(matrix));
        } else {
            if (kernel==SmallKernel::HeightRows245) p+=245*4;
            bool many=kernel==SmallKernel::HeightRows || kernel==SmallKernel::HeightRows245;
            auto n=std::min({many?size_t(as_uint(p[1])):size_t(16),size_t(cs.groups[0])*16,size,cfg.size()/16});
            float scale=p[0];
            if (kernel==SmallKernel::HeightSelected) {
                auto selected=cs.inputs[1].read();
                float flag=0;
                if (selected.size()>=4) memcpy(&flag,selected.data(),4);
                if (!flag) scale=1;
            }
            copy_mapped(dst,cfg.data(),n*16);
            for (size_t i=0;i<n;++i) if(i%16<3 || (i%16>=6 && i%16<9)) {
                float v[3];
                memcpy(v,dst+i*16,sizeof(v));
                for (auto &axis:v) axis*=scale;
                memcpy(dst+i*16,v,sizeof(v));
            }
        }
    }
    return true;
}
}
