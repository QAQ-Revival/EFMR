#include "context.h"
#include "texel_format.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <ostream>
#include <sstream>

namespace ef {
namespace {
struct OutputRange { View target; size_t offset, size; const Register *repack{}; };

// Preserve the number of records seen by GetDimensions and the unused
// bytes in each record, in both directions. Typed views use their VkFormat.
void copy_records(unsigned char *dst,u32 dstStride,const unsigned char *src,u32 srcStride,size_t count,bool paired) {
    // Only reflected pairs of vec3 have both a packed stride and an
    // interior gap. GetDimensions still sees one record per pair.
    if (paired) {dstStride/=2;srcStride/=2;count*=2;}
    const auto width=std::min(dstStride,srcStride);
    for (size_t i=0;i<count;++i) {
        memcpy(dst,src,width);
        if (dstStride>width) memset(dst+width,0,dstStride-width);
        dst+=dstStride;src+=srcStride;
    }
}
static bool texture_type(VkDescriptorType type) {
    return type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
           type==VK_DESCRIPTOR_TYPE_SAMPLER;
}
}

bool Kernels::Impl::dispatch(const std::filesystem::path &path,Compute &cs) {
    cs.iterations.completed=false;
    if (lost || !queue || path.empty()) return false;
    for (auto n:cs.groups) if (n>65535) return false;
    auto [it,created]=paths.try_emplace(path);
    if (created) {
        const auto firstUse=Clock::now();
        std::string source;
        if (!include_file(path,source,0)) {
            *log<<"Could not read compute shader "<<path.filename().string()<<std::endl;
            return false;
        }
        auto &compiled=program(std::move(source),false);
        stats.firstUseNs+=elapsed(firstUse);
        if (!compiled.pipeline) {
            *log<<"Could not make compute pipeline "<<path.filename().string()<<" "<<compiled.error<<std::endl;
            return false;
        }
        it->second=&compiled;
    }
    if (!it->second || !it->second->pipeline) return false;
    auto &k=*it->second;
    if (k.small==SmallKernel::TextLayout) {
        const auto &font=cs.inputs[100];
        if (font.data && !font.viewFormat && !font.data->texture && !font.data->gamePixels && !font.data->file.empty()) {
            auto atlas=ensure_image(font.data,false);
            if (atlas && atlas->glyphs && layout_text(cs,*atlas->glyphs)) {++stats.small;return true;}
        }
    } else if (k.small!=SmallKernel::None) {
        const bool done=run_small(k.small,cs);
        if (k.small==SmallKernel::WeightedBones) ++(done?stats.cpuWeighted:stats.gpuWeighted);
        if (head_field_kernel(k.small)) ++(done?stats.cpuHead:stats.gpuHead);
        if (k.small==SmallKernel::PositionDelta || k.small==SmallKernel::SparsePositionDelta) {
            ++(done?stats.cpuShape:stats.gpuShape);
            if (done && !cs.params[88*4]) ++stats.zeroShape;
        }
        if (done) {++stats.small;return true;}
    }
    const auto &bindings=k.slots.bindings;
    std::vector<VkDescriptorImageInfo> images(bindings.size());
    for (size_t i=0;i<bindings.size();++i)
        if (texture_type(bindings[i].type) && !image_binding(bindings[i],cs,images[i])) {
            if (reported.emplace(path,bindings[i].binding).second)
                *log<<"Image binding failed: "<<path.filename().string()<<" "<<bindings[i].binding<<std::endl;
            return false;
        }
    std::vector<VkDescriptorBufferInfo> infos;
    std::vector<DispatchInput> inputs;
    std::vector<OutputRange> outputs;
    ++serial;
    size_t cursor=0;
    for (auto &r:bindings) {
        if (texture_type(r.type)) {infos.emplace_back();inputs.emplace_back();continue;}
        View v;
        if (r.binding>=192 && r.binding<208) v=cs.uav[r.binding-192];
        else if (r.binding>=32 && r.binding<160) v=cs.inputs[r.binding-32];
        else if (r.binding<16) v=cs.cb[r.binding];
        else return false;
        auto data=r.binding==15?std::span<const unsigned char>(reinterpret_cast<const unsigned char *>(cs.params.data()),sizeof(cs.params)):v.read();
        if (r.binding>=192 && (data.empty() || v.data->mapped)) return false;
        // A constant block can occupy a small window in a much larger
        // resource. A separate SRV of that resource still sees its full range.
        if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && r.size && data.size()>r.size) {
            stats.trimmedBytes+=data.size()-r.size;
            data=data.first(r.size);
        }
        size_t length=std::max<size_t>(data.size(),r.size);
        u32 packed=0;
        if (r.gappedStride && r.packedStride && v.data && v.data->stride==r.packedStride &&
            data.size()%r.packedStride) return false;
        if (r.packedStride && v.data && v.data->stride==r.packedStride && data.size()>=r.packedStride) {
            packed=r.packedStride;
            length=data.size()/packed*r.stride;
            ++stats.repacked;
        } else if (r.gappedStride && v.data && v.data->stride && v.data->stride!=r.stride &&
                   reported.emplace(path,r.binding).second) {
            *log<<"Compute record layout mismatch "<<path.filename().string()<<" binding="<<r.binding
                <<" dataStride="<<v.data->stride<<" shaderStride="<<r.stride<<" unpadded="<<r.gappedStride<<std::endl;
        }
        if (!length) length=std::max<size_t>(16,r.stride);
        if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && length>65536) return false;
        const bool alternates=cs.iterations.count && r.binding==32+cs.iterations.input;
        if (!alternates && !packed && r.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && r.binding>=32 && r.binding<160 &&
            length==data.size()) {
            auto buffer=resident(v,data);
            if (!buffer) buffer=sparse_input(v,data);
            if (buffer) {
                infos.push_back({buffer,0,length});
                inputs.emplace_back();
                continue;
            }
        }
        infos.push_back({nullptr,cursor,length});
        inputs.push_back({data,packed,v.data && v.data->mapped});
        if (r.binding>=192) outputs.push_back({v,cursor,data.size(),packed?&r:nullptr});
        cursor+=(length+255)&~size_t(255);
    }
    // When the source windows already have the shader layout, compare them
    // before touching the mapped scratch allocation. A cache miss still
    // saves the initial UAV before a shader can modify even one byte.
    const bool candidate=k.slots.replayable && outputs.size()==1 && cursor<=(1u<<20);
    const auto index=candidate?size_t(std::find_if(bindings.begin(),bindings.end(),
        [](const auto &b){return b.binding>=192;})-bindings.begin()):SIZE_MAX;
    bool prepared=false;
    if (candidate && !cs.iterations.count) {
        if (auto cached=recent.direct(k.pipeline,cs.groups,infos,inputs,cursor,index,k.parameters)) {
            prepared=true;
            ++stats.comparisons;
            if (!cached->bytes.empty()) {
                const auto &out=outputs.front();
                if (cached->bytes.size()!=out.size) return false;
                if (!cached->changed.empty()) {
                    auto dst=out.target.write();
                    if (dst.size()!=out.size) return false;
                    for (auto [begin,length]:cached->changed) {
                        std::memcpy(dst.data()+begin,cached->bytes.data()+begin,length);
                        stats.replayBytes+=length;
                    }
                }
                ++stats.directReplays;
                ++stats.replays;
                return true;
            }
        }
    }
    if (cursor && !allocate(cursor)) return false;
    clear_views();
    views.resize(bindings.size());
    std::vector<VkWriteDescriptorSet> writes;
    for (size_t i=0;i<bindings.size();++i) {
        auto &r=bindings[i];
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=k.set;w.dstBinding=r.binding;w.descriptorCount=1;w.descriptorType=r.type;
        if (texture_type(r.type)) {
            w.pImageInfo=&images[i];writes.push_back(w);continue;
        }
        auto &info=infos[i];
        if (info.buffer) {
            w.pBufferInfo=&info;
            writes.push_back(w);
            continue;
        }
        info.buffer=scratch;
        auto *dst=mapped+info.offset;
        const auto &[bytes,packed,deviceMapped]=inputs[i];
        stats.inputBytes+=bytes.size();
        if (packed) copy_records(dst,r.stride,bytes.data(),packed,bytes.size()/packed,r.gappedStride!=0);
        else {
            if (deviceMapped && !bytes.empty()) copy_mapped(dst,bytes.data(),bytes.size());
            else if (!bytes.empty()) memcpy(dst,bytes.data(),bytes.size());
            if (info.range>bytes.size()) memset(dst+bytes.size(),0,info.range-bytes.size());
        }
        if (r.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || r.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
            if (r.binding<32 || (r.binding>=160 && r.binding<192)) return false;
            const auto &v=r.binding>=192?cs.uav[r.binding-192]:cs.inputs[r.binding-32];
            if (!v.data) return false;
            VkBufferViewCreateInfo vi{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
            vi.buffer=scratch;vi.offset=info.offset;vi.range=info.range;
            vi.format=compute_texel_format(*v.data,r);
            if (vi.format==VK_FORMAT_UNDEFINED || CreateBufferView(d,&vi,nullptr,&views[i])!=VK_SUCCESS) return false;
            w.pTexelBufferView=&views[i];
        } else w.pBufferInfo=&info;
        writes.push_back(w);
    }
    u32 steps=1;
    if (cs.iterations.count && outputs.size()==1) if (auto read=reverse_bindings(k,cs,writes,infos,cursor)) {
        const auto &a=cs.inputs[cs.iterations.input];
        outputs.push_back({a,size_t(infos[*read].offset),a.size()});
        steps=cs.iterations.count;
    }
    const bool remember=candidate && outputs.size()==1;
    bool reused=false;
    if (remember && !prepared) {
        ++stats.comparisons;
        reused=recent.prepare(k.pipeline,cs.groups,infos,scratch,mapped,cursor,index,k.parameters);
    }
    if (reused) ++stats.replays;
    else {
        if (!submit(k,cs,writes,steps)) return false;
        if (remember) recent.complete(k.pipeline,mapped);
    }
    if (outputs.empty()) return true;
    const auto readback=Clock::now();
    for (auto &o:outputs) {
        auto dst=o.target.write();
        if (dst.size()!=o.size) return false;
        if (o.repack) {
            const auto &r=*o.repack;
            copy_records(dst.data(),r.packedStride,mapped+o.offset,r.stride,o.size/r.packedStride,r.gappedStride!=0);
        } else memcpy(dst.data(),mapped+o.offset,o.size);
        stats.readbackBytes+=o.size;
    }
    stats.readbackNs+=elapsed(readback);
    if (steps>1) {
        cs.iterations.completed=true;
        ++stats.batches;
        stats.mergedDispatches+=steps-1;
    }
    return true;
}

