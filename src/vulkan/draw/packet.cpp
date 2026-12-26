#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "vulkan/ttl/replay.h"
#include "packet.h"
#include "variants.h"
#include "constant_blend.h"
#include <algorithm>
#include <cstring>

namespace ef::vk {
static u32 index_at(const unsigned char *bytes, size_t i, u32 width) {
    u32 n = 0;
    std::memcpy(&n, bytes + i * width, width);
    return n;
}
static std::shared_ptr<Upload> mesh_upload(const ef::Data &source) {
    auto buffer=std::shared_ptr<Upload>(new Upload{},[](Upload *p){release(*p);delete p;});
    if (!source.bytes || !upload(*source.bytes,*buffer)) return {};
    return buffer;
}
static Bound geometry(VkCommandBuffer cmd,const ef::View &v,Upload **cached=nullptr) {
    if (!v.data) return {};
    std::shared_ptr<Upload> gpu;
    auto &cache=rt->meshes;
    if (!v.data->file.empty() && !v.data->revision) {
        gpu=rt->uploads.get(*v.data,mesh_upload);
        if (!gpu) return {};
    } else gpu=cache.find(v,rt->frame,mesh_upload);
    if (!gpu) {
        const auto before=rt->metrics.streamBytes;
        auto result=snapshot(cmd,v);
        cache.streamed+=rt->metrics.streamBytes-before;
        return result;
    }
    if (gpu->bytes<=v.offset) return {};
    if (cached) *cached=gpu.get();
    auto &recording=rt->recordings[cmd];
    if (recording.replay) recording.replay->buffers.try_emplace(gpu->buffer,gpu->bytes,gpu);
    const auto buffer=gpu->buffer;
    recording.pins.push_back(std::move(gpu));
    return {buffer,v.offset};
}
// The script replaced vb0 with its own data and left vb3, which the game
// binds separately with a copy of vb0's layout: its previous positions.
// Bind the script's vb0 of the previous frame there (history_streams.h).
static void previous_positions(VkCommandBuffer cmd,const CommandState &s,const ef::Input &in,
    const ef::View &positions,u32 stride,BatchDraw &draw) {
    const auto game=s.vb[0],old=s.vb[3];
    if (!positions.data || positions.data->mapped || positions.original>=0 ||
        (old.buffer==game.buffer && old.offset==game.offset)) return;
    const auto current=rt->buffers.find(game.buffer),prior=rt->buffers.find(old.buffer);
    if (current==rt->buffers.end() || prior==rt->buffers.end()) return;
    const ef::HistoryStreams::Instance instance{{current->second.serial,game.offset},{prior->second.serial,old.offset}};
    const ef::HistoryStreams::Key key{in.hash,in.first,in.count,draw.draw.first,draw.draw.count,stride,draw.draw.base};
    const auto last=rt->history.exchange(rt->frame,key,instance,positions);
    if (!last.data) return;
    const auto bound=ef::HistoryStreams::same(last,positions)?draw.vb[0]:snapshot(cmd,last);
    if (!bound.buffer) return;
    draw.vb[3]=bound;
    draw.stride[3]=draw.stride[0];
    draw.history=true;
}

bool prepare_packet(VkCommandBuffer cmd,const CommandState &s,GraphicsPipeline &layout,
    const ef::Input &in,const ef::Packet &packet,BatchDraw &draw,PoseUploads *poses) {
    draw.draw=packet.draw;draw.instances=packet.instances;draw.start=packet.start;
    if (!draw.instances || !draw.draw.count) return false;
    const auto &slots=packet.slots;
    draw.wide=slots.wideBlend && layout.blendOffset!=UINT32_MAX;
    draw.nonIndexed=packet.nonIndexed;
    if (draw.nonIndexed) {
        draw.maxVertex=int64_t(draw.draw.first)+draw.draw.count-1;
        if (draw.maxVertex>UINT32_MAX) return false;
    } else if (slots.ib.original==-2) return false;
    else if (slots.ib.data && (slots.ib.original!=16 || slots.ib.offset)) {
        if (!s.ib.buffer) return false;
        const auto width=slots.ib.index_width();
        if (!width) return false;
        auto data=slots.ib.read();
        if ((uint64_t(draw.draw.first)+draw.draw.count)*width>data.size()) return false;
        Upload *cached{};
        draw.ib=geometry(cmd,slots.ib,&cached);
        if (!draw.ib.buffer || draw.ib.offset%width!=0) return false;
        draw.type=width==2?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32;
        u32 largest=0,smallest=UINT32_MAX;
        const auto key=std::make_tuple(slots.ib.offset+size_t(draw.draw.first)*width,draw.draw.count,width);
        const std::pair<u32,u32> *bounds=nullptr;
        if (cached) {
            auto it=cached->bounds.find(key);
            if (it!=cached->bounds.end()) bounds=&it->second;
        }
        if (bounds) {
            std::tie(smallest,largest)=*bounds;
            ++rt->meshes.indexHits;
        } else {
            for (size_t i=draw.draw.first;i<uint64_t(draw.draw.first)+draw.draw.count;++i) {
                const auto idx=index_at(data.data(),i,width);
                largest=std::max(largest,idx);smallest=std::min(smallest,idx);
            }
            if (cached && cached->bounds.size()<1024) cached->bounds.emplace(key,std::pair{smallest,largest});
            ++rt->meshes.indexChecks;
        }
        if (int64_t(smallest)+draw.draw.base<0) return false;
        draw.maxVertex=int64_t(largest)+draw.draw.base;
    } else if (draw.draw.first<in.first || uint64_t(draw.draw.first)+draw.draw.count>uint64_t(in.first)+in.count ||
               draw.draw.base!=in.base) return false;
    draw.step="vertex";
    const auto strideAt=[&](size_t j){return layout.dynamicStride?u32(s.strides[j]):layout.stride[j];};
    for (size_t j=0;j<16;++j) {
        if (!layout.perVertex[j]) continue;
        const auto &sourceView=slots.vb[j];
        const auto gameStride=strideAt(j);
        if (!gameStride && !sourceView.data) continue;
        if (!s.vb[j].buffer) return false;
        if (!sourceView.data || (sourceView.original==int(j) && !sourceView.offset)) continue;
        if (layout.dynamicStride && (!s.dynamicStride[j] || !s.bindVertices2)) return false;
        auto stride=j==2 && draw.wide?(gameStride==4?8u:16u):gameStride;
        auto src=sourceView.data->sourceStride?sourceView.data->sourceStride:sourceView.data->stride;
        if (layout.dynamicStride && src>4) stride=src;
        ef::View repacked;
        if (src && src!=stride && src!=4) {
            if (j!=1 && j!=2) return false;
            repacked=sourceView.repack(stride);
            if (!repacked) return false;
        }
        const auto &v=repacked.data?repacked:sourceView;
        if (!stride || draw.maxVertex>=int64_t(v.size()/stride)) return false;
        if (layout.dynamicStride) draw.stride[j]=stride;
        // Explicit history still wins. When both slots refer to the very
        // same script snapshot, bind the prepared range a second time.
        if (j==3 && draw.vb[0].buffer && v.original<0 && slots.vb[0].original<0 &&
            HistoryStreams::same(v,slots.vb[0])) {
            draw.vb[3]=draw.vb[0];
            continue;
        }
        if (v.original>=0 && size_t(v.original)<s.vb.size() && v.data->bufferSerial) {
            // Keep the reference on the original stream, including its
            // bound offset. Do not upload an entire mapped game buffer.
            const auto source=s.vb[v.original];
            auto found=rt->buffers.find(source.buffer);
            if (found==rt->buffers.end() || found->second.serial!=v.data->bufferSerial ||
                source.offset!=v.data->bindingOffset || source.offset+v.offset>=found->second.size) return false;
            draw.vb[j]={source.buffer,source.offset+v.offset};
        } else draw.vb[j]=geometry(cmd,v);
        if (!draw.vb[j].buffer) return false;
    }
    if (layout.historyStream && draw.vb[0].buffer && !draw.vb[3].buffer && s.vb[3].buffer &&
        strideAt(0)==strideAt(3) && (!layout.dynamicStride || s.dynamicStride[3]))
        previous_positions(cmd,s,in,slots.vb[0],layout.dynamicStride?u32(draw.stride[0]):strideAt(0),draw);
    // Some passes split attributes of the same stream across bindings.
    // Resolve explicit replacements first, including higher numbered slots.
    for (size_t j=0;j<draw.vb.size();++j) {
        if (!layout.perVertex[j] || draw.vb[j].buffer || !strideAt(j)) continue;
        for (size_t k=0;k<draw.vb.size();++k) {
            if (!draw.vb[k].buffer || s.vb[j].buffer!=s.vb[k].buffer ||
                s.vb[j].offset!=s.vb[k].offset || strideAt(j)!=strideAt(k)) continue;
            if (draw.stride[k] && !s.dynamicStride[j]) return false;
            draw.vb[j]=draw.vb[k];
            draw.stride[j]=draw.stride[k];
            ++rt->metrics.aliasBindings;
            break;
        }
        if (draw.vb[j].buffer || (!draw.ib.buffer && !draw.nonIndexed)) continue;
        auto original=rt->buffers.find(s.vb[j].buffer);
        if (original==rt->buffers.end() || s.vb[j].offset>=original->second.size) return false;
        auto available=original->second.size-s.vb[j].offset;
        if (s.sized[j]) available=std::min(available,s.sizes[j]);
        if (uint64_t(draw.maxVertex)>=available/strideAt(j)) return false;
    }
    if (packet.graphics && !packet.blendConstants) {
        draw.step="custom";
        auto variant=custom_pipeline(layout,packet.graphics,draw.wide,s.raster);
        if (variant && variant->pipeline) {
            draw.pipeline=variant->pipeline;
            if (variant->extra && !bind_custom_parameters(cmd,layout,packet,draw,variant->extra)) return false;
            rt->recordings[cmd].pins.push_back(std::move(variant));
        } else {
            // A failed vertex replacement must not reintroduce the original
            // body into just one pass. Only retain a fully bounded Mod mesh
            // with its own positions and indices and no custom render state.
            if (!packet.graphics->vertex_only() || !draw.ib.buffer || !draw.vb[0].buffer ||
                draw.maxVertex<0 || !packet.namedMaterial) return false;
            draw.keptMesh=true;
        }
    }
    draw.step="effect";
    if (!draw.pipeline && (((!packet.graphics || packet.blendConstants) && packet.params) || packet.glow ||
                           packet.cutout.data || packet.rainSample.data || (in.translucentShadow && packet.opacity)))
        prepare_fx(cmd,layout,in,packet,draw);
    if (!draw.pipeline && packet.noFade) {
        draw.pipeline=no_fade_pipeline(layout,nullptr,draw.wide,false);
        draw.noFade=draw.pipeline!=nullptr;
    }
    // An effect variant already carries the right vertex format.
    draw.step="wide";
    if (draw.wide && !draw.pipeline && !(draw.pipeline=wide_pipeline(layout))) return false;
    if (packet.blendConstants && in.outputs) {
        draw.step="constant-blend";
        if (!prepare_blend(cmd,s,layout,packet,draw)) return false;
    } else if (packet.smoothNormal && !packet.graphics) apply_normal(cmd,s,layout,packet,draw);
    draw.step="bindings";
    // A custom pass may read its images by texel position. Only the
    // game's own material shaders receive reduced Mod textures.
    const u32 textureLimit=packet.graphics?0:rt->scripts.options().textureMaxSize;
    return prepare_sets(cmd,s,layout,slots,draw,poses,textureLimit);
}

// Combine adjacent edits only. Dynamic offsets follow set order, then the
// original binding order within each set. A large set can always go alone.
static void bind_sets(VkCommandBuffer cmd,const CommandState &s,const GraphicsPipeline &layout,
                      const BatchDraw &draw,bool restore) {
    std::array<VkDescriptorSet,std::tuple_size_v<decltype(s.sets)>> handles;
    std::array<u32,32> offsets;
    auto dynamic=[&](const BatchDraw::Set &set) -> const auto & {
        return restore?s.sets[set.slot].offsets:set.offsets;
    };
    for (size_t i=0;i<draw.sets.size();) {
        const auto &first=draw.sets[i++];
        const auto &initial=dynamic(first);
        handles[0]=restore?first.original:first.replacement;
        u32 count=1;
        auto n=initial.size();
        while (i<draw.sets.size() && draw.sets[i].slot==first.slot+count) {
            const auto &next=draw.sets[i];
            const auto &added=dynamic(next);
            if (n+added.size()>offsets.size()) break;
            if (count==1) std::copy(initial.begin(),initial.end(),offsets.begin());
            std::copy(added.begin(),added.end(),offsets.begin()+n);
            n+=added.size();
            handles[count++]=restore?next.original:next.replacement;
            ++i;
        }
        api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout.layout->layout,
            first.slot,count,handles.data(),u32(n),count==1?initial.data():offsets.data());
    }
}

