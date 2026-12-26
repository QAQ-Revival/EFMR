#include "vulkan/runtime_state.h"
#include "vulkan/hooks.h"
#include <sstream>

namespace {
unsigned calls{};
bool incomplete{};
const auto first=reinterpret_cast<VkImage>(uintptr_t(12121212));
const auto second=reinterpret_cast<VkImage>(uintptr_t(34343434));

VkResult VKAPI_CALL enumerate(VkDevice,VkSwapchainKHR,uint32_t *count,VkImage *images) {
    ++calls;
    if (!images) {*count=2;return VK_SUCCESS;}
    if (*count!=2) return VK_ERROR_UNKNOWN;
    images[0]=first;
    if (incomplete) {*count=1;return VK_INCOMPLETE;}
    images[1]=second;
    return VK_SUCCESS;
}

bool queue_calls() {
    using namespace ef::vk;
    auto runtime=std::make_unique<Runtime>();
    rt=runtime.get();
    static const auto queue=reinterpret_cast<VkQueue>(1);
    static const auto cmd=reinterpret_cast<VkCommandBuffer>(2);
    static const auto fence=reinterpret_cast<VkFence>(3);
    static const auto semaphore=reinterpret_cast<VkSemaphore>(4);
    const auto buffer=reinterpret_cast<VkBuffer>(5);
    api.QueueSubmit=[](VkQueue q,uint32_t n,const VkSubmitInfo *info,VkFence f) {
        if (q!=queue || f!=fence) return VK_ERROR_UNKNOWN;
        if (!n && !info) return VK_SUCCESS;
        if (n==1 && info->commandBufferCount==1 && info->pCommandBuffers[0]==cmd) return VK_ERROR_DEVICE_LOST;
        return VK_ERROR_UNKNOWN;
    };
    PFN_vkQueueSubmit2 submit2=[](VkQueue,uint32_t n,const VkSubmitInfo2 *info,VkFence f) {
        if (n!=1 || f!=fence) return VK_ERROR_UNKNOWN;
        if (info->commandBufferInfoCount==1 && info->pCommandBufferInfos[0].commandBuffer==cmd) return VK_SUCCESS;
        if (info->signalSemaphoreInfoCount==1 && info->pSignalSemaphoreInfos[0].semaphore==semaphore) return VK_SUCCESS;
        return VK_ERROR_UNKNOWN;
    };
    api.QueuePresentKHR=[](VkQueue q,const VkPresentInfoKHR *p) {
        if (q!=queue || p->waitSemaphoreCount!=1 || p->pWaitSemaphores[0]!=semaphore) return VK_ERROR_UNKNOWN;
        // Simulate another thread closing a frame during the call. This
        // present is still in flight and must appear in the next interval.
        if (active.load()) {
            const auto previous=rt->metrics.queues.take();
            if (previous.submit.calls!=5 || previous.present.calls) return VK_ERROR_UNKNOWN;
        }
        return VK_SUBOPTIMAL_KHR;
    };
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    const auto chain=reinterpret_cast<VkSwapchainKHR>(6);
    const uint32_t image=0;
    present.swapchainCount=1;present.pSwapchains=&chain;present.pImageIndices=&image;
    present.waitSemaphoreCount=1;present.pWaitSemaphores=&semaphore;
    if (onQueueSubmit(queue,0,nullptr,fence)!=VK_SUCCESS ||
        onQueuePresentKHR(queue,&present)!=VK_SUBOPTIMAL_KHR) return false;
    const auto inactive=rt->metrics.queues.take();
    if (inactive.submit.calls || inactive.present.calls || rt->metrics.presents) return false;

    rt->device=reinterpret_cast<VkDevice>(7);
    active.store(rt->device);
    rt->last=std::chrono::steady_clock::now();
    rt->budget.next=UINT64_MAX;
    auto &region=rt->buffers[buffer];
    region.size=4;region.index=true;region.serial=1;
    auto &state=rt->commands[cmd];
    auto &write=index_commands(state).writes.emplace_back(IndexWrite::Fill,buffer,1,0,4);
    write.pattern=0x11223344;
    VkSubmitInfo failed{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    failed.commandBufferCount=1;failed.pCommandBuffers=&cmd;
    if (onQueueSubmit(queue,1,&failed,fence)!=VK_ERROR_DEVICE_LOST || region.uploaded) return false;

    state.indexed=10;state.lastScript=1;
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    command.commandBuffer=cmd;
    VkSubmitInfo2 work{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    work.commandBufferInfoCount=1;work.pCommandBufferInfos=&command;
    if (onQueueSubmit2(submit2,queue,1,&work,fence)!=VK_SUCCESS || !region.uploaded ||
        region.uploaded->read(0,4).size()!=4 || region.uploaded->read(0,4)[0]!=0x44) return false;
    // A fence on the right queue and a signal on another queue must
    // both leave this script batch waiting for its own final signal.
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.semaphore=semaphore;
    VkSubmitInfo2 end{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    end.signalSemaphoreInfoCount=1;end.pSignalSemaphoreInfos=&signal;
    if (onQueueSubmit(queue,0,nullptr,fence)!=VK_SUCCESS || rt->clock.ready ||
        onQueueSubmit2(submit2,reinterpret_cast<VkQueue>(8),1,&end,fence)!=VK_SUCCESS || rt->clock.ready ||
        onQueueSubmit2(submit2,queue,1,&end,fence)!=VK_SUCCESS || !rt->clock.ready) return false;
    rt->clock={};rt->clock.drew=false;
    if (onQueuePresentKHR(queue,&present)!=VK_SUBOPTIMAL_KHR || rt->metrics.presents!=1) return false;
    const auto completed=rt->metrics.queues.take();
    active.store(nullptr);rt=nullptr;
    return !completed.submit.calls && completed.present.calls==1;
}
}

int main() {
    ef::vk::Surface surface;
    surface.format=VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    surface.colorSpace=VK_COLOR_SPACE_HDR10_ST2084_EXT;
    surface.extent={1920,1080};
    if (surface.presentation(1,0) || surface.trace_image(1,first) || calls) return 1;

    // A failed query must not publish partial IDs, retry on every draw or
    // poison a later menu initialisation.
    incomplete=true;
    surface.capture_images(1,{}, {},enumerate);
    surface.capture_images(1,{}, {},enumerate);
    if (surface.trace_image(1,first) || surface.presentation(1,0) || surface.failed || calls!=2) return 2;
    incomplete=false;
    surface.capture_images(2,{}, {},enumerate);
    auto present=surface.presentation(2,1);
    if (!present || !present->image || present->image!=surface.trace_image(2,second) ||
        present->image==surface.trace_image(2,first) || surface.presentation(2,2) || calls!=4) return 3;
    if (surface.presentation(3,1) || surface.trace_image(3,second) || !surface.slots.empty() || surface.pass) return 4;

    surface.capture_images(4,{}, {},enumerate);
    if (calls!=4 || surface.trace_image(4,second)!=present->image) return 5;
    // A new swapchain can reuse the same handle values. An in-flight
    // present still describes the old generation.
    surface={};
    surface.capture_images(5,{}, {},enumerate);
    auto replacement=surface.presentation(5,1);
    if (!replacement || replacement->image==present->image || replacement->chain==present->chain) return 6;
    std::ostringstream log;
    present->write(log,VK_SUBOPTIMAL_KHR,false);
    const auto line=log.str();
    if (!line.starts_with("hunt present frame=2 chain=s") ||
        line.find(" image=swap"+std::to_string(present->image)+" index=1 extent=1920x1080")==line.npos ||
        line.find(" colorSpace="+std::to_string(VK_COLOR_SPACE_HDR10_ST2084_EXT))==line.npos ||
        line.find(" result="+std::to_string(VK_SUBOPTIMAL_KHR))==line.npos ||
        line.find("12121212")!=line.npos || line.find("34343434")!=line.npos) return 7;
    std::ostringstream grouped;
    replacement->write(grouped,VK_ERROR_OUT_OF_DATE_KHR,true);
    if (grouped.str().find(" groupResult="+std::to_string(VK_ERROR_OUT_OF_DATE_KHR))==line.npos) return 8;
    if (!queue_calls()) return 9;
}
