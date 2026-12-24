#include "core_kernels.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace ef {
namespace {
struct Invalid { const char *reason=nullptr; };
struct Buffer {
    const View &v;
    std::span<const unsigned char> bytes;
    std::span<unsigned char> output;
    explicit Buffer(const View &view, bool rw = false): v(view) {
        // ShapeKeyLoader accumulates several deltas into the same vertex.
        // Detach once before taking either span so reads see prior writes.
        if (rw) { output=v.write(); bytes=output; }
        else bytes=v.read();
    }
    Buffer(const View &view,InstanceWindow *window):v(view),bytes(window?window->read(view):view.read()) {}
    template<class T> T at(size_t i) const {
        if (i >= bytes.size()/sizeof(T)) throw Invalid{};
        T value;
        memcpy(&value,bytes.data()+i*sizeof(T),sizeof(T));
        return value;
    }
    template<class T> void put(size_t i, T value) {
        if (i>=output.size()/sizeof(T)) throw Invalid{};
        memcpy(output.data()+i*sizeof(T),&value,sizeof(T));
    }
    u32 index(size_t i) const {
        if (v.data && (v.data->format == "r16_uint" || v.data->stride == 2)) return at<uint16_t>(i);
        return at<u32>(i);
    }
    float delta(size_t i) const {
        if (v.data && v.data->format == "r16_float") {
            const u32 h = at<uint16_t>(i);
            const auto e = (h >> 10) & 31, m = h & 1023;
            if (e == 31) throw Invalid{};
            return (h & 32768 ? -1.f : 1.f) * std::ldexp(float(e ? 1024+m : m), e ? int(e)-25 : -24);
        }
        return at<float>(i);
    }
};

u32 positive(float x,const char *reason=nullptr) {
    if (!(x >= 0 && x < 4294967296.0f)) throw Invalid{reason};
    return static_cast<u32>(x);
}

} // namespace

// Draw packets can hold an older pose. Only reuse an allocation after all
// those owners have left. Keep the full logical length and zero tail.
void recycle_palette(Data &dst,PaletteSpare &spare) {
    auto &bytes=dst.bytes;
    constexpr size_t budget=4u<<20;
    if (!bytes || bytes->size()>budget || dst.zeroFrom>=bytes->size()) return;
    // View::write drops this private snapshot before checking shared bytes.
    if (dst.recorded.use_count()==1) dst.recorded.reset();
    if (bytes.use_count()==1) return;
    const auto prefix=dst.zeroFrom;
    auto available=[&](const auto &slot) {
        return slot.bytes.use_count()==1 && slot.bytes->size()==bytes->size();
    };
    auto &slot=spare.recent;
    if (!available(slot)) {
        if (available(spare.older)) std::swap(slot,spare.older);
        else {
            // Neither pose can be written. Let View::write detach as usual
            // and remember the last two candidates, newest first.
            if (slot.bytes && slot.bytes->size()<=budget-bytes->size())
                spare.older=std::move(slot);
            else spare.older={};
            slot={bytes,prefix};
            return;
        }
    }
    std::memcpy(slot.bytes->data(),bytes->data(),prefix);
    if (slot.prefix>prefix) {
        std::fill(slot.bytes->begin()+prefix,slot.bytes->begin()+slot.prefix,0);
    }
    bytes.swap(slot.bytes);
    slot.prefix=prefix;
}

bool pose_config(std::span<const unsigned char> config,std::span<unsigned char> output,bool rolling,
                 u32 current,u32 rows,size_t target) {
    const size_t length=rolling?InstanceWindow::size:64;
    if (config.size()<length || output.size()<length) return false;
    copy_mapped(output.data(),config.data(),length);
    if (rolling) for (size_t i=0;i<2;++i) {
        u32 value;
        memcpy(&value,output.data()+80+4*i,sizeof(value));
        if (value>=1536) value=current+(i?rows:0);
        const auto at=target+80+4*i;
        if (at+sizeof(value)>output.size()) return false;
        memcpy(output.data()+at,&value,sizeof(value));
    }
    return true;
}