// A range has one optional size array and one optional stride array. Keep
// the game's unsized and static bindings untouched when restoring a run.
static void bind_vertices(VkCommandBuffer cmd,const CommandState &s,const BatchDraw &draw,bool restore) {
    const auto &streams=restore?s.vb:draw.vb;
    const auto &strides=restore?s.strides:draw.stride;
    constexpr auto slots=std::tuple_size_v<decltype(draw.vb)>;
    std::array<VkBuffer,slots> buffers;
    std::array<VkDeviceSize,slots> offsets;
    for (u32 i=0;i<slots;) {
        if (!draw.vb[i].buffer) {++i;continue;}
        const auto first=i;
        const bool sized=restore && s.sized[i],stride=draw.stride[i]!=0;
        do {
            buffers[i-first]=streams[i].buffer;
            offsets[i-first]=streams[i].offset;
            ++i;
        } while (i<slots && draw.vb[i].buffer && sized==(restore && s.sized[i]) && stride==(draw.stride[i]!=0));
        if (sized || stride) s.bindVertices2(cmd,first,i-first,buffers.data(),offsets.data(),
            sized?s.sizes.data()+first:nullptr,stride?strides.data()+first:nullptr);
        else api.CmdBindVertexBuffers(cmd,first,i-first,buffers.data(),offsets.data());
    }
}

