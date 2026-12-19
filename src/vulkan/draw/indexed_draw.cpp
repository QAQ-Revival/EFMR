#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "packet.h"
#include "hdr_twin.h"
#include "vulkan/frame/frame.h"
#include <algorithm>

namespace ef::vk {
std::optional<u32> index_hash(const CommandState &s,u32 first,u32 count,bool wanted) {
    const u32 width=s.type==VK_INDEX_TYPE_UINT16?2:s.type==VK_INDEX_TYPE_UINT32?4:0;
    auto ib=rt->buffers.find(s.ib.buffer);
    if (!width || !count || ib==rt->buffers.end()) return {};
    const auto end=(uint64_t(first)+count)*width;
    if ((s.indexSize && end>s.indexSize) || s.ib.offset>ib->second.size || end>ib->second.size-s.ib.offset) return {};
    const auto offset=s.ib.offset+uint64_t(first)*width,bytes=uint64_t(count)*width;
    const auto local=local_indices(s);
    const auto data=local?local->read(offset,bytes):mapped_bytes({s.ib.buffer,offset},bytes);
    if (data.size()!=bytes) {if (wanted) ++rt->metrics.unmapped;return {};}
    if (wanted) ++rt->metrics.tested;
    // Unsubmitted contents must never populate the shared per-frame memo.
    return (local || !wanted)?ef::crc32c(data.data(),data.size()):region_crc(ib->second,offset,data);
}

static bool replace(VkCommandBuffer cmd,u32 count,u32 instances,u32 first,int base,u32 start,u32 indirect) {
    std::unique_lock lock(rt->guard,std::try_to_lock);
    if (!lock) {
        const auto waiting=std::chrono::steady_clock::now();
        lock.lock();
        const auto ns=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-waiting).count());
        ++rt->metrics.lockStalls;
        rt->metrics.lockWait.ns+=ns;
        rt->metrics.longestLockNs=std::max(rt->metrics.longestLockNs,ns);
    }
    sample_focus(GetTickCount64());
    rt->clock.drew=true;
    auto found = rt->commands.find(cmd);
    if (found == rt->commands.end()) return false;
    ++found->second.indexed;
    if (rt->uiProbe.sampling()) rt->uiProbe.observe(cmd,found->second,count,instances,first,base,start);
    const DrawArgs args{count,first,base,instances,start};
    const bool wanted=rt->scripts.wants_draw(args);
    auto &s = found->second;
    if (count<=6 && instances==1 && !indirect && scene_twins_live())
        observe_scene(cmd,s,{count,instances,first,start,base,true});
    auto pipeline=rt->shader_watch()?rt->pipelines.find(s.pipeline):rt->pipelines.end();
    const bool shader=pipeline!=rt->pipelines.end() && pipeline->second.shader_commands(rt->scripts.follow_active());
    const bool capture=rt->hunting.candidate(count,first,start);
    if (!wanted && !capture && !shader) return false;
    uint64_t hunt{};
    const auto hash=wanted || capture?index_hash(s,first,count,wanted):std::optional<u32>{};
    if (rt->hunting.active() && rt->hunting.consider(s,{count,instances,first,start,base,true,hash,indirect},&hunt,cmd)) return true;
    if (!hash && !shader) {
        if (hunt) rt->hunting.resolve(hunt,{"original","indices"});
        return false;
    }
    if (shader || (wanted && rt->scripts.interested(*hash,args))) {
        if (rt->clock.before_script(GetTickCount64())) end_frame('D');
        s.lastScript=rt->clock.lastScript;
        try { return scripted_draw(cmd,s,hash.value_or(0),args,hunt,indirect!=0); }
        catch (...) {
            if (hunt) rt->hunting.resolve(hunt,{"fallback","exception"});
            ++rt->metrics.fallback;return false;
        }
    }
    if (hunt) rt->hunting.resolve(hunt,{"original"});
    return false;
}
void VKAPI_CALL onCmdDrawIndexed(VkCommandBuffer cmd, u32 count, u32 instances, u32 first, int base, u32 start) {
    dispatch_indexed(cmd,count,instances,first,base,start,0);
}
void dispatch_indexed(VkCommandBuffer cmd,u32 count,u32 instances,u32 first,int base,u32 start,u32 indirect) {
    ++rt->metrics.draws;
    if (!count || !instances || !active.load() || !replace(cmd,count,instances,first,base,start,indirect))
        api.CmdDrawIndexed(cmd, count, instances, first, base, start);
}
} // namespace ef::vk
