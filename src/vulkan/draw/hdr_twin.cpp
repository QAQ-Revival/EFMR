#include "hdr_twin.h"
#include "variant_build.h"
#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "vulkan/frame/hdr_output.h"
#include "vulkan/frame/hdr_scene.h"
#include "shader/postfx_scene.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <set>
#include <sstream>

namespace ef::vk {
namespace {
std::atomic_uint twins{};

// The last final pass recorded. A later one replaces it; a null scene means
// that pass could not be drawn again, so its blit registers nothing.
struct Latest {
    std::shared_ptr<SceneTarget> scene;
    u32 targetWidth{},targetHeight{};
    VkExtent2D area{};
    VkImageView lut{};
    uint64_t lutSerial{};
    u32 lutWidth{},lutHeight{};
} latest;

// An image that a full-screen triangle of this frame filled. The copy onto the
// stand-in often does not read the final pass's own target: when the interface
// blurs what is behind it, or a photo needs the finished picture, the game
// first copies that target to another image and draws interface on it.
struct Traced {
    VkImage image{};
    uint64_t serial{};
    bool scene{};               // shows latest.scene
    float map[4]{1,1,0,0};      // image uv -> final-pass target uv (uv*xy+zw)
    u32 copies{};
    // Else the program that drew the picture and why it has no twin.
    uint64_t program{};
    const char *verdict{};
};
std::vector<Traced> traced;

Traced *trace(VkImage image) {
    const auto it=std::find_if(traced.begin(),traced.end(),[&](const Traced &t){return t.image==image;});
    if (it==traced.end()) return nullptr;
    const auto known=rt->desc.images.find(image);
    return known!=rt->desc.images.end() && known->second.serial==it->serial?&*it:nullptr;
}
void place(const Traced &t) {
    if (auto *known=trace(t.image)) {
        // Interface over the scene leaves it in place. The encoder compares
        // every pixel with the predicted scene, so covered ones show SDR.
        if (t.scene || !known->scene) *known=t;
        return;
    }
    std::erase_if(traced,[&](const Traced &old){return old.image==t.image;});
    if (traced.size()>=8) {
        const auto other=std::find_if(traced.begin(),traced.end(),[](const Traced &old){return !old.scene;});
        traced.erase(other==traced.end()?traced.begin():other);
    }
    traced.push_back(t);
}

struct Blit {
    float scale[2]{},bias[2]{},flip[2]{};
    bool known{};
    bool operator!=(const Blit &b) const {return std::memcmp(this,&b,sizeof(float)*6)!=0 || known!=b.known;}
} shownBlit;

std::set<std::string_view> said;
std::set<uint64_t> programs;

void miss(const char *reason,const char *detail=nullptr) {
    hdr_scene_lost(reason);
    if (said.size()<32 && said.insert(reason).second) {
        rt->log<<"HDR scene skipped reason="<<reason;
        if (detail && *detail) rt->log<<'('<<detail<<')';
        rt->log<<std::endl;
    }
}

bool sampled(VkDescriptorType t) {
    return t==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}
bool uniform(VkDescriptorType t) {
    return t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
}

const char *verdict(const GraphicsPipeline &p) {
    const auto *source=p.pixelSource.get();
    if (source && source->scene) return "twin";
    return source && source->sceneRejected?source->sceneRejected:"unexamined";
}
// The screen shows a picture that no recognised final pass drew. Programs
// without LogC grade no scene: menus and loading screens.
void unrecognised(const Traced &t) {
    const std::string_view why=t.verdict;
    const char *cause=why=="no-logc" || why=="header"?"interface":"program";
    hdr_scene_lost(cause);
    if (programs.size()<16 && programs.insert(t.program).second)
        rt->log<<"HDR scene skipped reason="<<cause<<"(ps="<<std::hex<<t.program<<std::dec<<' '<<why<<')'<<std::endl;
}

// The image behind a colour attachment, with its serial and size.
bool attachment(const CommandState &s,const PassTargets &targets,SceneDraw &d) {
    const auto view=rt->desc.imageViews.find(attachment_view(s,targets,0));
    if (view==rt->desc.imageViews.end()) return false;
    const auto image=rt->desc.images.find(view->second.image);
    if (image==rt->desc.images.end()) return false;
    d.target=view->second.image;d.targetSerial=image->second.serial;
    d.targetWidth=std::max(1u,image->second.width>>view->second.level);
    d.targetHeight=std::max(1u,image->second.height>>view->second.level);
    d.area=s.passScope.area;
    return true;
}

bool read_block(const CommandState &s,const ef::Register &slot,float *out,u32 bytes) {
    u32 dynamic{};
    const auto *value=descriptor(s,slot,dynamic);
    if (!value || !value->buffer.buffer || value->buffer.range<bytes) return false;
    const auto data=mapped_bytes({value->buffer.buffer,value->buffer.offset+dynamic},bytes);
    if (data.size()<bytes) return false;
    std::memcpy(out,data.data(),bytes);
    return true;
}

void bind_vertices(VkCommandBuffer cmd,u32 mask,const std::array<Bound,16> &vb,const std::array<VkDeviceSize,16> &sizes,
                   const std::array<VkDeviceSize,16> &strides,const std::array<bool,16> &sized,u32 strided,
                   PFN_vkCmdBindVertexBuffers2 vertices2) {
    for (u32 i=0;i<vb.size();++i) if ((mask&(1u<<i)) && vb[i].buffer) {
        const bool stride=(strided&(1u<<i))!=0;
        if (sized[i] || stride) vertices2(cmd,i,1,&vb[i].buffer,&vb[i].offset,sized[i]?&sizes[i]:nullptr,stride?&strides[i]:nullptr);
        else api.CmdBindVertexBuffers(cmd,i,1,&vb[i].buffer,&vb[i].offset);
    }
}
}

// The twin redraws one full-screen triangle on a pass with a single colour
// attachment and no depth. State that only concerns depth, stencil, lines or
// blending stays dynamic exactly as in the game's pipeline, so binding the twin
// leaves the game's values in place; without a depth attachment it is unused.
// Anything else that could change the triangle must be absent.
static bool replayable(const VkGraphicsPipelineCreateInfo &info,const GraphicsPipeline &layout) {
    std::ostringstream why;
    bool stages=info.stageCount==2 && info.pStages &&
        (info.pStages[0].stage|info.pStages[1].stage)==(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!info.renderPass) why<<" renderPass=none";
    if (layout.targets.colors!=1) why<<" colours="<<layout.targets.colors<<" subpass="<<info.subpass;
    if (!stages || info.pTessellationState) why<<" stages="<<info.stageCount;
    if (!info.pMultisampleState || info.pMultisampleState->rasterizationSamples!=VK_SAMPLE_COUNT_1_BIT)
        why<<" samples="<<(info.pMultisampleState?u32(info.pMultisampleState->rasterizationSamples):0);
    if (!layout.layout || !layout.layout->restoreId) why<<" layout=pushConstantsOrUnknown";
    if (info.pVertexInputState) for (u32 i=0;i<info.pVertexInputState->vertexBindingDescriptionCount;++i)
        if (info.pVertexInputState->pVertexBindingDescriptions[i].binding>=16) why<<" vertexBinding>=16";
    if (!info.pVertexInputState || !info.pInputAssemblyState || !info.pViewportState || !info.pRasterizationState ||
        info.pRasterizationState->rasterizerDiscardEnable) why<<" fixedState=missing";
    else if (info.pViewportState->viewportCount!=1 || info.pViewportState->scissorCount!=1)
        why<<" viewports="<<info.pViewportState->viewportCount<<'/'<<info.pViewportState->scissorCount;
    if (const auto *d=info.pDynamicState) for (u32 i=0;i<d->dynamicStateCount;++i) switch (d->pDynamicStates[i]) {
    case VK_DYNAMIC_STATE_VIEWPORT: case VK_DYNAMIC_STATE_SCISSOR: case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE: break;
    default: if (!benign_dynamic(d->pDynamicStates[i])) why<<" dynamic="<<u32(d->pDynamicStates[i]);
    }
    if (why.tellp()==0) return true;
    // The first few in full: the next session names the state to support.
    static u32 said;
    if (said++<4) rt->log<<"HDR scene skipped reason=pipeline"<<why.str()<<std::endl;
    return false;
}

bool scene_twins_live() noexcept {
    return twins.load(std::memory_order_relaxed)!=0 && hdr_wanted();
}
bool scene_watched() noexcept {return hdr_wanted();}

void configure_scene() {
    if (!hdr_wanted()) return;
    // Viewport values and a complete binding trace, for the redraw and the restore.
    rt->watchRaster.store(true,std::memory_order_relaxed);
    rt->setRestoreTracking(true);
}

void release_scene() {
    latest={};
    traced.clear();
    shownBlit={};
    said.clear();
    programs.clear();
    twins.store(0,std::memory_order_relaxed);
    release_hdr_scene();
}

void observe_scene(VkCommandBuffer cmd,CommandState &s,const SceneDrawArgs &args) noexcept {
    if (!hdr_active()) return;
    const auto p=rt->pipelines.find(s.pipeline);
    if (p==rt->pipelines.end()) return;
    if (p->second.scene[0] || p->second.scene[1]) note_scene_draw(cmd,s,p->second,args);
    else note_copy(s,p->second,args);
}

void build_scene_twins(const VkGraphicsPipelineCreateInfo &info,VkPipelineCache cache,GraphicsPipeline &layout) {
    const auto &source=*layout.pixelSource;
    if (!source.scene || !hdr_wanted()) return;
    if (!replayable(info,layout)) return;
    const auto pass=hdr_scene_pass();
    if (!pass) return;
    const auto &input=*info.pVertexInputState;
    for (u32 i=0;i<input.vertexBindingDescriptionCount;++i)
        if (input.pVertexBindingDescriptions[i].binding<16) layout.sceneVertices|=1u<<input.pVertexBindingDescriptions[i].binding;
    auto twin=info;
    twin.renderPass=pass;twin.subpass=0;
    twin.flags&=~VK_PIPELINE_CREATE_DERIVATIVE_BIT;
    twin.basePipelineHandle=nullptr;twin.basePipelineIndex=-1;
    VkPipelineColorBlendAttachmentState write{};
    write.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount=1;blend.pAttachments=&write;
    twin.pColorBlendState=&blend;
    twin.pDepthStencilState=nullptr; // The scene pass has no depth attachment.
    // 0 follows the game's program, 1 the game's twin without radial blur.
    const ef::PostfxScene *edits[2]{source.scene.get(),layout.postfx?source.sceneUnblurred.get():nullptr};
    bool built=false;
    for (u32 i=0;i<2;++i) {
        if (!edits[i]) continue;
        PipelineOverrides custom;
        custom.ps=variant_module(edits[i]->words);
        if (custom.ps) layout.scene[i]=build_variant(layout,twin,cache,false,nullptr,false,false,&custom);
        if (layout.scene[i]) built=true;
        else rt->log<<"HDR scene twin unavailable"<<std::endl;
    }
    if (built && !twins.fetch_add(1,std::memory_order_relaxed)) rt->log<<"HDR scene twin ready"<<std::endl;
}

void forget_scene_twins(const GraphicsPipeline &layout) noexcept {
    if (layout.scene[0] || layout.scene[1]) twins.fetch_sub(1,std::memory_order_relaxed);
}

void note_scene_draw(VkCommandBuffer cmd,CommandState &s,const GraphicsPipeline &p,const SceneDrawArgs &args) noexcept {
    try {
        if (!hdr_active()) return;
        auto &record=rt->recordings[cmd];
        record.scene.reset();
        // It overwrites the single scene image.
        latest.scene.reset();
        traced.clear();
        const bool unblurred=game_pipeline(s.pipeline)!=s.pipeline;
        if (!p.pixelSource || !p.layout) return miss("twin");
        const auto *edit=unblurred?p.pixelSource->sceneUnblurred.get():p.pixelSource->scene.get();
        auto d=std::make_shared<SceneDraw>();
        d->twin=p.scene[unblurred];
        if (!d->twin || !edit) return miss("twin");
        d->layout=p.layout;
        d->setCount=p.layout->restoreSets;
        // Every set a stage reads must be bound with its dynamic offsets.
        for (const auto *stage:{&p.vs,&p.ps}) for (const auto &slot:stage->bindings) {
            if (slot.set>=d->setCount) return miss("sets");
            const auto &use=s.sets[slot.set];
            const auto set=rt->desc.sets.find(use.set);
            if (set==rt->desc.sets.end() || use.offsets.size()!=set->second.shape->dynamicCount) return miss("sets");
            d->usedSets|=1u<<slot.set;
        }
        d->sets=s.sets;
        d->dynamicStamp=s.scene.dynamicStamp;
        d->vertices=p.sceneVertices;
        d->dynamicStride=p.dynamicStride;
        for (u32 i=0;i<16;++i) if (d->vertices&(1u<<i)) {
            if (!s.vb[i].buffer || (p.dynamicStride && (!s.dynamicStride[i] || !s.bindVertices2))) return miss("vertices");
            if (s.sized[i] && !s.bindVertices2) return miss("vertices");
        }
        d->vb=s.vb;d->sizes=s.sizes;d->strides=s.strides;d->sized=s.sized;d->vertices2=s.bindVertices2;
        if ((d->indexed=args.indexed)) {
            if (!s.ib.buffer || (s.indexSize && !s.bindIndex2)) return miss("indices");
            d->ib=s.ib;d->type=s.type;d->indexSize=s.indexSize;d->index2=s.indexSize?s.bindIndex2:nullptr;
        }
        d->raster=p.raster;
        d->dynamic=p.benignDynamic;
        if (p.raster.viewport==RasterMode::Dynamic) {
            if (s.raster.viewport.mode!=RasterMode::Dynamic) return miss("viewport");
            d->viewport=s.raster.viewport.value;
        }
        if (p.raster.scissor==RasterMode::Dynamic) {
            if (s.raster.scissor.mode!=RasterMode::Dynamic) return miss("scissor");
            d->scissor=s.raster.scissor.value;
        }
        d->count=args.count;d->instances=args.instances;d->first=args.first;d->start=args.start;
        d->vertexOffset=args.vertexOffset;
        // The LUT stays bound in the layout the game samples it with.
        const auto lut=std::find_if(p.ps.bindings.begin(),p.ps.bindings.end(),[&](const auto &slot) {
            return slot.set==edit->lutSet && slot.binding==edit->lutBinding && sampled(slot.type);});
        u32 dynamic{};
        const auto *value=lut==p.ps.bindings.end()?nullptr:descriptor(s,*lut,dynamic);
        const auto view=value?rt->desc.imageViews.find(value->image.imageView):rt->desc.imageViews.end();
        if (view==rt->desc.imageViews.end() || value->image.imageLayout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return miss("lut");
        const auto image=rt->desc.images.find(view->second.image);
        if (image==rt->desc.images.end()) return miss("lut");
        d->lut=view->first;d->lutSerial=view->second.serial;
        d->lutWidth=std::max(1u,image->second.width>>view->second.level);
        d->lutHeight=std::max(1u,image->second.height>>view->second.level);
        const auto owner=rt->pools.find(cmd);
        d->inherited=owner==rt->pools.end() || !owner->second.primary;
        d->targets=s.dynamicTargets.known?s.dynamicTargets:p.targets;
        if (!d->targets.known || d->targets.colors!=1) return miss("target");
        // A secondary learns its target and area from the parent that ends the pass.
        if (!d->inherited) {
            if (!attachment(s,d->targets,*d)) return miss("target");
            d->pass=s.passScope.serial;
        }
        record.scene=std::move(d);
        hdr_scene_expect("pass-end");
    } catch (...) {hdr_scene_lost("exception");}
}

void adopt_scene(VkCommandBuffer cmd,const CommandState &parent,u32 count,const VkCommandBuffer *children) noexcept {
    try {
        for (u32 i=0;i<count;++i) {
            const auto child=rt->recordings.find(children[i]);
            if (children[i]==cmd || child==rt->recordings.end() || !child->second.scene ||
                !child->second.scene->inherited) continue;
            auto d=std::make_shared<SceneDraw>(*child->second.scene);
            d->inherited=false;
            // vkCmdExecuteCommands leaves the parent's bindings undefined:
            // nothing to restore after the scene pass.
            d->adopted=true;
            d->pass=parent.passScope.serial;
            if (!attachment(parent,d->targets,*d)) {miss("target");continue;}
            rt->recordings[cmd].scene=std::move(d);
        }
    } catch (...) {hdr_scene_lost("exception");}
}

void finish_scene(VkCommandBuffer cmd,Recording &record,const CommandState &s) noexcept {
    if (!record.scene || record.scene->inherited) return;
    const auto d=std::move(record.scene);
    try {
        if (d->pass!=s.passScope.serial) return miss("pass");
        // The scene image covers the render area from its origin.
        if (d->area.offset.x || d->area.offset.y) return miss("area");
        // The game continues this recording: restore only the states the twin
        // pass touches, using per-recording tracking independent of earlier passes.
        const GraphicsPipeline *current{};
        std::vector<std::pair<u32,const SceneSetBind *>> restoreSets;
        if (!d->adopted) {
            if (!s.scene.primary) return miss("restore-not-primary");
            if (s.scene.activeQueries || s.scene.activeConditional || s.scene.activeTransform) return miss("restore-query");
            if (s.scene.unboundSets) return miss("restore-unbound",s.scene.unboundWhy);
            if (s.scene.dynamicStamp!=d->dynamicStamp) return miss("restore-dynamic-after");
            const auto found=rt->pipelines.find(s.pipeline);
            current=found==rt->pipelines.end()?nullptr:&found->second;
            if (s.pipeline && !current) return miss("restore-pipeline");
            // Binding the twin overwrites any value its pipeline keeps static.
            if (current && (current->otherDynamic || (current->benignDynamic&~d->dynamic))) return miss("dynamic");
            if (d->vertices && s.scene.badVertex) return miss("restore-vertices");
            if (d->indexed && (s.scene.badIndex || (s.ib.buffer && s.scene.index2 && !s.bindIndex2)))
                return miss("restore-index");
            if (d->raster.viewport==RasterMode::Dynamic && s.scene.viewport.bad) return miss("restore-viewport");
            if (d->raster.scissor==RasterMode::Dynamic && s.scene.scissor.bad) return miss("restore-scissor");
            for (u32 i=0;i<s.scene.sets.size();++i) {
                const auto &use=s.scene.sets[i];
                if (!use.set || !use.layout || !use.layout->layout) continue;
                if (rt->desc.setMeta.find(use.set)==rt->desc.setMeta.end()) continue;
                restoreSets.push_back({i,&use});
            }
            std::sort(restoreSets.begin(),restoreSets.end(),[](const auto &a,const auto &b) {
                return a.second->order!=b.second->order?a.second->order<b.second->order:a.first<b.first;
            });
        }
        const auto lut=rt->desc.imageViews.find(d->lut);
        if (lut==rt->desc.imageViews.end() || lut->second.serial!=d->lutSerial) return miss("lut");
        auto target=hdr_scene_target(d->area.extent);
        if (!target) return miss("image");
        record.pins.push_back(target);
        record.pins.push_back(d->layout);
        for (const auto &[_,use]:restoreSets) record.pins.push_back(use->layout);
        // Nothing below can throw.
        VkClearValue clear{};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass=hdr_scene_pass();begin.framebuffer=target->framebuffer;
        begin.renderArea={{0,0},target->extent};
        begin.clearValueCount=1;begin.pClearValues=&clear;
        api.CmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,d->twin);
        for (u32 i=0;i<d->setCount;++i) if ((d->usedSets&(1u<<i)) && d->sets[i].set) {
            const auto &use=d->sets[i];
            api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,d->layout->layout,i,1,&use.set,
                                      u32(use.offsets.size()),use.offsets.data());
        }
        u32 strided{};
        for (u32 i=0;i<16;++i) if (d->dynamicStride && (d->vertices&(1u<<i))) strided|=1u<<i;
        bind_vertices(cmd,d->vertices,d->vb,d->sizes,d->strides,d->sized,strided,d->vertices2);
        if (d->indexed) {
            if (d->index2) d->index2(cmd,d->ib.buffer,d->ib.offset,d->indexSize,d->type);
            else api.CmdBindIndexBuffer(cmd,d->ib.buffer,d->ib.offset,d->type);
        }
        if (d->raster.viewport==RasterMode::Dynamic) api.CmdSetViewport(cmd,0,1,&d->viewport);
        if (d->raster.scissor==RasterMode::Dynamic) api.CmdSetScissor(cmd,0,1,&d->scissor);
        if (d->indexed) api.CmdDrawIndexed(cmd,d->count,d->instances,d->first,d->vertexOffset,d->start);
        else api.CmdDraw(cmd,d->count,d->instances,d->first,d->start);
        api.CmdEndRenderPass(cmd);
        if (!d->adopted) {
            if (s.pipeline) api.CmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,game_pipeline(s.pipeline));
            for (const auto &[slot,use]:restoreSets)
                api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,use->layout->layout,slot,1,&use->set,
                                          u32(use->offsets.size()),use->offsets.data());
            if (d->indexed && s.ib.buffer) {
                if (s.scene.index2) s.bindIndex2(cmd,s.ib.buffer,s.ib.offset,s.indexSize,s.type);
                else api.CmdBindIndexBuffer(cmd,s.ib.buffer,s.ib.offset,s.type);
            }
            if (d->vertices)
                bind_vertices(cmd,d->vertices,s.vb,s.sizes,s.strides,s.sized,s.scene.vertexStrides,s.bindVertices2);
            if (d->raster.viewport==RasterMode::Dynamic && s.scene.viewport.set) {
                const auto &v=s.scene.viewport;
                if (v.withCount) v.dispatchCount(cmd,u32(v.values.size()),v.values.data());
                else v.dispatch(cmd,v.first,u32(v.values.size()),v.values.data());
            }
            if (d->raster.scissor==RasterMode::Dynamic && s.scene.scissor.set) {
                const auto &r=s.scene.scissor;
                if (r.withCount) r.dispatchCount(cmd,u32(r.values.size()),r.values.data());
                else r.dispatch(cmd,r.first,u32(r.values.size()),r.values.data());
            }
        }
        latest={target,d->targetWidth,d->targetHeight,d->area.extent,d->lut,d->lutSerial,d->lutWidth,d->lutHeight};
        place({d->target,d->targetSerial,true});
        hdr_scene_expect("copy");
    } catch (...) {hdr_scene_lost("exception");}
}

