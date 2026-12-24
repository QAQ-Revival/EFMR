#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include <cstring>
#include <algorithm>

namespace ef::vk {
VkResult VKAPI_CALL onCreateSampler(VkDevice d,const VkSamplerCreateInfo *info,
                                    const VkAllocationCallbacks *a,VkSampler *out) {
    auto result=api.CreateSampler(d,info,a,out);
    if (result==VK_SUCCESS && d==active.load()) {
        std::unique_lock lock(rt->guard);
        if (d==active.load()) rt->replaySamplers.created(*out,*info);
    }
    return result;
}
void VKAPI_CALL onDestroySampler(VkDevice d,VkSampler sampler,const VkAllocationCallbacks *a) {
    if (sampler && d==active.load()) {
        std::unique_lock lock(rt->guard);
        if (d==active.load()) rt->replaySamplers.removed(sampler);
    }
    api.DestroySampler(d,sampler,a);
}

static bool image_type(VkDescriptorType t) {
    return t<=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t==VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}
VkResult VKAPI_CALL onCreateDescriptorSetLayout(VkDevice d,const VkDescriptorSetLayoutCreateInfo *ci,const VkAllocationCallbacks *a,VkDescriptorSetLayout *out) {
    auto result=api.CreateDescriptorSetLayout(d,ci,a,out);
    if (result==VK_SUCCESS && d==active.load()) {
        u32 dyn=0;
        for (u32 i=0;i<ci->bindingCount;++i)
            if (dynamic(ci->pBindings[i].descriptorType)) dyn+=ci->pBindings[i].descriptorCount;
        {
            std::unique_lock lock(rt->guard);
            rt->desc.layoutDynamicCounts[*out]=dyn;
        }
    }
    if (result==VK_SUCCESS && d==active.load() && ci->bindingCount && !ci->flags) {
        auto shape=std::make_shared<SetShape>();
        shape->device=d;
        shape->replayBindings=!ci->pNext;
        shape->bindings.reserve(ci->bindingCount);
        for(u32 i=0;i<ci->bindingCount;++i) {
            const auto &b=ci->pBindings[i];
            if ((b.descriptorType==VK_DESCRIPTOR_TYPE_SAMPLER ||
                 b.descriptorType==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) && b.pImmutableSamplers)
                shape->replayBindings=false;
            if (b.descriptorType>VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT || b.descriptorCount>4096) return result;
            if (b.descriptorCount) shape->bindings.push_back({b.binding,b.descriptorType,b.descriptorCount});
        }
        std::sort(shape->bindings.begin(),shape->bindings.end(),[](auto &x,auto &y){return x.binding<y.binding;});
        u32 first=0;
        for(auto &b:shape->bindings) {
            b.first=first;
            first+=b.descriptorCount;
            b.dynamicFirst=shape->dynamicCount;
            if (dynamic(b.descriptorType)) shape->dynamicCount+=b.descriptorCount;
        }
        if (api.CreateDescriptorSetLayout(d,ci,nullptr,&shape->replica)==VK_SUCCESS) {
            std::unique_lock lock(rt->guard);
            rt->desc.shapes[*out]=shape;
        }
    }
    return result;
}
void VKAPI_CALL onDestroyDescriptorSetLayout(VkDevice d,VkDescriptorSetLayout layout,const VkAllocationCallbacks *a) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        rt->desc.shapes.erase(layout);
        rt->desc.layoutDynamicCounts.erase(layout);
    }
    api.DestroyDescriptorSetLayout(d,layout,a);
}
VkResult VKAPI_CALL onAllocateDescriptorSets(VkDevice d,const VkDescriptorSetAllocateInfo *ci,VkDescriptorSet *sets) {
    auto r=api.AllocateDescriptorSets(d,ci,sets);
    if (r==VK_SUCCESS && d==active.load()) {
        std::unique_lock lock(rt->guard);
        for(u32 i=0;i<ci->descriptorSetCount;++i) {
            auto it=rt->desc.shapes.find(ci->pSetLayouts[i]);
            if (it!=rt->desc.shapes.end()) rt->desc.sets[sets[i]]={ci->descriptorPool,it->second,++rt->desc.nextVersion};
            const auto dyn=rt->desc.layoutDynamicCounts.find(ci->pSetLayouts[i]);
            rt->desc.setMeta[sets[i]]={ci->descriptorPool,dyn==rt->desc.layoutDynamicCounts.end()?UINT32_MAX:dyn->second};
        }
    }
    return r;
}
VkResult VKAPI_CALL onFreeDescriptorSets(VkDevice d,VkDescriptorPool pool,u32 n,const VkDescriptorSet *sets) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        for (u32 i=0;i<n;++i) {
            rt->desc.sets.erase(sets[i]);
            rt->desc.setMeta.erase(sets[i]);
        }
    }
    return api.FreeDescriptorSets(d,pool,n,sets);
}
static void discard_pool(VkDevice d,VkDescriptorPool pool) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        std::erase_if(rt->desc.sets,[&](auto &v){return v.second.pool==pool;});
        std::erase_if(rt->desc.setMeta,[&](auto &v){return v.second.pool==pool;});
    }
}
VkResult VKAPI_CALL onResetDescriptorPool(VkDevice d,VkDescriptorPool pool,VkDescriptorPoolResetFlags flags) {
    discard_pool(d,pool);
    return api.ResetDescriptorPool(d,pool,flags);
}
void VKAPI_CALL onDestroyDescriptorPool(VkDevice d,VkDescriptorPool pool,const VkAllocationCallbacks *a) {
    discard_pool(d,pool);
    api.DestroyDescriptorPool(d,pool,a);
}