bool Kernels::Impl::begin() {
    if (lost || !queue || ResetCommandPool(d,pool,0)!=VK_SUCCESS) return false;
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return BeginCommandBuffer(cmd,&info)==VK_SUCCESS;
}
bool Kernels::Impl::finish(uint64_t &waitNs) {
    if (EndCommandBuffer(cmd)!=VK_SUCCESS || ResetFences(d,1,&fence)!=VK_SUCCESS) return false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;
    const auto start=Clock::now();
    if (QueueSubmit(queue,1,&submit,fence)!=VK_SUCCESS) {lost=true;return false;}
    stats.submitNs+=elapsed(start);
    const auto waiting=Clock::now();
    const auto result=WaitForFences(d,1,&fence,VK_TRUE,UINT64_MAX);
    waitNs+=elapsed(waiting);
    if (result!=VK_SUCCESS) lost=true;
    return !lost;
}

bool Kernels::Impl::submit(Kernel &k,const Compute &cs,const std::vector<VkWriteDescriptorSet> &writes,u32 steps) {
    UpdateDescriptorSets(d,u32(writes.size()),writes.data(),0,nullptr);
    if (!begin()) return false;
    CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,k.pipeline);
    const bool sample=timestamps && (k.dispatches++%64)==0;
    if (sample) {
        resetQueries(cmd,timestamps,0,2);
        stamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,timestamps,0);
    }
    const bool onDevice=steps>1 && local.bytes;
    if (onDevice) transfer_iterations(true);
    record_iterations(k,cs,steps);
    if (onDevice) transfer_iterations(false);
    if (sample) stamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,timestamps,1);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=onDevice?VK_ACCESS_TRANSFER_WRITE_BIT:VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    CmdPipelineBarrier(cmd,onDevice?VK_PIPELINE_STAGE_TRANSFER_BIT:VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    const auto previousWait=stats.waitNs;
    if (!finish(stats.waitNs)) return false;
    if (sample) {
        // The normal readback fence has already completed. Never wait
        // again for profiling, or touch the game's query pools.
        uint64_t ticks[2]{};
        if (queryResults(d,timestamps,0,2,sizeof(ticks),ticks,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS) {
            ++stats.samples;
            stats.sampledWaitNs+=stats.waitNs-previousWait;
            stats.sampledGpuNs+=double((ticks[1]-ticks[0])&timestampMask)*nsPerTick;
        }
    }
    ++stats.dispatches;
    return true;
}
} // namespace ef