// Hidden/HGRP/Blit, the game's plain full-screen copy. The vertex program of
// the last copy onto the stand-in, for vertex index i with s = (i<<1)&2 and
// t = i&2:
//   clip       = (2s-1, 2t-1)
//   position.x = clip.x*(1-2*flipX),  position.y = -clip.y*(1-2*flipY)
//   texcoord   = (s, 1-t)*scaleBias.xy + scaleBias.zw
// flipX and flipY are floats 1 and 2 of the 32-byte block; scaleBias is the
// vec4 at the start of the other block. Copies between the game's own images
// have only that other block and never flip. Interpolation is affine, so s and
// t may be taken as continuous. With a viewport over the whole target and a
// positive height, Vulkan puts target uv at u = (x+1)/2, v = (y+1)/2, v down:
//   flipX=0: u = s            flipX=1: u = 1-s       so s   = flipX ? 1-u : u
//   flipY=0: v = 1-t          flipY=1: v = t         so 1-t = flipY ? 1-v : v
// Each axis is then uv*scale+bias, or uv*(-scale)+(scale+bias) when flipped.
// Returns why the mapping is unknown, or null.
static const char *read_copy(const CommandState &s,const GraphicsPipeline &p,Blit &b) {
    const ef::Register *flips{},*blit{};
    u32 blocks=0;
    for (const auto &slot:p.vs.bindings) {
        if (!uniform(slot.type)) continue;
        ++blocks;
        if (slot.size==32 && !flips) flips=&slot;
        else blit=&slot;
    }
    if (blocks!=(flips?2u:1u) || !blit || blit->size<16) return "blit-blocks";
    float pass[8]{},sb[4];
    if ((flips && !read_block(s,*flips,pass,32)) || !read_block(s,*blit,sb,16)) return "blit-unmapped";
    b={{sb[0],sb[1]},{sb[2],sb[3]},{pass[1],pass[2]},true};
    for (u32 i=0;i<2;++i)
        if ((b.flip[i]!=0 && b.flip[i]!=1) || !std::isfinite(b.scale[i]) || !std::isfinite(b.bias[i]) ||
            std::abs(b.scale[i])<=0 || std::abs(b.scale[i])>=4) return "blit-values";
    return nullptr;
}
// The copy's own mapping, then the one from its source to the final pass.
static void chain_copy(const Blit &b,const float *map,float *out) {
    for (u32 i=0;i<2;++i) {
        const bool flipped=b.flip[i]!=0;
        out[i]=(flipped?-b.scale[i]:b.scale[i])*map[i];
        out[2+i]=(flipped?b.scale[i]+b.bias[i]:b.bias[i])*map[i]+map[2+i];
    }
}

