#include "variant_warmup.h"
#include "pipeline_recipe.h"
#include "variant_build.h"
#include "vulkan/runtime_state.h"
#include "shader/patch.h"
#include <condition_variable>
#include <deque>
#include <thread>

namespace ef::vk {
// A job belongs to exactly one game pipeline. Never share a pipeline by a
// shader hash: layout, render pass, specializations and raster state matter.
struct WarmVariant {
    enum State {Queued,Building,Complete,Cancelled,Evicted};
    std::atomic<State> state{Queued};
    std::shared_ptr<const PipelineRecipe> recipe;
    std::shared_ptr<const PipelineLayout> layout;
    VkDevice device{};
    VkPipelineCache cache{};
    VkPipeline pipeline{};
    u32 stride{},queuedFrame{};
    bool glow{};

    ~WarmVariant() { if (pipeline) api.DestroyPipeline(device,pipeline,nullptr); }

    // Only read immutable snapshot fields. Do not borrow the game's handles,
    // the VM, or a shader's mutable replica/variant map across a reload.
    void compile() {
        auto info=recipe->snapshot.info;
        info.layout=glow?layout->extended:layout->layout;
        WideVertexInput input;
        input.apply(info,stride);
        struct Modules {
            VkDevice device;
            std::array<VkPipelineShaderStageCreateInfo,2> stages{};
            ~Modules() {
                for (const auto &s:stages) if (s.module) api.DestroyShaderModule(device,s.module,nullptr);
            }
        } local{device};
        for (u32 i=0;i<info.stageCount;++i) {
            auto &stage=local.stages[i];
            stage=info.pStages[i];
            const auto &source=*recipe->sources[i];
            std::span<const u32> words=source.original;
            Patched patch;
            if (glow && stage.stage==VK_SHADER_STAGE_FRAGMENT_BIT) {
                std::string error;
                patch=material_fragment(words,layout->extras,FragmentMode::Glow,error,nullptr);
                if (patch.words.empty()) return;
                words=patch.words;
            }
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.pCode=words.data();
            ci.codeSize=words.size_bytes();
            VkShaderModule module{};
            if (api.CreateShaderModule(device,&ci,nullptr,&module)!=VK_SUCCESS || !module) return;
            stage.module=module;
        }
        info.pStages=local.stages.data();
        VkPipeline result{};
        if (api.CreateGraphicsPipelines(device,cache,1,&info,nullptr,&result)==VK_SUCCESS) pipeline=result;
    }
};

struct VariantWarmer {
    static constexpr size_t queueLimit=24,capacity=64;
    // On sustained misses at most one full cache turns over in this
    // many game frames. Extra frame-generation presents do not age it.
    static constexpr u32 retainFrames=1200;
    struct Work {
        std::weak_ptr<WarmVariant> job;
        VkPipeline retire{};
    };
    VkDevice device=rt->device;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Work> queue;
    std::vector<std::weak_ptr<WarmVariant>> unclaimed;
    bool stop{};
    std::jthread worker{[this] {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            std::shared_ptr<WarmVariant> job;
            VkPipeline retire{};
            {
                std::unique_lock lock(mutex);
                wake.wait(lock,[&]{return stop || !queue.empty();});
                if (queue.empty()) return;
                if (!stop) job=queue.front().job.lock();
                retire=queue.front().retire;
                queue.pop_front();
            }
            // Drain retirements even on shutdown, owner destruction or
            // foreground takeover. Release before building the replacement.
            if (retire) api.DestroyPipeline(device,retire,nullptr);
            auto pending=WarmVariant::Queued;
            if (!job || !job->state.compare_exchange_strong(pending,WarmVariant::Building)) continue;
            try {job->compile();} catch (...) { /* Let the draw retry. */ }
            job->state.store(WarmVariant::Complete);
            job->state.notify_one();
        }
    }};
    ~VariantWarmer() {
        {
            std::lock_guard lock(mutex);
            stop=true;
        }
        wake.notify_one();
        // worker is the last member, joined before the queue is released.
    }