static void track_write(GameSet &set,u32 index,VkDescriptorType type,const void *data) {
    if (!data) return;
    if (set.values.empty() && !set.shape->bindings.empty()) {
        const auto &last=set.shape->bindings.back();
        set.values.reserve(std::min(last.first+last.descriptorCount,64u));
    }
    auto &entry=set.values[index];
    entry.samplerStamp=0;
    entry.bufferStamp=0;
    entry.imageStamp=0;
    if (buffer_type(type)) {
        memcpy(&entry.buffer,data,sizeof(entry.buffer));
        if (dynamic(type) || rt->watchRestore.load(std::memory_order_relaxed)) {
            auto buffer=rt->buffers.find(entry.buffer.buffer);
            if (buffer!=rt->buffers.end()) entry.bufferStamp=buffer->second.serial;
        }
    }
    else if (image_type(type)) {
        memcpy(&entry.image,data,sizeof(entry.image));
        if (type!=VK_DESCRIPTOR_TYPE_SAMPLER && rt->watchRestore.load(std::memory_order_relaxed)) {
            auto view=rt->desc.imageViews.find(entry.image.imageView);
            if (view!=rt->desc.imageViews.end()) entry.imageStamp=view->second.serial;
        }
        if (type==VK_DESCRIPTOR_TYPE_SAMPLER || type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
            entry.samplerStamp=rt->replaySamplers.stamp(entry.image.sampler);
    }
    else if (type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
        memcpy(&entry.texel,data,sizeof(entry.texel));
        const auto view=rt->desc.texelViews.find(entry.texel);
        if (view!=rt->desc.texelViews.end()) entry.bufferStamp=view->second.serial;
    }
}
void VKAPI_CALL onUpdateDescriptorSets(VkDevice d,u32 writes,const VkWriteDescriptorSet *w,u32 copies,const VkCopyDescriptorSet *c) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        auto &sets=rt->desc.sets;
        for(u32 i=0;i<writes;++i) {
            auto found=sets.find(w[i].dstSet);
            if (found==sets.end()) continue;
            found->second.version=++rt->desc.nextVersion;
            if (w[i].pNext) found->second.replayComplete=false;
            auto binding=found->second.shape->find(w[i].dstBinding);
            if (!binding) continue;
            if (w[i].dstArrayElement+w[i].descriptorCount>binding->descriptorCount) ++rt->desc.spanningWrites;
            auto type=w[i].descriptorType;
            for(u32 j=0;j<w[i].descriptorCount;++j) {
                const void *src=nullptr;
                if (buffer_type(type)) src=w[i].pBufferInfo+j;
                else if (image_type(type)) src=w[i].pImageInfo+j;
                else if (type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
                    src=w[i].pTexelBufferView+j;
                track_write(found->second,binding->first+w[i].dstArrayElement+j,type,src);
            }
        }
        for(u32 i=0;i<copies;++i) {
            auto from=sets.find(c[i].srcSet),to=sets.find(c[i].dstSet);
            if (to==sets.end()) continue;
            to->second.version=++rt->desc.nextVersion;
            if (c[i].pNext || from==sets.end() || !from->second.replayComplete)
                to->second.replayComplete=false;
            auto dst=to->second.shape->find(c[i].dstBinding);
            if (!dst) continue;
            auto src=from==sets.end()?nullptr:from->second.shape->find(c[i].srcBinding);
            if (c[i].dstArrayElement+c[i].descriptorCount>dst->descriptorCount ||
                (src && c[i].srcArrayElement+c[i].descriptorCount>src->descriptorCount)) ++rt->desc.spanningCopies;
            for(u32 j=0;j<c[i].descriptorCount;++j) {
                auto key=dst->first+c[i].dstArrayElement+j;
                if (src) {
                    auto original=from->second.values.find(src->first+c[i].srcArrayElement+j);
                    if (original!=from->second.values.end()) {
                        const auto value=original->second;
                        to->second.values[key]=value;
                        continue;
                    }
                }
                to->second.values.erase(key);
            }
        }
    }
    api.UpdateDescriptorSets(d,writes,w,copies,c);
}

