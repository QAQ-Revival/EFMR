#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include "frame/frame.h"
#include "frame/hdr_output.h"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <chrono>
#include <set>
#include <string>
#include <type_traits>

namespace ef::vk {
namespace {
using Clock=std::chrono::steady_clock;
uint64_t elapsed_ns(Clock::time_point start) {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
}

template<class Submit> void note_submission(VkDevice device,VkQueue queue,u32 n,const Submit *submits,
                                            std::optional<IndexBatch> &batch) {
    std::unique_lock lock(rt->guard);
    if (active.load()!=device) return;
    u32 draws=0;
    uint64_t lastScript=0;
    bool signals=false;
    for (u32 i=0;i<n;++i) {
        const auto &s=submits[i];
        if constexpr (std::is_same_v<Submit,VkSubmitInfo>) signals|=s.signalSemaphoreCount!=0;
        else signals|=s.signalSemaphoreInfoCount!=0;
        auto note=[&](VkCommandBuffer cmd) {
            auto it=rt->commands.find(cmd);
            if (it==rt->commands.end()) return;
            if (auto &indices=it->second.indices;indices && !indices->writes.empty()) {
                if (!batch) batch.emplace();
                for (auto &write:indices->writes) apply_index_write(*batch,write);
                indices->local.clear();
                indices->applied=0;
            }
            draws+=it->second.indexed;
            lastScript=std::max(lastScript,it->second.lastScript);
            for (const auto &check:it->second.instances) {
                const auto bytes=check.window.read();
                if (bytes.empty()) {++rt->metrics.unavailableWindows;continue;}
                ++rt->metrics.checkedWindows;
                if (ef::mapped_crc(bytes.data(),bytes.size())!=check.digest && ++rt->metrics.changedWindows<=8)
                    rt->log<<"instance changed before submit ib="<<std::hex<<check.hash<<std::dec<<" frame="<<rt->frame<<'\n';
            }
            it->second.instances.clear();
        };
        if constexpr (std::is_same_v<Submit,VkSubmitInfo>) {
            for (u32 j=0;j<s.commandBufferCount;++j) note(s.pCommandBuffers[j]);
        } else {
            for (u32 j=0;j<s.commandBufferInfoCount;++j) note(s.pCommandBufferInfos[j].commandBuffer);
        }
    }
    const auto now=GetTickCount64();
    sample_focus(now);
    if (lastScript && rt->diagnostics.sampling()) rt->transitions.submit(signals);
    rt->clock.submission(GetCurrentThreadId(),draws,now,lastScript!=0,signals,reinterpret_cast<uintptr_t>(queue),lastScript);
}

// Time only the original queue call. A call can span a frame boundary;
// its entire CPU duration belongs to the interval in which it returns.
template<class Submit> VkResult submit(auto next,VkQueue q,u32 n,const Submit *submits,VkFence fence) {
    const auto device=active.load();
    if (!device) return next(q,n,submits,fence);
    std::optional<IndexBatch> batch;
    // A fence-only submit has no frame state. A signal-only batch still
    // has to reach the clock, even if it contains no command buffers.
    if (n) note_submission(device,q,n,submits,batch);
    const auto start=Clock::now();
    const auto result=next(q,n,submits,fence);
    const auto ns=elapsed_ns(start);
    if (active.load()!=device) return result;
    rt->metrics.note_submit(ns);
    // Inline and indirect writes can leave no index data to publish.
    // Avoid taking the recording lock again on those transfers.
    return batch && !batch->empty()?publish_indices(batch,result):result;
}
}

VkResult VKAPI_CALL onQueueSubmit(VkQueue q,u32 n,const VkSubmitInfo *submits,VkFence fence) {
    return submit(api.QueueSubmit,q,n,submits,fence);
}
VkResult onQueueSubmit2(PFN_vkQueueSubmit2 next,VkQueue q,u32 n,const VkSubmitInfo2 *submits,VkFence fence) {
    return submit(next,q,n,submits,fence);
}
VkResult VKAPI_CALL onQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info) {
    const auto device=active.load();
    if (!device) return api.QueuePresentKHR(queue,info);
    // The game and frame generation can alternate on the same thread.
    // Resolve new callers outside the registry, then log under its usual lock.
    static thread_local const void *recent[2]{};
    std::string name;
    if (const auto *caller=_ReturnAddress();caller!=recent[0] && caller!=recent[1]) {
        recent[1]=recent[0];
        recent[0]=caller;
        name=caller_module(caller);
    }
    VkSemaphore done{};
    MemoryBudget sample;
    VkDevice measure{};
    std::vector<SurfacePresent> captured;
    {
        std::unique_lock lock(rt->guard);
        if (device!=active.load()) {
            lock.unlock();
            return api.QueuePresentKHR(queue,info);
        }
        ++rt->metrics.presents;
        if (!name.empty()) {
            static std::set<std::string> callers;
            if (callers.size()<16 && callers.insert(name).second)
                rt->log<<"Present caller="<<name<<" thread="<<GetCurrentThreadId()<<std::endl;
        }
        // Streamline's own presents of an HDR swapchain carry neither the menu
        // nor capture rows; the game-level present already handled both.
        const auto role=hdr_engaged()?hdr_role(*info):HdrRole::Sdr;
        if (info->swapchainCount==1 && role==HdrRole::Sdr) {
            await_menu_image(*info,lock);
            if (device!=active.load()) {
                lock.unlock();
                return api.QueuePresentKHR(queue,info);
            }
        }
        // Snapshot the recording frame before present() can end it. Capture
        // failures must never change the game's queue operation or its result.
        if (rt->hunting.active() && role!=HdrRole::Lower) {
            try {
                for (u32 i=0;i<info->swapchainCount;++i) {
                    auto found=rt->surfaces.find(info->pSwapchains[i]);
                    if (found==rt->surfaces.end()) continue;
                    const auto &surface=found->second;
                    if (auto item=surface.presentation(rt->frame,info->pImageIndices[i]))
                        captured.push_back(*item);
                }
            } catch (...) {captured.clear();}
        }
        const auto ms=GetTickCount64();
        sample_focus(ms);
        if (rt->budget.due(ms)) {
            sample=rt->budget;
            measure=device;
        }
        if (rt->diagnostics.sampling()) rt->transitions.present(rt->clock.recording);
        if (rt->clock.present(ms)) end_frame('P');
        if (role==HdrRole::Game) {
            // The menu goes onto the stand-in inside the encoder.
            try { done=hdr_encode(queue,*info); } catch (...) { rt->log<<"HDR encoding failed"<<std::endl; }
        } else if (info->swapchainCount==1 && role==HdrRole::Sdr) {
            try { done=paint(queue,*info,&lock); } catch (...) { rt->log<<"Menu rendering failed"<<std::endl; }
            if (done) {
                ++rt->metrics.painted;
                if (!rt->paintedOnce) {
                    rt->paintedOnce=true;
                    rt->log<<"Menu submitted"<<std::endl;
                }
            }
        }
        log_frame();
    }
    // Query the driver outside the recording lock. Keep releases separate
    // from the query, with at most a few idle images retired per game frame.
    if (measure) {
        sample.sample();
        std::unique_lock lock(rt->guard);
        if (measure==active.load() && sample.next==rt->budget.next) {
            rt->budget=sample;
            rt->kernels.image_budget(sample.usage,sample.limit,sample.capacity);
        }
    }
    VkPresentInfoKHR display;
    if (done) {
        display=*info;
        display.waitSemaphoreCount=1;
        display.pWaitSemaphores=&done;
        info=&display;
    }
    const auto start=Clock::now();
    const auto result=api.QueuePresentKHR(queue,info);
    const auto ns=elapsed_ns(start);
    if (device==active.load()) rt->metrics.note_present(ns);
    if (!captured.empty()) {
        try {
            std::unique_lock lock(rt->guard);
            for (const auto &item:captured) item.write(rt->log,result,info->swapchainCount>1);
            rt->log.flush();
        } catch (...) {}
    }
    return result;
}
} // namespace ef::vk
