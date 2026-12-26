#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "packet.h"
#include "pipeline_recipe.h"
#include "vulkan/frame/private_renderer.h"
#include "pose_sample.h"
#include "uid/service.h"
#include "vulkan/slot.h"
#include "vulkan/frame/frame.h"
#include <algorithm>
#include <optional>

namespace ef::vk {
bool scripted_draw(VkCommandBuffer cmd,CommandState &s,u32 hash,const DrawArgs &draw,uint64_t hunt,bool indirect) {
    // Every script decision for a draw starts here. Hidden mods leave the
    // game's draw untouched, after the callers have advanced the frame clock.
    if (rt->mods.hidden()) {
        if (hunt) rt->hunting.resolve(hunt,{"original","hidden"});
        return false;
    }
    const auto [count,first,base,instances,start,vertices]=draw;
    auto found=rt->pipelines.find(s.pipeline);
    if (found==rt->pipelines.end()) return false;
    auto &layout=found->second;
    std::optional<Timing::Measure> prepare(std::in_place,rt->metrics.prepareCost);
    // Reuse the existing preparation timestamp. No additional clock read
    // or trace allocation on the draw path.
    auto &metrics=rt->metrics;
    metrics.lastDraw=std::chrono::duration_cast<std::chrono::nanoseconds>(prepare->start.time_since_epoch()).count();
    if (!metrics.firstDraw) {
        metrics.firstDraw=metrics.lastDraw;
        metrics.drawThread=GetCurrentThreadId();
    }
    ef::Input in{hash,count,first,instances,start};
    in.overrides=layout.overrides.get();
    in.indirect=indirect;
    if (rt->scripts.stats().features.posePass)
        in.posePass=s.poseGates.identity(rt->nextPosePass);
    if (rt->scripts.stats().uidLegacy) {
        const auto labels=uid::confirmed();
        in.uidControlled=labels.controlled;
        in.uidHidden=labels.hidden;
    }
    in.base=base;in.vertices=vertices;in.width=rt->windowW;in.height=rt->windowH;
    const auto &targets=s.dynamicTargets.known?s.dynamicTargets:layout.targets;
    in.outputs=targets.known?targets.colors:layout.ps.outputs;
    in.depth=targets.depth;
    if (targets.known) {
        in.knownTargets=true;
        const auto extent=s.dynamicTargets.known?s.dynamicExtent:s.framebuffer?s.framebuffer->extent:VkExtent2D{};
        in.targetWidth=(targets.colors&1)?int(extent.width):-1;
        in.targetHeight=(targets.colors&1)?int(extent.height):-1;
        if (layout.recipe && extent.width && extent.height) {
            const auto *v=layout.recipe->viewport(s.raster,layout.raster.viewport);
            in.fullTargetViewport=v && v->x==0 && v->width==float(extent.width) && v->minDepth==0 &&
                v->maxDepth==1 && ((v->y==0 && v->height==float(extent.height)) ||
                (v->y==float(extent.height) && v->height==-v->y));
        }
    }
    material_bindings(s,layout,in);
    bind_shader_commands(layout,in);
    auto declare=[](auto &shader,auto &sizes,auto &stage) {
        stage.declared=true;
        stage.bound=shader.stage!=0;
        for(size_t i=0;i<shader.cb.size() && i<sizes.size();++i) {
            auto &r=shader.cb[i];
            sizes[i]=(r.used+15)/16;
            stage.cbType[i]=r.size?(r.indexed?2:1):0;
        }
        for(size_t i=0;i<shader.t.size() && i<stage.type.size();++i) {
            auto &r=shader.t[i];
            const bool structured=r.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            stage.type[i]=structured?2:1;
            stage.dimension[i]=r.dimension();
            stage.stride[i]=structured?r.stride:0;
        }
    };
    declare(layout.vs,in.vsSize,in.vertex);
    declare(layout.ps,in.psSize,in.pixel);
    in.resolve=[&](std::string_view name)->ef::View {
        if (name=="od") return target_view(s,targets,8);
        if (auto i=slot_of(name,"o");i>=0 && i<8) return target_view(s,targets,i);
        if (auto i=slot_of(name,"vb");i>=0 && i<16) {
            auto stride=layout.dynamicStride?u32(s.strides[i]):layout.stride[i];
            auto v=game_view(s.vb[i],s.sized[i]?s.sizes[i]:VK_WHOLE_SIZE,stride,i,&s);
            if (v && vertices && i==0) v.filter=rt->scripts.filter(hash,in.arguments());
            else if (v && stride && base>=0) {
                v.data->filterLookup=[binding=s.vb[i],stride,base,count,args=in.arguments()] {
                    const auto pos=binding.offset+uint64_t(base)*stride;
                    const auto n=args.vertices?uint64_t(args.vertices):((3ull*count+10)/20+3);
                    auto bytes=mapped_bytes({binding.buffer,pos},uint64_t(stride)*n);
                    if (bytes.empty()) return 0.f;
                    auto hash=region_crc(rt->buffers.at(binding.buffer),pos,bytes);
                    return rt->scripts.filter(hash,args);
                };
            }
            return v;
        }
        if (name=="ib") {
            if (vertices) return {};
            auto v=game_view(s.ib,s.indexSize?s.indexSize:VK_WHOLE_SIZE,s.type==VK_INDEX_TYPE_UINT16?2:4,16);
            if (v.data) {
                v.data->format=s.type==VK_INDEX_TYPE_UINT16?"r16_uint":"r32_uint";
                if (auto local=local_indices(s)) {
                    v.data->gameMemory=false;
                    v.data->mapped=[local,offset=s.ib.offset,size=v.length] {return local->read(offset,size);};
                }
            }
            v.filter=rt->scripts.filter(hash,in.arguments());
            return v;
        }
        auto v=binding_view(s,layout,name);
        if (v.data && v.data->image) {
            auto fmt=v.data->format.starts_with("dxgi")?std::atoi(v.data->format.c_str()+4):0;
            v.filter=rt->scripts.filter(v.data->imageHash,in.arguments(),fmt,v.data.get());
        }
        return v;
    };
    route_glow(layout,in);
    if (rt->privateQueue && rt->scripts.stats().privatePasses) begin_private(in);
    prepare.reset();
    auto result=[&]{ Timing::Measure timer{rt->metrics.scriptCost};return rt->scripts.execute(in); }();
    if (in.redirect) apply_private(cmd,result);
    if (!vertices && rt->metrics.sampleStart && (result.failed || result.draws.empty())) sample_draw(s,layout,in,result);
    Timing::Measure bindTimer{rt->metrics.bindCost};
    ++rt->metrics.scripted;
    if (result.failed) {
        if (hunt) rt->hunting.resolve(hunt,{"fallback","script"});
        ++rt->metrics.fallback;
        if (rt->diagnostics.enabled && rt->diagnostics.statistics &&
            result.reason.starts_with("skeleton ") && rt->metrics.reasons.size()<512)
            ++rt->metrics.reasons[result.reason];
        return false;
    }
    if (result.draws.empty()) {
        if (hunt) rt->hunting.resolve(hunt,{result.skip?"skip":"original"});
        if (result.poses) s.poseGates.publish(*result.poses);
        if (result.skip) ++rt->metrics.skipped;
        return result.skip;
    }
    if (!layout.fixed) {
        if (hunt) rt->hunting.resolve(hunt,{"fallback","pipeline"});
        ++rt->metrics.unavailable;return false;
    }
    ReplayScope replay(cmd,s,in,result);
    std::optional<PoseUploads> poses;
    if (result.poses && !result.poses->waits.empty()) {
        if (!result.skip || std::any_of(result.draws.begin(),result.draws.end(),
                [](const auto &p){return p.opacity && p.opacity->lit;})) {
            if (hunt) rt->hunting.resolve(hunt,{"fallback","pose-policy"});
            ++rt->metrics.fallback;return false;
        }
        poses.emplace(result.poses->waits);
    }
    // These CPU-side records and their set lists expire after recording.
    // Keep short batches on the stack. Vulkan resource pins and replay
    // snapshots still belong to the command buffer.
    alignas(std::max_align_t) std::byte scratch[4*(sizeof(BatchDraw)+2*sizeof(BatchDraw::Set))];
    std::pmr::monotonic_buffer_resource arena(scratch,sizeof scratch);
    std::pmr::vector<BatchDraw> batch(&arena);
    batch.reserve(result.draws.size());
    for (size_t i=0;i<result.draws.size();++i) batch.emplace_back(&arena);
    for (size_t i=0;i<batch.size();++i) if (!prepare_packet(cmd,s,layout,in,result.draws[i],batch[i],poses?&*poses:nullptr)) {
        if (hunt) rt->hunting.resolve(hunt,{"fallback",batch[i].step,i});
        if (rt->diagnostics.enabled && rt->diagnostics.statistics && rt->metrics.reasons.size()<512) {
            std::ostringstream msg;
            msg<<"ib="<<std::hex<<hash<<std::dec<<" count="<<count<<" draw="<<i<<" strides(game/mod)";
            for (size_t j=0;j<layout.stride.size();++j) if (layout.perVertex[j]) {
                const auto &v=result.draws[i].slots.vb[j];
                msg<<" vb"<<j<<"="<<layout.stride[j]<<"/"<<(v.data?v.data->stride:0);
            }
            msg<<" wide="<<result.draws[i].slots.wideBlend<<" variant="<<bool(layout.wide)
               <<" step="<<batch[i].step<<" outputs="<<in.outputs<<" custom="<<bool(result.draws[i].graphics)
               <<" vs="<<std::hex<<layout.vs.fingerprint<<" ps="<<layout.ps.fingerprint;
            if (const auto *r=batch[i].rejectedSlot)
                msg<<std::dec<<" set="<<r->set<<" binding="<<r->binding<<" descriptor="<<u32(r->type)
                   <<" dimension="<<r->dimension()<<" descriptors="<<r->descriptors;
            ++rt->metrics.reasons[msg.str()];
        }
        ++rt->metrics.fallback;
        return false;
    }
    // Compare only CPU-resident replacement records. Shadows and outlines
    // use different shader families and need not share the colour config.
    if (rt->diagnostics.sampling() && !vertices && in.depth && (in.outputs==3 || in.outputs==31) && in.materials[0]>=0 &&
        in.instances==1 && result.draws.front().slots.wideBlend) {
        using D=ef::SampledDepth;
        const auto compare=s.depth.get(rt->metrics.sampleStart.load(),layout.dynamicDepth,D::Compare,int(layout.depthCompare));
        const auto stencil=s.depth.get(rt->metrics.sampleStart.load(),layout.dynamicDepth,D::Stencil,layout.stencil);
        const bool colour=in.outputs==3;
        if (colour?(compare==VK_COMPARE_OP_EQUAL && !stencil):compare==VK_COMPARE_OP_GREATER_OR_EQUAL) {
            const auto &part=result.draws.front();
            const auto view=rt->desc.imageViews.find(attachment_view(s,targets,8));
            if (view!=rt->desc.imageViews.end()) for (auto i:{2,1,3}) {
                if (in.vsSize[i]<4000) continue;
                const auto cb=ef::PoseSample::resident(part.slots.get(ef::DrawSlots::VertexConstants,i));
                if (cb.size()<ef::InstanceWindow::size) continue;
                const u32 region[]={in.first,in.count,in.start,part.draw.first,part.draw.count,part.start};
                rt->transitions.pass(view->second.serial,in.hash,ef::crc32c(region,sizeof(region)),
                    ef::crc32c(cb.data(),ef::InstanceWindow::size),colour);
                break;
            }
        }
    }
    if (!vertices && rt->metrics.sampleStart) sample_draw(s,layout,in,result,batch);
    if (poses) {
        auto original=poses->arm(cmd,s.poseGates,draw,batch);
        if (!original) {
            if (hunt) rt->hunting.resolve(hunt,{"fallback","pose-guard"});
            ++rt->metrics.fallback;return false;
        }
        api.CmdDrawIndexedIndirect(cmd,original->buffer,original->offset,1,sizeof(VkDrawIndexedIndirectCommand));
    }
    if (result.poses) s.poseGates.publish(*result.poses);
    if (result.nativeOnly) rt->metrics.nativeDraws+=batch.size();
    if (in.rainSlot>=0 && !in.singleRainSample)
        for (const auto &packet:result.draws)
            if (packet.namedMaterial && packet.slots.get(ef::DrawSlots::PixelViews,in.rainSlot).data) ++rt->metrics.rainMaps;
    if (in.discardSlot>=0)
        for (const auto &packet:result.draws)
            if (packet.namedMaterial && packet.slots.get(ef::DrawSlots::PixelViews,in.discardSlot).data) ++rt->metrics.discardMaps;
    for (size_t i=0;i<batch.size();++i) {
        if (!batch[i].nonIndexed && result.draws[i].opacity && !in.translucentShadow) {
            observe_translucent(s,layout,result.draws[i],batch[i]);
            queue_layer(cmd,s,layout,result.draws[i],batch[i]);
        }
        record_packet(cmd,s,layout,batch[i]);
        if (result.draws[i].auxiliaryGlow) rt->metrics.glowMisses.note_auxiliary(layout.ps.fingerprint);
        if (batch[i].noFade) ++rt->metrics.noFade;
        if (batch[i].keptMesh) ++rt->metrics.customKept;
        else if (result.draws[i].graphics) ++rt->metrics.customDraws;
    }
    replay.completed=true;
    if (hunt) {
        HuntResult report{poses?"conditional":result.skip?"replace":"append"};
        for (size_t i=0;i<batch.size();++i) {
            const auto &part=result.draws[i];
            if (batch[i].keptMesh) ++report.retained;
            else if (part.graphics && !part.blendConstants) ++report.custom;
            else if (batch[i].pipeline) ++report.variant;
            else ++report.game;
            if (part.opacity && batch[i].indirect.buffer) ++report.layers;
        }
        rt->hunting.resolve(hunt,report);
    }
    if (!poses) ++rt->metrics.replaced;
    return result.skip;
}
} // namespace ef::vk