VkResult onCreateDescriptorUpdateTemplate(PFN_vkCreateDescriptorUpdateTemplate next,VkDevice d,const VkDescriptorUpdateTemplateCreateInfo *ci,
        const VkAllocationCallbacks *a,VkDescriptorUpdateTemplate *out) {
    auto r=next(d,ci,a,out);
    if (r==VK_SUCCESS && d==active.load() && ci->templateType==VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET) {
        std::unique_lock lock(rt->guard);
        rt->desc.templates[*out].assign(ci->pDescriptorUpdateEntries,ci->pDescriptorUpdateEntries+ci->descriptorUpdateEntryCount);
    }
    return r;
}
void onDestroyDescriptorUpdateTemplate(PFN_vkDestroyDescriptorUpdateTemplate next,VkDevice d,VkDescriptorUpdateTemplate t,const VkAllocationCallbacks *a) {
    if (d==active.load()) {std::unique_lock lock(rt->guard);rt->desc.templates.erase(t);}
    next(d,t,a);
}
void onUpdateDescriptorSetWithTemplate(PFN_vkUpdateDescriptorSetWithTemplate next,VkDevice d,VkDescriptorSet set,VkDescriptorUpdateTemplate t,const void *data) {
    if (d==active.load()) {
        std::unique_lock lock(rt->guard);
        auto &registry=rt->desc;
        auto found=registry.sets.find(set);
        auto pattern=registry.templates.find(t);
        if (found!=registry.sets.end()) found->second.version=++registry.nextVersion;
        if (found!=registry.sets.end() && pattern==registry.templates.end()) found->second.replayComplete=false;
        if (found!=registry.sets.end() && pattern!=registry.templates.end()) {
            for(auto &e:pattern->second) {
                auto binding=found->second.shape->find(e.dstBinding);
                if (!binding) continue;
                if (e.dstArrayElement+e.descriptorCount>binding->descriptorCount) ++registry.spanningTemplates;
                for(u32 j=0;j<e.descriptorCount;++j)
                    track_write(found->second,binding->first+e.dstArrayElement+j,e.descriptorType,
                        static_cast<const unsigned char *>(data)+e.offset+e.stride*j);
            }
        }
    }
    next(d,set,t,data);
}
static void track_sets(VkCommandBuffer cmd,VkPipelineLayout layout,u32 first,u32 n,const VkDescriptorSet *sets,
                       u32 m,const u32 *offsets,bool complete=true) {
    if (active.load()) {
        std::unique_lock lock(rt->guard);
        auto &state=rt->commands[cmd];
        auto &trace=state.restore;
        if (trace.tracked()) {
            const auto found=rt->layouts.find(layout);
            if (!complete || found==rt->layouts.end() || !found->second->restoreId ||
                first>=state.sets.size() || n>state.sets.size()-first) trace.reject();
            else {
                if (trace.layout!=found->second->restoreId) trace.versions={};
                trace.layout=found->second->restoreId;
                ++trace.revision;
            }
        }
        if (state.scene.primary) {
            auto &sc=state.scene;
            const auto found=rt->layouts.find(layout);
            if (!complete || found==rt->layouts.end() || !found->second->layout ||
                first>=sc.sets.size() || n>sc.sets.size()-first) {
                sc.unboundSets=true;
                if (!sc.unboundWhy)
                    sc.unboundWhy=!complete?"bind-incomplete":(found==rt->layouts.end() || !found->second->layout)?"bind-layout":"bind-range";
            } else {
                u32 spos=0;
                bool ok=true;
                const auto order=++sc.setOrder;
                for (u32 i=0;i<n;++i) {
                    if (!sets[i]) {sc.sets[first+i]={};continue;}
                    const auto meta=rt->desc.setMeta.find(sets[i]);
                    u32 count=0;
                    if (meta!=rt->desc.setMeta.end() && meta->second.dynamicCount!=UINT32_MAX) {
                        count=meta->second.dynamicCount;
                    } else if (m) {
                        ok=false;
                        if (!sc.unboundWhy) sc.unboundWhy="bind-set-meta";
                        break;
                    }
                    if (count>m-spos) {
                        ok=false;
                        if (!sc.unboundWhy) sc.unboundWhy="bind-offsets";
                        break;
                    }
                    auto &dst=sc.sets[first+i];
                    dst.layout=found->second;
                    dst.set=sets[i];
                    dst.offsets.assign(offsets+spos,offsets+spos+count);
                    dst.order=order;
                    spos+=count;
                }
                if (!ok || spos!=m) {
                    sc.unboundSets=true;
                    if (!sc.unboundWhy) sc.unboundWhy="bind-offset-mismatch";
                }
            }
        }
        u32 pos=0;
        for(u32 i=0;i<n && first+i<state.sets.size();++i) {
            auto &binding=state.sets[first+i];
            binding={sets[i]};
            auto it=rt->desc.sets.find(sets[i]);
            if (trace.tracked()) {
                if (it==rt->desc.sets.end()) trace.reject();
                else trace.versions[first+i]=it->second.version;
            }
            if (it==rt->desc.sets.end()) {
                const auto meta=rt->desc.setMeta.find(sets[i]);
                if (meta!=rt->desc.setMeta.end() && meta->second.dynamicCount!=UINT32_MAX) {
                    const auto count=meta->second.dynamicCount;
                    if (count<=m-pos) pos+=count;
                    else if (m) pos=m;
                } else if (m) pos=m;
                continue;
            }
            auto count=it->second.shape->dynamicCount;
            if (count && count<=m-pos) {
                binding.offsets.assign(offsets+pos,offsets+pos+count);
                pos+=count;
            } else if (count) trace.reject();
        }
        if (pos!=m) trace.reject();
    }
}
// Dynamic offsets can only be divided between sets with known layouts.
static void track_compute(VkCommandBuffer cmd,VkPipelineLayout layout,u32 first,u32 n,const VkDescriptorSet *sets,
                          u32 m,const u32 *offsets,bool complete=true) {
    if (!active.load(std::memory_order_relaxed) || !rt->hunting.traces_compute()) return;
    std::unique_lock lock(rt->guard);
    const auto state=rt->commands.find(cmd);
    if (state==rt->commands.end() || !state->second.compute) return;
    auto &trace=*state->second.compute;
    if (!complete || first>=trace.sets.size() || n>trace.sets.size()-first) {trace.unknown=true;return;}
    u32 pos=0;
    for (u32 i=0;i<n;++i) {
        const auto known=rt->desc.sets.find(sets[i]);
        const u32 count=known==rt->desc.sets.end()?0:known->second.shape->dynamicCount;
        if ((known==rt->desc.sets.end() && m) || count>m-pos) {trace.unknown=true;return;}
        trace.sets[first+i]={layout,sets[i],{offsets+pos,offsets+pos+count},++trace.next,known!=rt->desc.sets.end()};
        pos+=count;
    }
    if (pos!=m) trace.unknown=true;
}
void VKAPI_CALL onCmdBindDescriptorSets(VkCommandBuffer cmd,VkPipelineBindPoint point,VkPipelineLayout layout,
        u32 first,u32 n,const VkDescriptorSet *sets,u32 m,const u32 *offsets) {
    if (point==VK_PIPELINE_BIND_POINT_GRAPHICS) track_sets(cmd,layout,first,n,sets,m,offsets);
    else if (point==VK_PIPELINE_BIND_POINT_COMPUTE) track_compute(cmd,layout,first,n,sets,m,offsets);
    api.CmdBindDescriptorSets(cmd,point,layout,first,n,sets,m,offsets);
}
void onCmdBindDescriptorSets2(PFN_vkCmdBindDescriptorSets2 next,VkCommandBuffer cmd,const VkBindDescriptorSetsInfo *i) {
    if (i->stageFlags&VK_SHADER_STAGE_COMPUTE_BIT)
        track_compute(cmd,i->layout,i->firstSet,i->descriptorSetCount,i->pDescriptorSets,i->dynamicOffsetCount,
                      i->pDynamicOffsets,!i->pNext && i->layout);
    if (i->stageFlags&VK_SHADER_STAGE_ALL_GRAPHICS)
        track_sets(cmd,i->layout,i->firstSet,i->descriptorSetCount,i->pDescriptorSets,i->dynamicOffsetCount,
                   i->pDynamicOffsets,!i->pNext && (i->stageFlags&VK_SHADER_STAGE_VERTEX_BIT) &&
                   (i->stageFlags&VK_SHADER_STAGE_FRAGMENT_BIT));
    else if (i->stageFlags&(VK_SHADER_STAGE_TASK_BIT_EXT|VK_SHADER_STAGE_MESH_BIT_EXT)) {
        invalidateReplay(cmd);
        sceneUnbound(cmd,"vkCmdBindDescriptorSets2-mesh");
    }
    next(cmd,i);
}

