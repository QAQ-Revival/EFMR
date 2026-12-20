#include "vulkan/runtime_state.h"
#include "vulkan/ttl/replay.h"
#include "vulkan/resources/images.h"
#include "shader/graphics.h"
#include "packet.h"
#include "depth_cutout.h"
#include "pipeline_recipe.h"
#include "variants.h"
#include <algorithm>
#include <cstring>

namespace ef::vk {
namespace {
bool rolling_auxiliary(const GraphicsPipeline &g,const Input &in) {
    // The rolling palette is common to colour and auxiliary draws. Only
    // accept the observed stencil pass with known, read-only depth state.
    if (!in.depth || g.dynamicDepth || !g.depthTest || g.depthWrite || !g.stencil ||
        g.depthCompare!=VK_COMPARE_OP_GREATER_OR_EQUAL || g.vs.t.empty()) return false;
    const auto &bones=g.vs.t.front();
    if (bones.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || bones.stride!=16 ||
        bones.descriptors!=1 || !bones.readOnly) return false;
    // EFMI's instance window can occupy CB2, CB1 or CB3. The shader may
    // access only part of the last record (e.g. 4091 of 4096 rows).
    for (auto slot:{2u,1u,3u}) {
        if (slot>=g.vs.cb.size()) continue;
        const auto &cb=g.vs.cb[slot];
        if (cb.size==65536 && cb.descriptors==1 && cb.indexed) return true;
    }
    return false;
}
}

void route_glow(const GraphicsPipeline &g,Input &in) {
    in.auxiliaryGlow=false;
    in.allowImplicitGlow=true;
    if (in.outputs!=3 || g.ps.stage!=VK_SHADER_STAGE_FRAGMENT_BIT) return;
    // Retain the implicit caller if it might also run a legacy callback.
    if (!in.fade && in.pixelFilter==-1)
        in.allowImplicitGlow=g.ps.outputs==3 && g.ps.uv0 && g.ps.color0;
    if (g.ps.outputs!=3 || !g.ps.color0 || g.ps.uv0 || g.ps.inputFormat[0] ||
        g.glow.enabled[0] || !g.pixelSource || !graphics_varyings(g.vs,g.ps)) return;
    auto &source=*g.pixelSource;
    if (!source.glowInput) source.glowInput=glow_input(source.original,g.ps);
    if (!source.glowInput->noSurface || in.allowImplicitGlow || in.singleRainSample || in.rainSlot>=0 ||
        std::any_of(in.materials.begin(),in.materials.end(),[](int slot){return slot>=0;})) return;
    // Both bone sources require the independent fragment evidence above.
    in.auxiliaryGlow=in.vertex.stride[0]?rolling_auxiliary(g,in):
        (in.vsSize[3]==4096 || in.vsSize[4]==4096);
}

namespace {
bool bind_effect(VkCommandBuffer cmd,GraphicsPipeline &layout,GraphicsPipeline::Variant &effect,const ef::Packet &packet,
                 BatchDraw &draw,bool rain,u32 customMask=0,CutoutError *failure=nullptr) {
    auto fail=[&](CutoutError why) {if (failure) *failure=why;return false;};
    const bool custom=customMask!=0;
    const bool shadow=effect.mode==FragmentMode::TranslucentShadow;
    auto visible=packet.noFade && !custom && !shadow?no_fade_pipeline(layout,&effect,draw.wide,rain):nullptr;
    const auto pipeline=custom?draw.pipeline:visible?visible:effect_pipeline(layout,effect,draw.wide,rain);
    if (!pipeline) return fail(CutoutError::Pipeline);
    draw.noFade=visible!=nullptr;
    auto d=rt->device;
    auto &recording=rt->recordings[cmd];
    std::array<std::shared_ptr<ef::Texture>,3> textures;
    std::array<VkImageView,3> views{};
    const bool legacy=effect.mode==FragmentMode::Script;
    const bool translated=legacy && !custom && rt->scripts.stats().maskRules;
    const auto activeMask=translated?packet.maskRule:0;
    if (activeMask && (activeMask>rt->scripts.shader_rules().size() ||
        !rt->scripts.shader_rules()[activeMask-1].mask)) return fail(CutoutError::Texture);
    if (legacy && !custom) {
        if (visible) recording.pins.push_back(layout.visibleScripts[draw.wide]);
        else pin_script(cmd,layout,draw.wide);
    }
    // A cutout-only shader uses binding 2 directly. Avoid allocating a
    // parameter buffer or a dummy emission texture for depth passes.
    const bool uniform=legacy || shadow || effect.mode==FragmentMode::Glow || effect.mode==FragmentMode::MaskedGlow;
    const bool mask=legacy || shadow || effect.mode==FragmentMode::Cutout || effect.mode==FragmentMode::MaskedGlow;
    bool used[]={uniform,uniform,mask,rain || translated};
    if (custom) for (u32 i=0;i<4;++i) used[i]=(customMask&(1u<<i))!=0;
    for (u32 i=0;i<views.size();++i) {
        if (!used[i+1]) continue;
        const auto &view=i==2 && translated?(activeMask?packet.slots.get(ef::DrawSlots::PixelViews,
            rt->scripts.shader_rules()[activeMask-1].mask->slot):rt->opaque):
            legacy?packet.slots.get(ef::DrawSlots::PixelViews,(custom?100:60)+i):
            i==2?packet.rainSample:i==1?packet.cutout:shadow?packet.opacity->mask:
            packet.glow?packet.glow->texture:rt->transparent;
        textures[i]=rt->kernels.image(view.data?view:((shadow || (i && !custom))?rt->opaque:rt->transparent));
        if (!textures[i] || !textures[i]->compatible()) return fail(CutoutError::Texture);
        if (!(views[i]=textures[i]->sampled(view.viewFormat))) return fail(CutoutError::View);
    }
    auto shift=packet.glow?packet.glow->shift:std::array<float,4>{};
    if (shadow) {
        const auto &p=*packet.opacity;
        shift={p.alpha,float(p.channel),float(p.invert),float(bool(p.mask.data))};
    }
    auto &last=recording.effects;
    if (!recording.replay && last.set && last.customMask==customMask && last.maskRule==activeMask && last.views==views && (legacy?
        last.params && !memcmp(last.params->data(),packet.params->data(),sizeof(*packet.params)):
        !last.params && last.shift==shift)) {
        draw.extra=last.set;
        draw.pipeline=pipeline;
        ++rt->metrics.effectsReused;
        return true;
    }
    auto &bank=recording.setPools[rt->fxLayout];
    if (!bank.remaining) {
        VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,32},{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,96}};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets=32;info.poolSizeCount=2;info.pPoolSizes=sizes;
        if (api.CreateDescriptorPool(d,&info,nullptr,&bank.pool)!=VK_SUCCESS) return fail(CutoutError::Pool);
        recording.descriptors.push_back(bank.pool);
        bank.remaining=32;
    }
    VkDescriptorBufferInfo buffer{};
    if (used[0]) {
        auto params=legacy?std::span<const float>(*packet.params):std::span<const float>(shift);
        std::array<float,1028> extended;
        if (translated) {
            std::copy(params.begin(),params.end(),extended.begin());
            extended[1024]=float(activeMask);
            extended[1025]=extended[1026]=extended[1027]=0;
            params=extended;
        }
        auto data=stream(cmd,{reinterpret_cast<const unsigned char *>(params.data()),params.size_bytes()});
        if (!data.buffer) return fail(CutoutError::Upload);
        buffer={data.buffer,data.offset,params.size_bytes()};
    }
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=bank.pool;ai.descriptorSetCount=1;ai.pSetLayouts=&rt->fxLayout;
    VkDescriptorSet set{};
    if (api.AllocateDescriptorSets(d,&ai,&set)!=VK_SUCCESS) return fail(CutoutError::Set);
    --bank.remaining;
    VkDescriptorImageInfo images[3]{};
    VkWriteDescriptorSet writes[4]{};
    u32 count=0;
    for (u32 i=0;i<std::size(used);++i) {
        if (!used[i]) continue;
        auto &w=writes[count++];
        w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet=set;w.dstBinding=i;w.descriptorCount=1;
        w.descriptorType=i?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        if (i) {
            if (recording.replay && !custom && !legacy)
                recording.replay->images.try_emplace(views[i-1],textures[i-1]);
            recording.pins.push_back(std::move(textures[i-1]));
            images[i-1]={nullptr,views[i-1],VK_IMAGE_LAYOUT_GENERAL};
            w.pImageInfo=&images[i-1];
        } else w.pBufferInfo=&buffer;
    }
    api.UpdateDescriptorSets(d,count,writes,0,nullptr);
    if (recording.replay && !custom && !legacy)
        recording.replay->rememberEffect(set,layout.layout->extended,layout.layout->extras,{writes,count},bank.pool);
    draw.extra=set;
    draw.pipeline=pipeline;
    last={legacy?packet.params:nullptr,shift,views,set,customMask,activeMask};
    ++rt->metrics.effectsBuilt;
    return true;
}
}

