#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "indirect.h"
#include "vulkan/analysis/indirect_capture.h"
#include <type_traits>
#include "packet.h"

namespace ef::vk {
namespace {
bool wanted(const VkDrawIndexedIndirectCommand &d) {
    return d.indexCount && d.instanceCount && rt->scripts.wants_draw(
        DrawArgs{d.indexCount,d.firstIndex,d.vertexOffset,d.instanceCount,d.firstInstance});
}
bool wanted(const VkDrawIndirectCommand &d) {
    return d.vertexCount && d.instanceCount && d.firstVertex<=INT_MAX && rt->scripts.wants_draw(
        DrawArgs{0,0,int(d.firstVertex),d.instanceCount,d.firstInstance,d.vertexCount});
}

DrawEvent event(const VkDrawIndexedIndirectCommand &d) {
    return {d.indexCount,d.instanceCount,d.firstIndex,d.firstInstance,d.vertexOffset,true};
}
DrawEvent event(const VkDrawIndirectCommand &d) {
    return {d.vertexCount,d.instanceCount,d.firstVertex,d.firstInstance};
}

// Observing a command must not turn it into a sequence of direct draws.
// In particular, gl_DrawID may make splitting a multi-draw incorrect.
template<class List>
void observe(const CommandState &s,const List &draws,const char *reason) {
    auto &hunt=rt->hunting;
    const auto n=hunt.indirect_limit(draws.count);
    for (u32 i=0;i<n;++i) {
        if (draws.preserved(i)) continue;
        auto e=event(draws[i]);
        if (!e.count || !e.instances || !hunt.candidate(e.count,e.first,e.start)) continue;
        e.indirect=i+1;
        e.preserved=reason;
        if (e.indexed) e.hash=index_hash(s,e.first,e.count,false);
        hunt.consider(s,e);
    }
}

template<class List>
bool decode(VkCommandBuffer cmd,Bound args,Bound counter,u32 count,u32 stride,List &draws,bool allowMixed) {
    if (!count || !track_meshes.load()) return false;
    std::unique_lock lock(rt->guard);
    auto &m=rt->metrics;
    ++m.indirectCalls;
    auto state=rt->commands.find(cmd);
    const auto linked=state!=rt->commands.end() && rt->shader_watch()?
        rt->pipelines.find(state->second.pipeline):rt->pipelines.end();
    const bool shader=linked!=rt->pipelines.end() && linked->second.shader_commands(rt->scripts.follow_active());
    // Hidden mods omit nothing here. Expanded draws reach scripted_draw.
    const bool skipOnly=shader && !rt->mods.hidden() && !linked->second.regexCommands && linked->second.overrides->skipOnly &&
        (!rt->scripts.defined("$\\efmiv1\\enable_mods") || rt->scripts.value("$\\efmiv1\\enable_mods")!=0);
    auto &miss=m.indirectMiss;
    auto omit=[&] {
        ++miss.shaderSkips;
        draws.count=0;
        return true;
    };
    auto unresolved=[&](uint64_t &reason) {
        ++reason;
        ++m.indirectUnresolved;
        rt->hunting.unknown_indirect();
        // A bare shader-wide skip has no draw parameters or side effects.
        // Never evaluate conditions with guessed counts or a previous frame.
        if (skipOnly) return omit();
        if (state!=rt->commands.end() && rt->hunting.arguments())
            sample_indirect(cmd,state->second,args,counter,count,stride,std::is_same_v<List,IndirectDraws>);
        return false;
    };
    if (state==rt->commands.end()) return unresolved(miss.state);
    auto &s=state->second;
    rt->clock.drew=true;
    const auto writes=s.indices?std::span<const IndexWrite>(s.indices->writes):std::span<const IndexWrite>{};
    if (counter.buffer) {
        auto it=rt->buffers.find(counter.buffer);
        if (it==rt->buffers.end() || !List::read_count(writes,it->second,counter,count))
            return unresolved(miss.counter);
        if (!count) {++m.indirectKnown;return false;}
    }
    auto it=rt->buffers.find(args.buffer);
    if (it==rt->buffers.end()) return unresolved(miss.state);
    if (it->second.gpuWritable) return unresolved(miss.writable);
    if (!it->second.indirect) return unresolved(miss.usage);
    if (writes.empty()) return unresolved(miss.noWrites);
    if (!draws.load(writes,it->second,args,count,stride,allowMixed)) return unresolved(miss.unknownBytes);
    if (draws.opaque.any()) {
        ++miss.partial;
        rt->hunting.unknown_indirect();
    } else ++m.indirectKnown;
    auto pipeline=shader?linked:rt->pipelines.find(s.pipeline);
    if (pipeline==rt->pipelines.end() || !pipeline->second.fixed) {
        if (skipOnly) return omit();
        if (rt->hunting.active()) observe(s,draws,"pipeline");
        return false;
    }
    // Splitting a multi-draw changes the shader's DrawIndex. Leave the
    // entire command untouched if its value might be observed.
    auto &vs=pipeline->second.vs;
    if (count>1 && (vs.stage!=VK_SHADER_STAGE_VERTEX_BIT || vs.drawIndex)) {
        ++m.indirectDrawIndex;
        if (skipOnly) return omit();
        if (rt->hunting.active()) observe(s,draws,"draw-index");
        return false;
    }
    for (u32 i=0;i<count;++i) {
        if (!draws.preserved(i) && (shader || wanted(draws[i]))) {
            const auto preserved=draws.opaque.count();
            draws.omitOpaque=skipOnly;
            if (skipOnly) miss.shaderRecords+=preserved;
            else miss.preserved+=preserved;
            m.indirectDraws+=count-preserved;
            return true;
        }
    }
    if (rt->hunting.active()) observe(s,draws,"unmatched");
    return false;
}

// One known count is required even when the argument records are mixed.
// Consecutive opaque commands stay together at their original offsets.
template<class List,class Original,class Emit>
void dispatch_mixed(const List &draws,VkCommandBuffer cmd,Bound args,u32 stride,Original original,Emit emit) {
    for (u32 i=0;i<draws.count;) {
        if (!draws.preserved(i)) {
            emit(draws[i],i+1);
            ++i;
            continue;
        }
        const auto first=i++;
        while (i<draws.count && draws.preserved(i)) ++i;
        if (!draws.omitOpaque) original(cmd,args.buffer,args.offset+VkDeviceSize(first)*stride,i-first,stride);
    }
}

bool expand(VkCommandBuffer cmd,Bound args,Bound counter,u32 count,u32 stride) {
    IndirectDraws draws;
    if (!decode(cmd,args,counter,count,stride,draws,api.CmdDrawIndexedIndirect!=nullptr)) return false;
    dispatch_mixed(draws,cmd,args,stride,api.CmdDrawIndexedIndirect,[&](const auto &d,u32 ordinal) {
        dispatch_indexed(cmd,d.indexCount,d.instanceCount,d.firstIndex,d.vertexOffset,d.firstInstance,ordinal);
    });
    return true;
}

bool expand_vertices(VkCommandBuffer cmd,Bound args,Bound counter,u32 count,u32 stride) {
    if (!track_meshes.load() || (!rt->watchVertices.load(std::memory_order_relaxed) && !rt->hunting.nonindexed())) return false;
    VertexIndirectDraws draws;
    if (!decode(cmd,args,counter,count,stride,draws,api.CmdDrawIndirect!=nullptr)) return false;
    dispatch_mixed(draws,cmd,args,stride,api.CmdDrawIndirect,[&](const auto &d,u32 ordinal) {
        dispatch_vertices(api.CmdDraw,cmd,d.vertexCount,d.instanceCount,d.firstVertex,d.firstInstance,ordinal);
    });
    return true;
}
}
void onCmdDrawIndirect(PFN_vkCmdDrawIndirect next,VkCommandBuffer cmd,VkBuffer args,
                       VkDeviceSize offset,u32 count,u32 stride) {
    if (!expand_vertices(cmd,{args,offset},{},count,stride)) next(cmd,args,offset,count,stride);
}
void onCmdDrawIndirectCount(PFN_vkCmdDrawIndirectCount next,VkCommandBuffer cmd,VkBuffer args,
                            VkDeviceSize offset,VkBuffer counter,VkDeviceSize countOffset,u32 maximum,u32 stride) {
    if (!expand_vertices(cmd,{args,offset},{counter,countOffset},maximum,stride))
        next(cmd,args,offset,counter,countOffset,maximum,stride);
}
void onCmdDrawIndexedIndirect(PFN_vkCmdDrawIndexedIndirect next,VkCommandBuffer cmd,VkBuffer args,
                              VkDeviceSize offset,u32 count,u32 stride) {
    if (!expand(cmd,{args,offset},{},count,stride)) next(cmd,args,offset,count,stride);
}
void onCmdDrawIndexedIndirectCount(PFN_vkCmdDrawIndexedIndirectCount next,VkCommandBuffer cmd,VkBuffer args,
                                   VkDeviceSize offset,VkBuffer countBuffer,VkDeviceSize countOffset,u32 maximum,u32 stride) {
    if (!expand(cmd,{args,offset},{countBuffer,countOffset},maximum,stride))
        next(cmd,args,offset,countBuffer,countOffset,maximum,stride);
}
} // namespace ef::vk
