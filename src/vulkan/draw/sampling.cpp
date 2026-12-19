#include "vulkan/runtime_state.h"
#include "packet.h"
#include "pipeline_recipe.h"
#include "pose_sample.h"
#include <algorithm>
#include <sstream>

namespace ef::vk {
// Compare two adjacent game frames using mapped data and bindings. Never
// issue a GPU readback or log raw transforms and coordinates.
void sample_draw(CommandState &s,const GraphicsPipeline &layout,const ef::Input &in,const ef::Output &out,
    std::span<const BatchDraw> batch) {
    const auto start=rt->metrics.sampleStart.load();
    const u32 sample=rt->frame-start;
    if (!start || sample>=2 || rt->metrics.samples.size()>=384) return;
    std::ostringstream row;
    row<<std::hex<<in.hash<<std::dec<<"["<<in.first<<"+"<<in.count<<"]"
       <<" i="<<in.start<<"+"<<in.instances<<" outputs="<<in.outputs
       <<" "<<(out.failed?"error":out.skip?"skip":"game")<<"+"<<out.draws.size();
    if (!out.draws.empty()) {
        auto &packet=out.draws.front();
        const auto &slots=packet.slots;
        row<<" index="<<packet.draw.count<<" vb=";
        for (u32 i=0;i<4;++i) {
            const auto &v=slots.vb[i];
            if (i) row<<",";
            row<<(layout.dynamicStride?s.strides[i]:layout.stride[i])<<"/"<<(v.data?v.data->stride:0);
        }
        row<<" wide="<<slots.wideBlend<<"/"<<(layout.blendOffset!=UINT32_MAX)
           <<" t0="<<in.vertex.stride[0]<<"/"<<bool(slots.get(ef::DrawSlots::VertexViews,0).data)
           <<" cb=";
        for (u32 i=0;i<5;++i) {
            if (i) row<<",";
            row<<in.vsSize[i];
            const auto &v=slots.get(ef::DrawSlots::VertexConstants,i);
            if (v.data && (v.original<0 || v.offset)) row<<"*";
        }
        row<<" materials=";
        for (auto i:in.materials) {
            row<<i;
            if (i>=0) {
                const auto &v=slots.get(ef::DrawSlots::PixelViews,i);
                if (v.data && v.original<0) row<<"*";
            }
            row<<",";
        }
        const bool rain=bool(packet.rainSample.data);
        row<<" fx="<<bool(packet.params || packet.glow || packet.cutout.data || rain)<<"/"
           <<(!batch.empty() && batch.front().extra!=nullptr);
        if (in.rainSlot>=0) row<<" rain="<<in.rainSlot<<(rain?"*":"");
        if (packet.glow) row<<" nativeGlow=1";
        if (packet.cutout.data) row<<" cutout=1";
        for (size_t j=0;j<batch.size();++j) {
            const auto &pass=out.draws[j].graphics;
            if (!pass || pass->vertex.empty()) continue;
            row<<" customVS="<<std::hex<<layout.vs.fingerprint<<std::dec<<"/"<<j<<"/";
            if (batch[j].keptMesh) row<<"game";
            else if (layout.recipe) {
                const auto *view=layout.recipe->viewport(s.raster,layout.raster.viewport);
                row<<(view && view->height>0?"invertY":"keepY");
            }
        }
        const auto &targets=s.dynamicTargets.known?s.dynamicTargets:layout.targets;
        const auto extent=s.dynamicTargets.known?s.dynamicExtent:s.framebuffer?s.framebuffer->extent:VkExtent2D{};
        row<<" extent="<<extent.width<<"x"<<extent.height<<" depth="<<in.depth;
        if (in.depth) {
            auto depth=target_view(s,targets,8);
            if (depth.data) row<<"@"<<std::hex<<depth.data->identity<<std::dec;
            auto found=rt->desc.imageViews.find(attachment_view(s,targets,8));
            if (found!=rt->desc.imageViews.end()) {
                auto &view=found->second;
                row<<" mip="<<view.level<<" layer="<<view.layer<<"+"<<view.layers;
            }
            using D=ef::SampledDepth;
            row<<" test="<<s.depth.get(start,layout.dynamicDepth,D::Test,layout.depthTest)
               <<" write="<<s.depth.get(start,layout.dynamicDepth,D::Write,layout.depthWrite)
               <<" cmp="<<s.depth.get(start,layout.dynamicDepth,D::Compare,int(layout.depthCompare))
               <<" stencil="<<s.depth.get(start,layout.dynamicDepth,D::Stencil,layout.stencil);
            if (layout.dynamicDepth) row<<" dynamic="<<layout.dynamicDepth;
        }
        for (auto index:{2,1,3}) {
            if (in.vsSize[index]<4000) continue;
            const auto &reg=layout.vs.cb[index];
            u32 offset=0;
            const auto *entry=descriptor(s,reg,offset);
            row<<" block="<<reg.set<<"."<<reg.binding<<"/"<<reg.size<<" range=";
            if (!entry || !entry->buffer.buffer) row<<"missing";
            else if (entry->buffer.range==VK_WHOLE_SIZE) row<<"whole";
            else row<<entry->buffer.range;
            auto window=binding_view(s,layout,"vs-cb"+std::to_string(index));
            row<<" window="<<index<<"/"<<window.size();
            if (in.outputs && !batch.empty()) {
                ef::PoseSample pose;
                ef::PoseSample::CallerIndices caller;
                u32 native=0,shared=0,separate=0,history=0;
                for (size_t i=0;i<batch.size();++i) {
                    const auto &draw=batch[i];
                    if (!draw.ib.buffer && !caller.width) {
                        const auto width=s.type==VK_INDEX_TYPE_UINT16?2u:4u;
                        const auto offset=s.ib.offset+uint64_t(in.first)*width;
                        const auto local=local_indices(s);
                        const auto bytes=uint64_t(in.count)*width;
                        caller={local?local->read(offset,bytes):mapped_bytes({s.ib.buffer,offset},bytes),width,in.first};
                    }
                    const auto a=draw.vb[0],b=draw.vb[3];
                    const bool same=b.buffer && b.buffer==a.buffer && b.offset==a.offset;
                    if (layout.perVertex[3]) {
                        if (!b.buffer) ++native;
                        else if (same) ++shared;
                        else ++separate;
                        history+=draw.history;
                    }
                    pose.add(out.draws[i],index,layout.blendOffset,caller,same);
                }
                if (layout.perVertex[3]) row<<" vb3="<<native<<"/"<<shared<<"/"<<separate;
                if (history) row<<" history="<<history;
                if (pose.configs || pose.vertices) {
                    row<<" config="<<std::hex<<pose.config<<" pos="<<pose.positions<<"/"<<pose.history
                       <<" blend="<<pose.blend<<" bones="<<pose.current<<"/"<<pose.previous<<std::dec
                       <<" sampled="<<pose.configs<<","<<pose.vertices<<","<<pose.oldVertices<<","
                       <<pose.matrices<<","<<pose.oldMatrices;
                }
            }
            if (window.size()<256 || !window.data || !window.data->mapped) continue;
            window.length=256;
            auto bytes=window.read();
            if (bytes.size()!=256) {row<<" unmapped";break;}
            alignas(64) std::array<unsigned char,256> data;
            ef::copy_mapped(data.data(),bytes.data(),data.size());
            auto digest=ef::crc32c(data.data(),data.size());
            row<<" root="<<std::hex<<ef::crc32c(data.data()+48,12)<<" header="<<digest<<std::dec;
            row<<" instance="<<rt->scripts.value("$\\efmiv1\\draw_call_has_modded_instance")
               <<"/"<<rt->scripts.value("$\\efmiv1\\draw_call_has_unknown_instance");
            if (s.instances.size()<512) s.instances.push_back({window,in.hash,digest});
            break;
        }
    }
    ++rt->metrics.samples[row.str()][sample];
}
} // namespace ef::vk