bool bind_custom_parameters(VkCommandBuffer cmd,GraphicsPipeline &layout,const ef::Packet &packet,BatchDraw &draw,u32 used) {
    return packet.params && bind_effect(cmd,layout,layout.script,packet,draw,false,used);
}

void prepare_fx(VkCommandBuffer cmd,GraphicsPipeline &layout,const ef::Input &input,const ef::Packet &packet,BatchDraw &draw) {
    if (input.translucentShadow && packet.opacity && !packet.opacity->lit && layout.recipe &&
        layout.layout && layout.layout->extended && layout.perVertex[0] && layout.perVertex[2]) {
        if (!layout.ps.uv0 && !layout.recipe->depthFragment) prepare_depth_cutout(layout);
        if (layout.ps.uv0 || layout.recipe->depthFragment) {
            layout.shadow.enabled[0]=true;
            if (bind_effect(cmd,layout,layout.shadow,packet,draw,false)) return;
        }
        if (!packet.cutout.data && !packet.params) return;
    }
    const bool rain=bool(packet.rainSample.data);
    if (packet.cutout.data && !layout.ps.outputs && !layout.ps.uv0 && !layout.vs.outputFormat[0]) {
        // A private vertex variant can only be reused for a draw with
        // its own evidence, even after the pipeline was built successfully.
        if (!input.depth || input.outputs || !has_mask_uv(layout,packet,draw)) {
            ++rt->metrics.unavailableCutouts;
            rt->metrics.cutoutMisses.note(input,layout,draw.wide,CutoutError::MeshUV);
            return;
        }
        if (!layout.masked.enabled[0]) prepare_depth_cutout(layout,true);
    } else if (packet.cutout.data && input.depth && !input.outputs && !layout.masked.enabled[0])
        prepare_depth_cutout(layout);
    auto &effect=layout.effect(bool(packet.glow),bool(packet.cutout.data),rain);
    CutoutError failure{};
    bool bound=bind_effect(cmd,layout,effect,packet,draw,rain,0,&failure);
    if (rain) {
        if (bound) ++rt->metrics.rainSamples;
        else {
            ++rt->metrics.unavailableRain;
            if (packet.glow || packet.cutout.data) bound=bind_effect(cmd,layout,effect,packet,draw,false,0,&failure);
        }
    }
    const bool maskOnly=bound && effect.mode==FragmentMode::Cutout;
    if (packet.cutout.data) {
        if (bound) {
            ++rt->metrics.cutouts;
            if (input.outputs && layout.ps.uv0) note_mask_uv(layout,packet,draw);
        }
        else {
            ++rt->metrics.unavailableCutouts;
            rt->metrics.cutoutMisses.note(input,layout,draw.wide,failure);
            if (packet.glow) bound=bind_effect(cmd,layout,layout.glow,packet,draw,false,0,&failure);
        }
    }
    if (packet.glow) {
        if (bound && !maskOnly) ++rt->metrics.emissions;
        else {
            ++rt->metrics.unavailableGlow;
            rt->metrics.glowMisses.note(input,layout,draw.wide,maskOnly,failure);
        }
    }
}
} // namespace ef::vk