const Descriptor *compute_descriptor(const ComputeTrace &trace,const ef::Register &slot,u32 &offset) {
    if (slot.set>=trace.sets.size() || !trace.sets[slot.set].registered) return nullptr;
    const auto &use=trace.sets[slot.set];
    auto set=rt->desc.sets.find(use.set);
    if (set==rt->desc.sets.end()) return nullptr;
    auto b=set->second.shape->find(slot.binding);
    if (!b) return nullptr;
    auto elem=set->second.values.find(b->first);
    if (elem==set->second.values.end()) return nullptr;
    if (dynamic(b->descriptorType)) {
        if (b->dynamicFirst>=use.offsets.size()) return nullptr;
        offset=use.offsets[b->dynamicFirst];
    }
    return &elem->second;
}
const Descriptor *descriptor(const CommandState &s,const ef::Register &slot,u32 &offset) {
    return BoundSets{}.find(s,slot,offset);
}
GameSet *BoundSets::set(const CommandState &s,u32 index) {
    if (index>=s.sets.size()) return nullptr;
    if (!(known&(1u<<index))) {
        known|=1u<<index;
        const auto found=rt->desc.sets.find(s.sets[index].set);
        if (found!=rt->desc.sets.end()) sets[index]=&found->second;
    }
    return sets[index];
}
const ImageFacts *BoundSets::image(const CommandState &s,const ef::Register &slot) {
    auto *set=this->set(s,slot.set);
    const auto *b=set?set->shape->find(slot.binding):nullptr;
    if (!b) return nullptr;
    auto &registry=rt->desc;
    if (set->imagesVersion!=set->version || set->imagesRevision!=registry.imageRevision) {
        set->images.assign(set->images.size(),{});
        set->imagesVersion=set->version;
        set->imagesRevision=registry.imageRevision;
    }
    if (b->first>=set->images.size()) set->images.resize(b->first+1);
    auto &facts=set->images[b->first];
    if (!facts.known) {
        facts.known=true;
        const auto entry=set->values.find(b->first);
        const auto view=entry==set->values.end()?registry.imageViews.end():registry.imageViews.find(entry->second.image.imageView);
        const auto image=view==registry.imageViews.end()?registry.images.end():registry.images.find(view->second.image);
        if (image!=registry.images.end()) {
            const auto &source=image->second;
            facts.present=true;
            facts.hash=source.hash;
            facts.format=view->second.format?view->second.format:source.format;
            facts.sized=source.width>4 || source.height>4;
        }
    }
    return facts.present?&facts:nullptr;
}
const Descriptor *BoundSets::find(const CommandState &s,const ef::Register &slot,u32 &offset) {
    const auto *set=this->set(s,slot.set);
    if (!set) return nullptr;
    const auto &use=s.sets[slot.set];
    auto b=set->shape->find(slot.binding);
    if (!b) return nullptr;
    auto elem=set->values.find(b->first);
    if (elem==set->values.end()) return nullptr;
    if (dynamic(b->descriptorType)) {
        if (b->dynamicFirst>=use.offsets.size()) return nullptr;
        offset=use.offsets[b->dynamicFirst];
    }
    return &elem->second;
}
} // namespace ef::vk
