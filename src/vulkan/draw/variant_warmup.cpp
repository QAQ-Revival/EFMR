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
    enum State {Queued,Building,Complete,Cancelled};
    std::atomic<State> state{Queued};
    std::shared_ptr<const PipelineRecipe> recipe;
    std::shared_ptr<const PipelineLayout> layout;
    VkDevice device{};
    VkPipelineCache cache{};
    VkPipeline pipeline{};
    u32 stride{};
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
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::weak_ptr<WarmVariant>> queue;
    std::vector<std::weak_ptr<WarmVariant>> unclaimed;
    bool stop{};
    std::jthread worker{[this] {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            std::shared_ptr<WarmVariant> job;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock,[&]{return stop || !queue.empty();});
                if (stop) return;
                job=queue.front().lock();
                queue.pop_front();
            }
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
        if (queue.size()>=24) return;
        // Bound the extra live driver objects too. If predictions go unused
        // for this scene, stop speculating until draws or teardown free slots.
        if (unclaimed.size()>=64) {
            std::erase_if(unclaimed,[](const auto &job){return job.expired();});
            if (unclaimed.size()>=64) return;
        }
        auto job=std::make_shared<WarmVariant>();
        job->recipe=g.recipe;
        job->layout=g.layout;
        job->device=rt->device;
        job->cache=rt->graphicsCache.handle;
        job->stride=g.stride[2];
        job->glow=glow;
        unclaimed.emplace_back(job);
        queue.emplace_back(job);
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
