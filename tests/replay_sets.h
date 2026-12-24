#pragma once
#include "replay_resources.h"

namespace ttl_test {
// Use the same packed donor indices as make_set. The replacement shares
// sampled views with the donor, but changes its dynamic CB and fade record.
inline ttl::ReplayResources provision(const Device &dev,const std::shared_ptr<Resources> &resources,
                                      ttl::SamplerCache &cache,vk::DescriptorState &registry) {
    auto &r=*resources;
    ttl::ReplayResources ledger;
    ledger.cmd=dev.cmd;ledger.pool=r.pool;ledger.poolOwner=resources;ledger.screen=extent;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(dev.gpu,&props);
    ledger.uniformAlignment=props.limits.minUniformBufferOffsetAlignment;
    ledger.storageAlignment=props.limits.minStorageBufferOffsetAlignment;
    ledger.buffers[r.data]={sizeof(ReplayData),resources,true};
    ledger.opacity[{r.data,7*256}]={1,0,0,2};
    ledger.opacity[{r.data,8*256}]={.5f,0,0,2};
    for (auto view:r.images.colors.views) ledger.images.emplace(view,resources);
    vk::GameSet source;
    auto view=[&](U index,VkSampler sampler=VK_NULL_HANDLE) {
        return VkDescriptorImageInfo{sampler,r.images.colors.views[index],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    };
    for (U i=0;i<5;++i) {
        const U slot=i==0?0:i<3?1:2;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=i<3?r.gamePool:r.pool;ai.descriptorSetCount=1;ai.pSetLayouts=&r.shapes[slot];
        VK(vkAllocateDescriptorSets(r.d,&ai,&r.sets[i]));
        if (i!=2) {source={};source.shape=std::make_shared<vk::SetShape>();source.shape->replayBindings=true;}
        source.values.reserve(8); // the writes point into it
        std::vector<VkWriteDescriptorSet> writes;
        std::vector<VkCopyDescriptorSet> copies;
        std::vector<vk::Recording::Replacement> updates;
        updates.reserve(6);
        U first=0;
        for (auto b:layoutOf(slot)) {
            if (i==3 && b.binding==3) continue;
            if (i!=2) {
                source.shape->bindings.push_back({b.binding,b.descriptorType,1,first,source.shape->dynamicCount});
                if (vk::dynamic(b.descriptorType)) ++source.shape->dynamicCount;
            }
            const auto index=first++;
            if (i==2 && b.binding!=0 && b.binding!=4 && b.binding!=5) {
                VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
                copy.srcSet=r.sets[1];copy.dstSet=r.sets[i];
                copy.srcBinding=copy.dstBinding=b.binding;copy.descriptorCount=1;
                copies.push_back(copy);
                continue;
            }
            vk::Descriptor entry{};
            if (b.binding==0) entry.buffer={r.data,i<2?0ull:i==2?1024ull:(i+2)*256ull,16};
            else if (slot==0) entry.buffer={r.data,10*256,16};
            else if (slot==2) entry.image=view(b.binding==1?2:b.binding==2?i-3:7);
            else if (b.binding==1) entry.image=view(5);
            else if (b.binding==2) entry.image.sampler=r.samplers[0];
            else if (b.binding==3) entry.image=view(6);
            else if (b.binding==4) entry.buffer={r.data,(12+i)*256ull,16};
            else entry.image=view(4,r.samplers[1]);
            if (entry.image.sampler) entry.samplerStamp=cache.stamp(entry.image.sampler);
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet=r.sets[i];write.dstBinding=b.binding;write.descriptorCount=1;write.descriptorType=b.descriptorType;
            if (i==2) {
                auto &record=updates.emplace_back(b.binding,b.descriptorType,entry.buffer,entry.image);
                if (entry.buffer.buffer) write.pBufferInfo=&record.buffer;else write.pImageInfo=&record.image;
            } else {
                auto &record=source.values[index]=entry;
                if (entry.buffer.buffer) write.pBufferInfo=&record.buffer;else write.pImageInfo=&record.image;
            }
            writes.push_back(write);
        }
        vkUpdateDescriptorSets(r.d,U(writes.size()),writes.data(),U(copies.size()),copies.data());
        if (i<2) {
            source.shape->device=dev.d;
            const auto bindings=layoutOf(slot);
            VkDescriptorSetLayoutCreateInfo shape{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            shape.bindingCount=U(bindings.size());shape.pBindings=bindings.data();
            VK(vkCreateDescriptorSetLayout(dev.d,&shape,nullptr,&source.shape->replica));
            r.layout->replayShapes[slot]=source.shape;
            source.pool=r.gamePool;
            registry.sets.emplace(r.sets[i],source);
        }
        if (i<3) CHECK(ledger.rememberSet(r.sets[i],r.layout->extended,slot,source,updates,r.gamePool,resources));
        else CHECK(ledger.rememberEffect(r.sets[i],r.layout->extended,slot,writes,r.pool,resources));
    }
    return ledger;
}
}