namespace {
// Validate both poses and the entire remap before acquiring the writable
// view. The compute fallback and subsequent draws share this palette.
std::string_view import_bones(Compute &c,InstanceWindow *window,bool rolling,BoneImport *selection) {
    constexpr size_t row=16,matrix=3*row;
    auto param=[&](size_t i){return size_t(positive(c.params[i],"invalid-parameter"));};
    const auto n=std::min(param(1),size_t(c.groups[0])*64);
    if (!n) return {};

    if (!c.cb[0].data) return "missing-config";
    Buffer config(c.cb[0],rolling?window:nullptr);
    const size_t index=param(4)*4;
    if (config.bytes.empty()) return "unreadable-config";
    if (index+(rolling?2:3)>config.bytes.size()/sizeof(u32)) return "config-range";
    struct Pose {size_t input,output;bool history;};
    std::array<Pose,2> poses;
    size_t count=0;
    for (size_t side=0;side<2;++side) {
        if (selection && !(selection->requested&(1u<<side))) continue;
        const auto from=rolling?config.at<u32>(index+side):
            positive(config.at<float>(index+side+1),side?"history-offset":"current-offset");
        if (rolling && from<1536) continue;
        const auto input=(size_t(from)+(rolling?3:4))*row;
        if (!rolling && side && from==positive(config.at<float>(index+1),"current-offset")) continue;
        poses[count++]={input,(param(5)+side*param(6)+param(0)*3)*row,side!=0};
    }
    if (!count) return {};
    const auto &dst=c.uav[0];
    if (!dst.data) return "missing-target";
    if (dst.data->mapped) return "read-only-target";
    const auto capacity=dst.read().size();
    if (!capacity) return "unavailable-target";
    // The output is laid out current then history, but the two source
    // offsets can be in either order. Only separate them on a failed check.
    const auto end=poses[count-1].output+n*matrix;
    if (end>capacity) {
        const bool current=!poses[0].history && poses[0].output+n*matrix>capacity;
        return current?"current-target-range":"history-target-range";
    }
    if (rolling && !c.inputs[0].data) return "missing-source";
    const auto src=rolling?c.inputs[0].read():config.bytes;
    if (src.empty()) return "unreadable-source";
    const bool remapped=param(2)!=0;
    auto base=std::max(poses[0].input,poses[count-1].input);
    const auto required=(remapped?1:n)*matrix;
    if (base+required>src.size()) {
        u32 shortLanes=0;
        size_t valid=0;
        for (size_t i=0;i<count;++i) {
            if (poses[i].input+required>src.size()) shortLanes|=poses[i].history?2u:1u;
            else poses[valid++]=poses[i];
        }
        if (selection) selection->shortSource=shortLanes;
        // Never read outside the descriptor or import a partial matrix.
        // With both lanes requested, a valid dynamic source must remain.
        if (!rolling || !selection || !selection->keepPrior || (!valid && selection->requested==3))
            return shortLanes&1?"current-source-range":"history-source-range";
        if (!valid) return {};
        count=valid;
        base=poses[0].input;
    }

    // Keep one thread group's worth of runs inline. Only larger fragmented
    // remaps need an allocation, shared by the current and previous pose.
    struct Run {size_t start,length;};
    std::array<Run,64> local;
    std::span<Run> runs=local;
    std::unique_ptr<Run[]> extra;
    size_t used=0;
    if (remapped) {
        if (!c.inputs[1].data) return "missing-remap";
        Buffer remap(c.inputs[1]);
        if (remap.bytes.empty()) return "unreadable-remap";
        const bool small=remap.v.data->format=="r8_uint";
        const bool half=remap.v.data->format=="r16_uint" || remap.v.data->stride==2;
        if (n>remap.bytes.size()/(small?1:half?2:4)) return "remap-range";
        const auto available=(src.size()-base)/matrix;
        for (size_t i=0;i<n;++i) {
            const size_t bone=small?remap.at<uint8_t>(i):half?remap.at<uint16_t>(i):remap.at<u32>(i);
            if (bone>=available) {
                const bool current=!poses[0].history && poses[0].input+(bone+1)*matrix>src.size();
                return current?"current-remap-range":"history-remap-range";
            }
            if (used && runs[used-1].start+runs[used-1].length==bone*matrix) {
                runs[used-1].length+=matrix;
                continue;
            }
            if (used==runs.size()) {
                extra=std::make_unique_for_overwrite<Run[]>(n);
                std::copy_n(runs.data(),used,extra.get());
                runs={extra.get(),n};
            }
            runs[used++]={bone*matrix,matrix};
        }
    } else runs[used++]={0,n*matrix};

    const auto written=std::max(dst.data->zeroFrom,dst.offset+poses[count-1].output+n*matrix);
    if (selection && selection->spare && !dst.offset && !dst.length)
        recycle_palette(*dst.data,*selection->spare);
    auto output=dst.write();
    for (size_t side=0;side<count;++side) {
        const auto pose=poses[side];
        auto *target=output.data()+pose.output;
        size_t copied=0;
        for (const auto &run:runs.first(used)) {
            copy_mapped(target+copied,src.data()+pose.input+run.start,run.length);
            copied+=run.length;
        }
        if (c.params[3]!=1.f) for (size_t i=0;i<copied;i+=row) {
            float values[4];
            memcpy(values,target+i,row);
            for (float &v:values) v*=c.params[3];
            memcpy(target+i,values,row);
        }
    }
    dst.data->zeroFrom=written;
    if (selection) for (size_t i=0;i<count;++i) selection->written|=poses[i].history?2u:1u;
    return {};
}
}

