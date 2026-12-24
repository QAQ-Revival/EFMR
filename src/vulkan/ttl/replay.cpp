#include "replay.h"
#include "pending.h"
#include <algorithm>
#include <cmath>

namespace ef::ttl {
static bool ownedPool(const vk::Recording &recording,const ReplayResources &r,VkDescriptorPool pool) {
    return pool && recording.replay.get()==&r &&
        std::find(recording.descriptors.begin(),recording.descriptors.end(),pool)!=recording.descriptors.end();
}

std::weak_ptr<const Replay> Replay::freeze(vk::Recording &recording,const vk::GraphicsPipeline &g,
    const vk::CommandState &s,const vk::BatchDraw &b,
    std::shared_ptr<const ReplayPipeline> verified,const ReplayResources &resources,
    std::shared_ptr<LayerFrame> frame,CaptureDraw opacity,const ReplayOwners *context) {
    if (!verified || !verified->matches(g,s,b) || !resources.cmd ||
        (resources.pool && !resources.poolOwner && !ownedPool(recording,resources,resources.pool)) ||
        !resources.uniformAlignment || !frame ||
        frame->reserve(0)!=VK_SUCCESS ||
        !b.instances || !b.draw.count || b.maxVertex<0 || b.start>UINT32_MAX-(b.instances-1)) return {};
    auto input=ReplayInput::from(g.recipe->snapshot,g,s,b);
    if (!input || *input!=verified->input || input->extent.width!=resources.screen.width ||
        input->extent.height!=resources.screen.height) return {};
    auto replay=std::make_shared<Replay>();
    replay->cmd=resources.cmd;replay->pool=resources.pool;
    if (resources.poolOwner) replay->owners.push_back(resources.poolOwner);
    replay->frame=std::move(frame);replay->pipeline=std::move(verified);
    replay->draw=opacity;
    auto &draw=replay->draw;
    draw.count=b.draw.count;draw.first=b.draw.first;draw.base=b.draw.base;
    draw.instances=b.instances;draw.start=b.start;draw.flipViewport=input->flip;draw.litExtras=b.extra;
    if (!replay->collect(g,s,b,resources,recording,context)) return {};
    replay->pinIndex=recording.pins.size();
    recording.pins.push_back(replay);
    return replay;
}

bool Replay::collect(const vk::GraphicsPipeline &g,const vk::CommandState &s,const vk::BatchDraw &b,
                     const ReplayResources &r,vk::Recording &recording,const ReplayOwners *context) {
    auto hold=[&](const Pin &owner) {
        if (!owner) return false;
        if (std::none_of(owners.begin(),owners.end(),[&](const auto &held) {
            return !held.owner_before(owner) && !owner.owner_before(held);
        })) owners.push_back(owner);
        return true;
    };
    const bool local=recording.replay.get()==&r;
    auto buffer=[&](VkBuffer key,VkDeviceSize offset,VkDeviceSize bytes,bool storage=false) {
        if (!key || !bytes || bytes==VK_WHOLE_SIZE) return false;
        auto it=r.buffers.find(key);
        if (it!=r.buffers.end()) return offset<=it->second.bytes && bytes<=it->second.bytes-offset &&
            (!storage || it->second.frozenStorage) && hold(it->second.owner);
        if (!local || (storage && !r.storageUploads.contains({key,offset,bytes}))) return false;
        const auto *page=recording.page(key);
        return page && page->memory && offset<=page->used && bytes<=page->used-offset;
    };
    auto range=[&](VkDescriptorBufferInfo info,u32 dynamic,bool storage=false) {
        const auto alignment=storage?r.storageAlignment:r.uniformAlignment;
        return alignment && info.offset%alignment==0 && dynamic%alignment==0 &&
            info.offset<=VK_WHOLE_SIZE-dynamic && buffer(info.buffer,info.offset+dynamic,info.range,storage);
    };
    auto sampled=[&](Sample src) {
        auto it=r.images.find(src.view);
        return src.view && it!=r.images.end() && (src.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
               src.layout==VK_IMAGE_LAYOUT_GENERAL) && hold(it->second);
    };
    if (!range(draw.params,0) || draw.params.range<sizeof(MaskParams) ||
        !sampled(draw.mask) || !sampled(draw.cutout)) return false;
    const auto mask=r.opacity.find({draw.params.buffer,draw.params.offset});
    if (mask==r.opacity.end()) return false;
    const auto &params=mask->second;
    const bool cutout=pipeline->mode==FragmentMode::Cutout || pipeline->mode==FragmentMode::MaskedGlow;
    if (!std::isfinite(params.alpha) || params.channel>3 || params.invert>1 || params.flags>3 ||
        bool(params.flags&MaskParams::cutout)!=cutout) return false;
    ib=b.ib.buffer?b.ib:s.ib;
    indexType=b.ib.buffer?b.type:s.type;
    const auto width=indexType==VK_INDEX_TYPE_UINT32?4u:indexType==VK_INDEX_TYPE_UINT16?2u:0u;
    const auto end=(VkDeviceSize(draw.first)+draw.count)*width;
    if (!width || ib.offset%width || !buffer(ib.buffer,ib.offset,end) ||
        (!b.ib.buffer && s.indexSize && end>s.indexSize)) return false;
    for (const auto &v:pipeline->input.bindings) {
        const auto i=v.binding;
        auto source=b.vb[i].buffer?b.vb[i]:s.vb[i];
        const auto vertices=VkDeviceSize(b.maxVertex)+1;
        if (vertices>VK_WHOLE_SIZE/v.stride || !buffer(source.buffer,source.offset,vertices*v.stride) ||
            (!b.vb[i].buffer && s.sized[i] && vertices*v.stride>s.sizes[i])) return false;
        streams.push_back({i,source});
    }
    const u32 base=g.layout->extras;
    sets.assign(s.sets.begin(),s.sets.begin()+base);
    std::array<bool,8> replaced{};
    for (const auto &edit:b.sets) {
        if (edit.slot>=base || replaced[edit.slot] || !edit.original || edit.original!=s.sets[edit.slot].set ||
            !edit.replacement || edit.offsets.size()!=s.sets[edit.slot].offsets.size()) return false;
        sets[edit.slot]={edit.replacement,edit.offsets};
        replaced[edit.slot]=true;
    }
    // Only frozen sets with a known layout, contents and owner may survive
    // the end of the source pass. Offsets describe the effective set.
    std::vector<ReplayResources::Set> copies;
    auto check=[&](u32 slot,VkDescriptorSet set,std::span<const u32> offsets) {
        auto it=r.sets.find(set);
        if (!set) return false;
        const auto copy=context && slot<base;
        const ReplayResources::Set *src=nullptr;
        if (it!=r.sets.end()) {
            src=&it->second;
            if (src->slot!=slot || src->layout!=g.layout->extended ||
                (!hold(src->owner) && !ownedPool(recording,r,src->privatePool))) return false;
            if (copy) src=&copies.emplace_back(*src);
        } else if (copy && !replaced[slot]) {
            const auto found=context->descriptors.sets.find(set);
            if (found==context->descriptors.sets.end()) return false;
            auto &candidate=copies.emplace_back();
            candidate.slot=slot;candidate.layout=g.layout->extended;
            if (!ReplayResources::describeSet(candidate,found->second,{})) return false;
            src=&candidate;
        } else return false;
        if (copy && (!src->shape || !src->shape->replica || src->shape->device!=g.layout->d ||
            src->shape!=g.layout->replayShapes[slot] || !src->shape->replayBindings)) return false;
        size_t index=0;
        const auto &bindings=src->bindings;
        for (const auto &[binding,entry]:bindings) {
            if (vk::buffer_type(entry.type)) {
                if (vk::dynamic(entry.type) && index>=offsets.size()) return false;
                const auto offset=vk::dynamic(entry.type)?offsets[index++]:0;
                const bool storage=entry.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
                                   entry.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
                if (!range(entry.buffer,offset,storage)) {
                    if (!copy || !context->pending || storage) return false;
                    auto &frozen=copies.back().bindings.at(binding).buffer;
                    if (!context->pending->snapshot(frozen,entry.resourceStamp,offset) || !range(frozen,0)) return false;
                    if (vk::dynamic(entry.type)) sets[slot].offsets[index-1]=0;
                }
            } else {
                const bool combined=entry.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                if (!combined && entry.type!=VK_DESCRIPTOR_TYPE_SAMPLER &&
                    entry.type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) return false;
                if ((combined || entry.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) && !sampled(entry.image)) {
                    if (!copy || !context->pending ||
                        !context->pending->retain(entry.image,entry.resourceStamp,context->descriptors)) return false;
                }
                if (combined || entry.type==VK_DESCRIPTOR_TYPE_SAMPLER) {
                    if (copy) {
                        if (!entry.samplerStamp || context->samplers.stamp(entry.sampler)!=entry.samplerStamp) return false;
                        continue;
                    }
                    auto sampler=r.samplers.find(entry.sampler);
                    if (!entry.sampler || entry.samplerStamp || sampler==r.samplers.end() || !hold(sampler->second)) return false;
                }
            }
        }
        if (index!=offsets.size()) return false;
        if (slot<base) return ReplayResources::proves(g,*src);
        if (pipeline->rain!=bindings.contains(3) ||
            (pipeline->rain && bindings.at(3).type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)) return false;
        if (pipeline->mode==FragmentMode::Glow || pipeline->mode==FragmentMode::MaskedGlow) {
            if (!bindings.contains(0) || bindings.at(0).type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                bindings.at(0).buffer.range<16 || !bindings.contains(1) ||
                bindings.at(1).type!=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) return false;
        }
        if (!cutout) return true;
        return bindings.contains(2) && bindings.at(2).type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
            bindings.at(2).image.view==draw.cutout.view && bindings.at(2).image.layout==draw.cutout.layout;
    };
    for (u32 i=0;i<base;++i) if (!check(i,sets[i].set,sets[i].offsets)) return false;
    for (auto io:{&g.vs,&g.ps}) for (const auto &reg:io->bindings) if (reg.set>=base) return false;
    if (draw.litExtras && !check(base,draw.litExtras,{})) return false;
    return !context || rewrite(recording,*context,copies);
}

bool Replay::current(VkCommandBuffer same,const vk::Recording &recording) const noexcept {
    return cmd && same==cmd && pinIndex<recording.pins.size() && recording.pins[pinIndex].get()==this;
}

void Replay::bind(const vk::Loader &api) const noexcept {
    for (u32 i=0;i<sets.size();++i) {
        const auto &s=sets[i];
        api.CmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline->layout->extended,
                                  i,1,&s.set,u32(s.offsets.size()),s.offsets.data());
    }
    for (const auto &v:streams) api.CmdBindVertexBuffers(cmd,v.slot,1,&v.data.buffer,&v.data.offset);
    api.CmdBindIndexBuffer(cmd,ib.buffer,ib.offset,indexType);
}

VkResult Replay::record(VkCommandBuffer command,const vk::Recording &recording,const vk::Loader &api) const {
    if (!current(command,recording) || !pool || frame->reserve(0)!=VK_SUCCESS ||
        !api.CmdBindDescriptorSets || !api.CmdBindVertexBuffers || !api.CmdBindIndexBuffer)
        return VK_ERROR_INITIALIZATION_FAILED;
    bind(api);
    return frame->record(*pipeline->capture,cmd,pool,draw);
}
}