    void schedule(const GraphicsPipeline &g,bool glow,std::shared_ptr<WarmVariant> &out) {
        std::lock_guard lock(mutex);
        if (queue.size()>=queueLimit) {++rt->metrics.warmQueueFull;return;}
        // Prefer free entries. When the live game pipelines keep every
        // unused prediction alive, only rotate old completed results in FIFO
        // order. With one compiler all later entries are at least as young.
        std::shared_ptr<WarmVariant> oldest;
        if (unclaimed.size()>=capacity) {
            std::erase_if(unclaimed,[](const auto &job){return job.expired();});
            if (unclaimed.size()>=capacity) {
                oldest=unclaimed.front().lock();
                if (oldest && (oldest->state.load()!=WarmVariant::Complete ||
                    (oldest->pipeline && rt->frame-oldest->queuedFrame<retainFrames))) {
                    ++rt->metrics.warmThrottled;
                    return;
                }
                if (!oldest) unclaimed.erase(unclaimed.begin());
            }
        }
        auto job=std::make_shared<WarmVariant>();
        job->recipe=g.recipe;
        job->layout=g.layout;
        job->device=rt->device;
        job->cache=rt->graphicsCache.handle;
        job->stride=g.stride[2];
        job->glow=glow;
        job->queuedFrame=rt->frame;
        if (!oldest) unclaimed.emplace_back(job);
        auto &work=queue.emplace_back(job);
        if (oldest) {
            // Both schedule and take_warmed run under the registry guard.
            // Complete publishes the worker's final write to the handle.
            if ((work.retire=std::exchange(oldest->pipeline,nullptr))) {
                oldest->state.store(WarmVariant::Evicted);
                ++rt->metrics.warmEvicted;
            }
            unclaimed.erase(unclaimed.begin());
            unclaimed.emplace_back(job);
        }
        out=std::move(job);
        ++rt->metrics.warmQueued;
        wake.notify_one();
    }
};

void prewarm_variants(GraphicsPipeline &g) noexcept {
    // Target only the skinned character passes that use a rolling palette.
    // Leave custom, script, cutout, rain and arbitrary combinations lazy.
    if (!g.recipe || !rt->graphicsCache.handle || !g.perVertex[0] || g.blendOffset==UINT32_MAX ||
        (g.stride[2]!=12 && g.stride[2]!=4) || g.vs.t.empty() || g.vs.t[0].stride!=16 ||
        g.vs.t[0].type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
        (g.ps.outputs!=0 && g.ps.outputs!=3 && g.ps.outputs!=31) || g.recipe->snapshot.info.flags) return;
    try {
        auto &warmer=rt->variantWarmer;
        if (!warmer) warmer=std::make_shared<VariantWarmer>();
        warmer->schedule(g,false,g.warmWide);
        if (g.glow.enabled[0]) warmer->schedule(g,true,g.warmGlow);
    } catch (...) { /* The original synchronous path remains available. */ }
}

VkPipeline take_warmed(std::shared_ptr<WarmVariant> &pending) {
    if (!pending) return {};
    auto job=std::move(pending);
    auto expected=WarmVariant::Queued;
    if (job->state.compare_exchange_strong(expected,WarmVariant::Cancelled)) {
        // Never wait for another pipeline ahead of us in the queue.
        ++rt->metrics.warmMisses;
        return {};
    }
    auto &m=rt->metrics;
    if (expected==WarmVariant::Evicted) {++m.warmLate;return {};}
    if (expected==WarmVariant::Building) {
        ++m.warmWaits;
        Timing::Measure wait{m.warmWait};
        job->state.wait(WarmVariant::Building);
    }
    if (!job->pipeline) {++m.warmFailed;return {};}
    if (expected==WarmVariant::Complete) ++m.warmHits;
    ++m.builtVariants;
    rt->graphicsCache.recorded(job->cache);
    return std::exchange(job->pipeline,nullptr);
}
} // namespace ef::vk
