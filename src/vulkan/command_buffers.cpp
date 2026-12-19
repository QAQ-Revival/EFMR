#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "vulkan/draw/hdr_twin.h"
#include "vulkan/frame/hdr_output.h"
#include <algorithm>

namespace ef::vk {
void invalidateReplay(VkCommandBuffer cmd) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end()) state->second.restore.drop_replay();
    auto record=rt->recordings.find(cmd);
    if (record!=rt->recordings.end()) retire_transparency(record->second);
}
void invalidateRestore(VkCommandBuffer cmd) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end()) {
        state->second.restore.reject();
        state->second.scene.primary=false;
    }
    auto record=rt->recordings.find(cmd);
    if (record!=rt->recordings.end()) retire_transparency(record->second);
}
static void update_scene_counter(VkCommandBuffer cmd,u32 SceneRestore::*field,int delta) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state==rt->commands.end() || !state->second.scene.primary) return;
    auto &v=state->second.scene.*field;
    if (delta>0) ++v;
    else if (v) --v;
}
void sceneQuery(VkCommandBuffer cmd,int delta) {update_scene_counter(cmd,&SceneRestore::activeQueries,delta);}
void sceneConditional(VkCommandBuffer cmd,int delta) {update_scene_counter(cmd,&SceneRestore::activeConditional,delta);}
void sceneTransform(VkCommandBuffer cmd,int delta) {update_scene_counter(cmd,&SceneRestore::activeTransform,delta);}
void sceneDynamic(VkCommandBuffer cmd) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end() && state->second.scene.primary) ++state->second.scene.dynamicStamp;
}
void sceneUnbound(VkCommandBuffer cmd,const char *why) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end() && state->second.scene.primary) {
        state->second.scene.unboundSets=true;
        if (!state->second.scene.unboundWhy) state->second.scene.unboundWhy=why;
    }
}
void sceneBadVertex(VkCommandBuffer cmd) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end() && state->second.scene.primary) state->second.scene.badVertex=true;
}
void sceneBadIndex(VkCommandBuffer cmd) {
    if (!track_meshes.load(std::memory_order_relaxed) || !rt->watchRestore.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(rt->guard);
    auto state=rt->commands.find(cmd);
    if (state!=rt->commands.end() && state->second.scene.primary) state->second.scene.badIndex=true;
}
static uint64_t version(VkBuffer b) {
    auto it=rt->buffers.find(b);
    return it==rt->buffers.end()?0:it->second.serial;
}
VkResult VKAPI_CALL onAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *i, VkCommandBuffer *commands) {
    auto r = api.AllocateCommandBuffers(d, i, commands);
    if (r == VK_SUCCESS && d == active.load()) {
        std::unique_lock lock(rt->guard);
        for (u32 n=0;n<i->commandBufferCount;++n)
            rt->pools[commands[n]]={i->commandPool,i->level==VK_COMMAND_BUFFER_LEVEL_PRIMARY};
    }
    return r;
}
void VKAPI_CALL onFreeCommandBuffers(VkDevice d, VkCommandPool pool, u32 count, const VkCommandBuffer *commands) {
    if (d == active.load()) {
        std::unique_lock lock(rt->guard);
        for (u32 n = 0; n < count; ++n) {
            reset_recording(commands[n],true);
            rt->commands.erase(commands[n]);
            rt->pools.erase(commands[n]);
        }
    }
    api.FreeCommandBuffers(d, pool, count, commands);
}
void VKAPI_CALL onDestroyCommandPool(VkDevice d, VkCommandPool pool, const VkAllocationCallbacks *a) {
    if (d == active.load()) {
        std::unique_lock lock(rt->guard);
        std::erase_if(rt->pools, [pool](const auto &entry) {
            if (entry.second.pool != pool) return false;
            reset_recording(entry.first,true);
            rt->commands.erase(entry.first);
            return true;
        });
    }
    api.DestroyCommandPool(d, pool, a);
}
VkResult VKAPI_CALL onResetCommandPool(VkDevice d,VkCommandPool pool,VkCommandPoolResetFlags flags) {
    auto r=api.ResetCommandPool(d,pool,flags);
    if (d==active.load() && r==VK_SUCCESS) {
        std::unique_lock lock(rt->guard);
        for (auto &[cmd,bound]:rt->pools) if (bound.pool==pool) {
            reset_recording(cmd,(flags&VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)!=0);
            rt->commands.erase(cmd);
        }
    }
    return r;
}
VkResult VKAPI_CALL onResetCommandBuffer(VkCommandBuffer cmd,VkCommandBufferResetFlags flags) {
    auto result=api.ResetCommandBuffer(cmd,flags);
    if (result==VK_SUCCESS && active.load()) {
        std::unique_lock lock(rt->guard);
        reset_recording(cmd,(flags&VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)!=0);
        rt->commands.erase(cmd);
    }
    return result;
}
VkResult VKAPI_CALL onBeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *i) {
    auto r = api.BeginCommandBuffer(cmd, i);
    if (r == VK_SUCCESS && active.load()) {
        std::unique_lock lock(rt->guard);
        reset_recording(cmd,false);
        rt->commands[cmd] = {};
        if (rt->hunting.enabled()) {
            auto &s=rt->commands[cmd];
            s.huntRecording=++rt->nextResource;
            if (rt->hunting.reads_arguments() && !i->pNext && i->flags==VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) {
                auto pool=rt->pools.find(cmd);
                s.probePrimary=pool!=rt->pools.end() && pool->second.primary;
            }
            if (rt->hunting.traces_compute()) {
                s.inherited=(i->flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)!=0;
                if (!s.inherited) s.compute=std::make_unique<ComputeTrace>();
            }
        }
        if (rt->watchRestore.load(std::memory_order_relaxed) && rt->watchRaster.load(std::memory_order_relaxed) &&
            !(i->flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) {
            auto owner=rt->pools.find(cmd);
            if (owner!=rt->pools.end() && owner->second.primary) {
                auto &s=rt->commands[cmd];
                if (!i->pNext) {
                    s.restore.epoch=++rt->nextResource;
                    if (hdr_wanted()) s.restore.scene=s.restore.epoch;
                }
                if (hdr_wanted()) s.scene.primary=true;
            }
        }
        if ((i->flags&VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) && i->pInheritanceInfo)
            bind_framebuffer(rt->commands[cmd],i->pInheritanceInfo->framebuffer,nullptr);
    }
    return r;
}
void VKAPI_CALL onCmdBindPipeline(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline p) {
    // Game state keeps the original handle. Only the driver sees a twin.
    auto bound=p;
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS && track_meshes.load()) {
        std::unique_lock lock(rt->guard);
        auto &state=rt->commands[cmd];
        state.pipeline=p;
        bound=game_pipeline(p);
        if (state.raster.any() || state.blendConstants || state.restore.tracked() || state.scene.primary) {
            const auto it=rt->pipelines.find(p);
            state.raster.bind(it==rt->pipelines.end()?RasterRequirements{}:it->second.raster);
            if (it==rt->pipelines.end() || !it->second.dynamicBlend) state.blendConstants.reset();
            if (state.restore.tracked())
                state.restore.bind(it==rt->pipelines.end()?RestorePipeline{}:it->second.restore);
            if (state.scene.primary && (it==rt->pipelines.end() || !it->second.dynamicStride))
                state.scene.vertexStrides=0;
        }
    } else if (point==VK_PIPELINE_BIND_POINT_COMPUTE && active.load(std::memory_order_relaxed) &&
               rt->hunting.traces_compute()) {
        std::unique_lock lock(rt->guard);
        const auto state=rt->commands.find(cmd);
        if (state!=rt->commands.end() && state->second.compute) state->second.compute->pipeline=p;
    }
    api.CmdBindPipeline(cmd, point, bound);
}
void VKAPI_CALL onCmdSetBlendConstants(VkCommandBuffer cmd,const float values[4]) {
    if (track_meshes.load(std::memory_order_relaxed)) {
        std::unique_lock lock(rt->guard);
        auto state=rt->commands.find(cmd);
        if (state!=rt->commands.end()) {
            std::copy_n(values,4,state->second.blendConstants.emplace().begin());
            if (state->second.restore.tracked()) ++state->second.restore.revision;
        }
    }
    api.CmdSetBlendConstants(cmd,values);
}
void VKAPI_CALL onCmdBindIndexBuffer(VkCommandBuffer cmd, VkBuffer b, VkDeviceSize off, VkIndexType type) {
    if (active.load()) {
        std::unique_lock lock(rt->guard);
        auto &s = rt->commands[cmd];
        s.ib = {b, off};
        s.type = type;
        s.indexSize=0;
        if (s.restore.tracked()) {
            s.restore.index=version(b);s.restore.index2=false;
            ++s.restore.revision;
        }
        if (s.scene.primary) {s.scene.index2=false;s.scene.badIndex=false;}
    }
    api.CmdBindIndexBuffer(cmd, b, off, type);
}
void onCmdBindIndexBuffer2(PFN_vkCmdBindIndexBuffer2 next,VkCommandBuffer cmd, VkBuffer b, VkDeviceSize off, VkDeviceSize size, VkIndexType type) {
    if (active.load()) {
        std::unique_lock lock(rt->guard);
        auto &s=rt->commands[cmd];
        s.ib={b,off}; s.type=type; s.indexSize=size;
        s.bindIndex2=next;
        if (s.restore.tracked()) {
            s.restore.index=version(b);s.restore.index2=true;
            ++s.restore.revision;
        }
        if (s.scene.primary) {s.scene.index2=true;s.scene.badIndex=false;}
    }
    next(cmd, b, off, size, type);
}
void VKAPI_CALL onCmdBindVertexBuffers(VkCommandBuffer cmd, u32 first, u32 n, const VkBuffer *b, const VkDeviceSize *o) {
    if (track_meshes.load()) {
        std::unique_lock lock(rt->guard);
        auto &s = rt->commands[cmd];
        if (s.restore.tracked() && (first>=s.vb.size() || n>s.vb.size()-first)) s.restore.reject();
        if (s.scene.primary && (first>=s.vb.size() || n>s.vb.size()-first)) s.scene.badVertex=true;
        for (u32 i = 0; i < n && i + first < s.vb.size(); ++i) {
            s.vb[first+i] = {b[i], o[i]};s.sized[first+i]=false;
            if (s.restore.tracked()) {s.restore.vertices[first+i]=version(b[i]);++s.restore.revision;}
        }
    }
    api.CmdBindVertexBuffers(cmd, first, n, b, o);
}
void onCmdBindVertexBuffers2(PFN_vkCmdBindVertexBuffers2 next,VkCommandBuffer cmd, u32 first, u32 n, const VkBuffer *b,
        const VkDeviceSize *off, const VkDeviceSize *sizes, const VkDeviceSize *strides) {
    if (track_meshes.load()) {
        std::unique_lock lock(rt->guard);
        auto &s=rt->commands[cmd];
        if (s.restore.tracked() && (first>=s.vb.size() || n>s.vb.size()-first)) s.restore.reject();
        if (s.scene.primary && (first>=s.vb.size() || n>s.vb.size()-first)) s.scene.badVertex=true;
        for (u32 i=0;i<n && first+i<s.vb.size();++i) {
            s.vb[first+i]={b[i],off[i]};
            s.sized[first+i]=sizes!=nullptr;
            if (sizes) s.sizes[first+i]=sizes[i];
            if (strides) {s.strides[first+i]=strides[i];s.dynamicStride[first+i]=true;}
            if (s.restore.tracked()) {
                s.restore.vertices[first+i]=version(b[i]);
                if (strides) s.restore.strides|=1u<<(first+i);
                ++s.restore.revision;
            }
            if (s.scene.primary && strides) s.scene.vertexStrides|=1u<<(first+i);
        }
        s.bindVertices2=next;
        s.dynamicBindings=std::any_of(s.sized.begin(),s.sized.end(),[](bool v){return v;});
    }
    next(cmd, first, n, b, off, sizes, strides);
}
void onCmdExecuteCommands(PFN_vkCmdExecuteCommands next,VkCommandBuffer cmd,u32 count,const VkCommandBuffer *children) {
    if (active.load()) {
        std::unique_lock lock(rt->guard);
        auto &parent=rt->commands[cmd];
        parent.pipeline=nullptr;
        parent.raster={};
        parent.blendConstants.reset();
        parent.restore.reject();
        parent.scene.clear_bindings();
        for (u32 i=0;i<count;++i) {
            auto found=rt->commands.find(children[i]);
            if (found==rt->commands.end() || children[i]==cmd) continue;
            parent.indexed+=found->second.indexed;
            parent.lastScript=std::max(parent.lastScript,found->second.lastScript);
            if (const auto &child=found->second.indices) {
                auto &writes=index_commands(parent).writes;
                writes.insert(writes.end(),child->writes.begin(),child->writes.end());
            }
            const auto &checks=found->second.instances;
            if (!checks.empty() && parent.instances.size()<512)
                parent.instances.insert(parent.instances.end(),checks.begin(),checks.end());
        }
        if (has_luminance_requests()) adopt_luminance(cmd,parent,count,children);
        if (scene_twins_live()) adopt_scene(cmd,parent,count,children);
        // Executed recordings leave the caller's bindings undefined.
        if (parent.compute) parent.compute->forget();
    }
    next(cmd,count,children);
}
} // namespace ef::vk
