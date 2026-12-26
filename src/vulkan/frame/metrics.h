#pragma once
#include "efmi/rules.h"
#include "cutout_misses.h"
#include "frame_costs.h"
#include "glow_misses.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <utility>

namespace ef::vk {
struct Timing {
    uint64_t ns{},reported{},frameStart{};
    struct Measure {
        Timing &t;
        uint64_t *frameCost{};
        std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
        ~Measure(){
            const auto cost=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
            t.ns+=cost;
            if (frameCost) *frameCost+=cost;
        }
    };
    // A report may run midway through a game interval. Keep the two
    // consumers independent without a second update on every draw.
    double per(u32 n) {
        const auto total=std::exchange(ns,0ull);
        reported+=total;
        return double(total)/(std::max(1u,n)*1e6);
    }
    uint64_t frame_delta() {
        const auto total=reported+ns;
        return total-std::exchange(frameStart,total);
    }
};

struct Metrics {
    QueueCosts queues;
    void note_submit(uint64_t ns) {queues.submit(ns);}
    void note_present(uint64_t ns) {queues.present(ns);}
    FrameSamples samplesByTime;
    Timing maintenanceCost,reportCost;
    uint64_t firstDraw{},lastDraw{},lastCycles{};
    u32 drawThread{},lastThread{};
    void finish_frame(u32 frame,uint64_t start,uint64_t end,char boundary,bool focused,u32 thread,uint64_t cycles);
    void reset_frames();
    std::atomic_uint64_t scripted{},fallback{};
    u32 patched{},patchFailed{},postfxBuilt{};
    uint64_t painted{},menuRecordings{},menuReplays{},menuRefreshes{};
    uint64_t menuSpare{},menuSaturated{};
    Timing menuWait,menuSubmit;
    uint64_t privateDraws{},privateHits{},privateMisses{};
    Timing privateWait;
    uint64_t hashBytes{},streamBytes{},constantBytes{},storageBytes{},lastCoreNs{},lastVertexNs{},reusedZeros{};
    uint64_t reusedBlocks{};
    std::atomic_uint sampleStart{};
    u32 reports{};
    u32 checkedWindows{},changedWindows{},unavailableWindows{};
    std::map<std::string,std::array<u32,2>> samples;
    struct KernelTime {uint64_t ns{};u32 calls{};};
    std::map<std::string,KernelTime> costs;
    std::unordered_map<std::string,u32> reasons;
    uint64_t cacheHits{},aliasBindings{},sharedConstants{};
    uint64_t directBufferRefs{},directBufferBytes{};
    uint64_t setsBuilt{},setsReused{},effectsBuilt{},effectsReused{};
    uint64_t cutouts{},unavailableCutouts{},discardMaps{};
    CutoutMisses cutoutMisses;
    uint64_t noFade{};
    u32 screenFade{},screenOpacity{},screenCoverage{};
    uint64_t ttlRequests{},ttlLit{},ttlLayers{},ttlDepthCopies{};
    uint64_t ttlInputs{},ttlBudgetFits{},ttlBudgetLimited{};
    uint64_t ttlIneligible{},ttlPipelineMiss{},ttlResourceMiss{},ttlArmed{},ttlCommitted{},ttlKept{};
    uint64_t rainSamples{},rainMaps{},unavailableRain{};
    uint64_t nativeDraws{},emissions{},unavailableGlow{};
    Timing hashCost,prepareCost,scriptCost,bindCost,gpuCost,uiCost,menuCost;
    Timing inputCost,presentScriptCost;
    uint64_t driverNs{},driverEditedNs{},driverMaxNs{};
    u32 driverFrames{},driverSlowFrames{};
    Timing lockWait,graphicsSetup,patchCost,textureHashCost;
    Timing variantCost,variantFirstUse,variantPatch;
    u32 warmQueued{},warmHits{},warmWaits{},warmMisses{},warmFailed{};
    u32 warmEvicted{},warmLate{},warmThrottled{},warmQueueFull{};
    Timing warmWait;
    struct PipelineFrame {
        uint64_t frame{},interval{},original{},setup{},firstUse{};
        uint64_t longest{},editedOnly{},mixed{};
        u32 calls{},pipelines{},edited{},gameCache{},privateCache{},editedPrivate{};
        void record_driver(uint64_t ns,u32 count,u32 changes,bool supplied,bool local) {
            original+=ns;
            longest=std::max(longest,ns);
            ++calls;
            pipelines+=count;
            edited+=changes;
            if (local) {
                privateCache+=count;
                editedPrivate+=changes;
            } else if (supplied) gameCache+=count;
            if (changes && changes==count) editedOnly+=ns;
            else if (changes) mixed+=ns;
        }
    } currentPipelines,slowestPipelines;
    void finish_pipelines(u32 frame,uint64_t interval) {
        if (currentPipelines.calls) {
            ++driverFrames;
            if (currentPipelines.longest>=16000000) ++driverSlowFrames;
            driverNs+=currentPipelines.original;
            driverEditedNs+=currentPipelines.editedOnly;
            driverMaxNs=std::max(driverMaxNs,currentPipelines.longest);
        }
        if (interval>slowestPipelines.interval) {
            slowestPipelines=currentPipelines;
            slowestPipelines.frame=frame;
            slowestPipelines.interval=interval;
        }
        currentPipelines={};
    }
    uint64_t deferred{},immediate{},possibleVariants{},builtVariants{},failedVariants{},longestVariantNs{};
    uint64_t indirectCalls{},indirectKnown{},indirectDraws{},indirectUnresolved{},indirectDrawIndex{};
    struct IndirectMiss {
        uint64_t state{},counter{},writable{},usage{},noWrites{},unknownBytes{},partial{},preserved{};
        uint64_t shaderSkips{},shaderRecords{};
    } indirectMiss;
    uint64_t customBuilt{},customRejected{},customDraws{},customKept{};
    uint64_t poseDeferred{},poseActivated{};
    uint64_t textureHashBytes{},gameImagesRead{};
    uint64_t lockStalls{},longestLockNs{};
    std::atomic_uint64_t draws{}, tested{}, skipped{}, replaced{}, unavailable{}, presents{};
    std::atomic_uint64_t unmapped{};
    GlowMisses glowMisses;
};
} // namespace ef::vk