void note_copy(const CommandState &s,const GraphicsPipeline &p,const SceneDrawArgs &args) noexcept {
    // Interface quads are indexed or larger; every full-screen pass is one triangle.
    const bool triangle=args.count==3 && !args.indexed;
    if (!triangle && !latest.scene) return;
    try {
        const auto &targets=s.dynamicTargets.known?s.dynamicTargets:p.targets;
        if (!targets.known || targets.colors!=1) return;
        const auto view=rt->desc.imageViews.find(attachment_view(s,targets,0));
        if (view==rt->desc.imageViews.end()) return;
        const auto target=view->second.image;
        const bool last=hdr_stand_in(target);
        if (!last && !triangle) return;
        const Traced *source{};
        u32 images=0;
        for (const auto &slot:p.ps.bindings) {
            if (!sampled(slot.type)) continue;
            ++images;
            u32 dynamic{};
            const auto *value=descriptor(s,slot,dynamic);
            const auto read=value?rt->desc.imageViews.find(value->image.imageView):rt->desc.imageViews.end();
            const auto *found=read==rt->desc.imageViews.end()?nullptr:trace(read->second.image);
            if (found && (!source || found->scene)) source=found;
        }
        Blit b;
        if (!last) {
            const auto image=rt->desc.images.find(target);
            if (image==rt->desc.images.end()) return;
            // A blended triangle lies over the picture that is already there.
            if (p.colour.slots[0]==ColourOutput::Mode::Blend && trace(target)) return;
            Traced t{target,image->second.serial};
            t.program=p.ps.moduleHash;
            t.verdict=verdict(p);
            if (source && images==1) {
                const auto &v=s.raster.viewport;
                const bool whole=v.mode==RasterMode::Fixed || (!v.value.x && !v.value.y &&
                    v.value.width==float(image->second.width) && v.value.height==float(image->second.height));
                const char *why=whole?read_copy(s,p,b):"blit-viewport";
                if (!why) {
                    // The copy shows what its source shows.
                    t.scene=source->scene;t.copies=source->copies+1;
                    chain_copy(b,source->map,t.map);
                    t.program=source->program;t.verdict=source->verdict;
                } else if (source->scene) t.verdict=why;
            }
            return place(t);
        }
        if (!source || !source->scene) {
            if (triangle && images) {
                if (source) unrecognised(*source);
                else if (latest.scene) miss("copy-source");
                else hdr_scene_lost("untraced");
                // The next frame's programs are its own.
                std::erase_if(traced,[](const Traced &t){return !t.scene;});
            }
            return;
        }
        if (const char *why=read_copy(s,p,b)) return miss(why);
        if (b!=shownBlit) {
            rt->log<<"HDR scene blit scale="<<b.scale[0]<<','<<b.scale[1]<<" bias="<<b.bias[0]<<','<<b.bias[1]
                   <<" flip="<<b.flip[0]<<','<<b.flip[1]<<std::endl;
            shownBlit=b;
        }
        // Each axis now addresses the whole final-pass target; the scene image
        // holds its render area from the origin, so it scales by target / area.
        SceneRecord r{latest.scene,latest.lut,latest.lutSerial,latest.lutWidth,latest.lutHeight};
        r.copies=source->copies;
        chain_copy(b,source->map,r.scaleBias);
        const float size[2]{float(latest.targetWidth)/float(latest.area.width),float(latest.targetHeight)/float(latest.area.height)};
        for (u32 i=0;i<4;++i) r.scaleBias[i]*=size[i&1];
        hdr_scene_register(target,std::move(r));
        // One last copy per final pass; later interface draws on the stand-in skip at once.
        latest={};
        traced.clear();
    } catch (...) {hdr_scene_lost("exception");}
}
}