CoreKernel core_kernel(const std::filesystem::path &source) {
    auto name = source.filename().wstring();
    std::transform(name.begin(),name.end(),name.begin(),::towlower);
    if (name==L"mergedskeleton_bonedatainitializer.hlsl") return CoreKernel::InitializeBones;
    if (name==L"mergedskeleton_bonedataimporter_rollingbuffer.hlsl") return CoreKernel::ImportRolling;
    if (name==L"mergedskeleton_bonedataimporter_constantbuffer.hlsl") return CoreKernel::ImportConstant;
    if (name==L"mergedskeleton_instanceconfigoverrider_rollingbuffer.hlsl") return CoreKernel::ConfigRolling;
    if (name==L"mergedskeleton_instanceconfigoverrider_constantbuffer.hlsl") return CoreKernel::ConfigConstant;
    if (name==L"skapekeysetter.hlsl" || name==L"shapekeysetter.hlsl") return CoreKernel::SetShape;
    if (name==L"shapekeyloader.hlsl") return CoreKernel::LoadShape;
    if (name==L"shapekeydequantizer.hlsl") return CoreKernel::DequantizeShape;
    if (name==L"shapekeyedpositioncopier.hlsl") return CoreKernel::CopyPosition;
    return CoreKernel::Unknown;
}

