#include "vulkan/hooks.h"
#include "vulkan/runtime_state.h"
#include <type_traits>

namespace ef::vk {
namespace {
template<class T,class Fn,class List,class ListFn>
void set(VkCommandBuffer cmd,RasterValue<T> RecordedRaster::*field,u32 first,u32 count,const T *values,bool withCount,
         Fn RestoreTrace::*dispatch,Fn next,List SceneRestore::*sceneField,ListFn List::*sceneDispatch) {
    if (!track_meshes.load(std::memory_order_relaxed)) return;
    if (!rt->watchRaster.load(std::memory_order_relaxed) &&
        !(std::is_same_v<T,VkViewport> && rt->watchViewport.load(std::memory_order_relaxed))) return;
    std::unique_lock lock(rt->guard);
    auto it=rt->commands.find(cmd);
    if (it==rt->commands.end()) return;
    (it->second.raster.*field).set(first,count,values,withCount);
    auto &trace=it->second.restore;
    if (trace.tracked()) {
        if (first || count!=1 || !values || !next) trace.reject();
        trace.*dispatch=next;
        ++trace.revision;
    }
    if (it->second.scene.primary) {
        auto &sc=it->second.scene.*sceneField;
        if (!values || !count || !next) {sc.bad=true;}
        else {
            sc.set=true;
            sc.bad=false;
            sc.withCount=withCount;
            sc.first=first;
            sc.values.assign(values,values+count);
            sc.*sceneDispatch=next;
        }
    }
}
}

void onCmdSetViewport(PFN_vkCmdSetViewport next,VkCommandBuffer cmd,u32 first,u32 count,const VkViewport *values) {
    set(cmd,&RecordedRaster::viewport,first,count,values,false,&RestoreTrace::viewport,next,
        &SceneRestore::viewport,&decltype(SceneRestore::viewport)::dispatch);
    next(cmd,first,count,values);
}
void onCmdSetViewportWithCount(PFN_vkCmdSetViewportWithCount next,VkCommandBuffer cmd,u32 count,const VkViewport *values) {
    set(cmd,&RecordedRaster::viewport,0,count,values,true,&RestoreTrace::viewportCount,next,
        &SceneRestore::viewport,&decltype(SceneRestore::viewport)::dispatchCount);
    next(cmd,count,values);
}
void onCmdSetScissor(PFN_vkCmdSetScissor next,VkCommandBuffer cmd,u32 first,u32 count,const VkRect2D *values) {
    set(cmd,&RecordedRaster::scissor,first,count,values,false,&RestoreTrace::scissor,next,
        &SceneRestore::scissor,&decltype(SceneRestore::scissor)::dispatch);
    next(cmd,first,count,values);
}
void onCmdSetScissorWithCount(PFN_vkCmdSetScissorWithCount next,VkCommandBuffer cmd,u32 count,const VkRect2D *values) {
    set(cmd,&RecordedRaster::scissor,0,count,values,true,&RestoreTrace::scissorCount,next,
        &SceneRestore::scissor,&decltype(SceneRestore::scissor)::dispatchCount);
    next(cmd,count,values);
}
}