void record_packet(VkCommandBuffer cmd, const CommandState &s, const GraphicsPipeline &layout, const BatchDraw &draw) {
    bind_sets(cmd,s,layout,draw,false);
    if (draw.pipeline) api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,draw.pipeline);
    if (draw.blendConstants) api.CmdSetBlendConstants(cmd,draw.blendConstants->data());
    if (draw.extra) api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,
        layout.layout->extended,layout.layout->extras,1,&draw.extra,0,nullptr);
    bind_vertices(cmd,s,draw,false);
    if (draw.ib.buffer) api.CmdBindIndexBuffer(cmd,draw.ib.buffer,draw.ib.offset,draw.type);
    if (draw.indirect.buffer)
        api.CmdDrawIndexedIndirect(cmd,draw.indirect.buffer,draw.indirect.offset,1,sizeof(VkDrawIndexedIndirectCommand));
    else if (draw.nonIndexed) api.CmdDraw(cmd,draw.draw.count,draw.instances,draw.draw.first,draw.start);
    else api.CmdDrawIndexed(cmd,draw.draw.count,draw.instances,draw.draw.first,draw.draw.base,draw.start);
    if (draw.ib.buffer) {
        if (s.indexSize) s.bindIndex2(cmd,s.ib.buffer,s.ib.offset,s.indexSize,s.type);
        else api.CmdBindIndexBuffer(cmd,s.ib.buffer,s.ib.offset,s.type);
    }
    bind_vertices(cmd,s,draw,true);
    if (draw.pipeline) api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,game_pipeline(s.pipeline));
    if (draw.blendConstants && layout.dynamicBlend) api.CmdSetBlendConstants(cmd,s.blendConstants->data());
    bind_sets(cmd,s,layout,draw,true);
}
} // namespace ef::vk