// The script compiler resolves the kernel once. Native rigs call the same
// implementation directly without constructing a synthetic shader path.
bool core_dispatch(CoreKernel kernel,Compute &c,InstanceWindow *window,std::string_view *reason,BoneImport *selection) {
    if (reason) *reason={};
    if (selection) selection->written=selection->shortSource=0;
    const auto &p = c.params;
    auto x = [&](size_t i){ return positive(p[i]); };
    try {
        if (!c.groups[0] || !c.groups[1] || !c.groups[2]) return true;
        if (kernel==CoreKernel::InitializeBones) {
            const auto prior=c.uav[0].data?c.uav[0].data->zeroFrom:SIZE_MAX;
            Buffer out(c.uav[0],true);
            const auto n = std::min<size_t>(size_t(c.groups[0])*64, out.bytes.size()/48);
            static constexpr float identity[]{1,0,0,0, 0,1,0,0, 0,0,1,0};
            for (size_t i=0;i<n;++i) memcpy(out.output.data()+i*sizeof(identity),identity,sizeof(identity));
            if (n) out.v.data->zeroFrom=std::max(prior,out.v.offset+n*48);
        } else if (kernel==CoreKernel::ImportRolling || kernel==CoreKernel::ImportConstant) {
            const auto issue=import_bones(c,window,kernel==CoreKernel::ImportRolling,selection);
            if (reason) *reason=issue;
            return issue.empty();
        } else if (kernel==CoreKernel::ConfigRolling || kernel==CoreKernel::ConfigConstant) {
            const bool rolling=kernel==CoreKernel::ConfigRolling;
            Buffer config(c.cb[0],rolling?window:nullptr), dst(c.uav[0],true);
            const size_t first=size_t(x(1))*16;
            if (config.bytes.size()<first) throw Invalid{};
            return pose_config(config.bytes.subspan(first),dst.output,rolling,rolling?x(0):0,rolling?x(3):0,
                               rolling?size_t(x(2))*16:0);
        } else if (kernel==CoreKernel::SetShape) {
            Buffer values(c.uav[3],true);
            values.put<float>(size_t(x(0))+x(0)/127,p[1]);
        } else if (kernel==CoreKernel::LoadShape) {
            Buffer config(c.inputs[0]), ids(c.inputs[1]), offsets(c.inputs[2]), values(c.uav[3]), dst(c.uav[0],true);
            size_t batch=x(0), base=(2+batch*33)*4, start=config.at<u32>(base);
            size_t idStride=ids.v.data ? std::max(1u,ids.v.data->stride/4) : 1;
            size_t deltaStride=offsets.v.data ? std::max(1u,offsets.v.data->stride/4) : 1;
            for (size_t i=0;i<127;++i) {
                auto value=values.at<float>(batch*128+i);
                if (!value) continue;
                const auto begin=config.at<u32>(base+4+i);
                auto end=std::min<size_t>(config.at<u32>(base+5+i),size_t(c.groups[0])*32);
                for (size_t j=begin;j<end;++j) {
                    size_t index=ids.index((start+j)*idStride);
                    for (size_t k=0;k<3;++k) {
                        float delta=offsets.delta(((start+j)*3+k)*deltaStride)*value*config.at<float>(k);
                        if (!(delta >= -2147483648.f && delta < 2147483648.f)) throw Invalid{};
                        auto quantized = int32_t(std::nearbyint(delta));
                        dst.put<u32>(index*3+k,dst.at<u32>(index*3+k)+static_cast<u32>(quantized));
                    }
                }
            }
        } else if (kernel==CoreKernel::DequantizeShape || kernel==CoreKernel::CopyPosition) {
            const bool convert=kernel==CoreKernel::DequantizeShape;
            Buffer positions(c.inputs[convert?1:0]), cfg(c.inputs[0]), deltas(c.uav[0]), dst(c.uav[convert?2:0],true);
            size_t n=std::min<size_t>(x(1),size_t(c.groups[0])*64);
            if (x(2)<3 || x(3)<3 || n>dst.bytes.size()/12) throw Invalid{};
            for (size_t i=x(0);i<size_t(x(0))+n;++i) for (size_t k=0;k<3;++k) {
                float v=positions.at<float>(i*x(2)+k);
                if (convert) v+=float(deltas.at<int32_t>(i*3+k))*cfg.at<float>(4+k);
                dst.put<float>(i*x(3)+k,v);
            }
        } else return false;
        return true;
    } catch (Invalid invalid) {
        if (reason && invalid.reason) *reason=invalid.reason;
        return false;
    }
}
} // namespace ef
