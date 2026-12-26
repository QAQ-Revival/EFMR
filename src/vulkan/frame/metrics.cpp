#include "vulkan/runtime_state.h"
#include "frame.h"
#include "uid/service.h"
#include "game/lod_lock.h"
#include "game/camera.h"
#include "game/squad_fx.h"
#include "game/crash_upload.h"
#include "hdr_output.h"
#include <iomanip>
#include <algorithm>
#include <utility>

namespace ef::vk {
void Metrics::finish_frame(u32 frame,uint64_t start,uint64_t end,char boundary,bool focused,u32 thread,uint64_t cycles) {
    FrameSample s{};
    s.frame=frame;
    s.elapsed=start && end>start?end-start:0;
    s.boundary=boundary;
    s.focused=focused;
    s.thread=thread;
    if (thread==lastThread && lastCycles && cycles>lastCycles) s.cycles=cycles-lastCycles;
    lastThread=thread;
    lastCycles=cycles;
    s.drawThread=std::exchange(drawThread,0u);
    if (firstDraw>=start && lastDraw<=end) {
        s.firstDraw=firstDraw-start;
        s.lastDraw=lastDraw-start;
    }
    firstDraw=lastDraw=0;
    s.driver=queues.take();
    s.hash=hashCost.frame_delta();
    s.prepare=prepareCost.frame_delta();
    s.script=scriptCost.frame_delta();
    s.binding=bindCost.frame_delta();
    s.shader=gpuCost.frame_delta();
    s.ui=uiCost.frame_delta();
    s.input=inputCost.frame_delta();
    s.vm=presentScriptCost.frame_delta();
    s.menu=menuCost.frame_delta();
    s.menuWait=menuWait.frame_delta();
    s.menuSubmit=menuSubmit.frame_delta();
    s.lock=lockWait.frame_delta();
    s.pipeline=currentPipelines.original;
    s.firstUse=currentPipelines.firstUse;
    s.warmWait=warmWait.frame_delta();
    s.maintenance=maintenanceCost.frame_delta();
    s.report=reportCost.frame_delta();
    samplesByTime.add(s);
    finish_pipelines(frame,s.elapsed);
}

void Metrics::reset_frames() {
    // Discard any unfinished measurements from a previous device.
    currentPipelines={};
    slowestPipelines={};
    finish_frame(0,0,0,0,false,0,0);
    samplesByTime={};
}

static void report_costs(std::ostream &log,FrameSamples &window) {
    auto driver=[&](const QueueCosts::Snapshot &q) {
        log<<" submitCalls="<<q.submit.calls<<" submitMs="<<q.submit.total/1e6<<" submitMaxMs="<<q.submit.peak/1e6
           <<" presentCalls="<<q.present.calls<<" presentMs="<<q.present.total/1e6<<" presentMaxMs="<<q.present.peak/1e6;
    };
    log<<"queue driver measured="<<window.measured<<" focused="<<window.focused
       <<" over20="<<window.over20<<" focusedOver20="<<window.focusedOver20<<" over50="<<window.over50;
    driver(window.driver);
    log<<'\n';
    for (u32 i=0;i<window.kept;++i) {
        const auto &s=window.slow[i];
        log<<"slow frame="<<s.frame<<" intervalMs="<<s.elapsed/1e6<<" by="<<s.boundary<<" focus="<<s.focused
           <<" thread="<<s.thread<<" drawThread="<<s.drawThread;
        if (s.cycles) log<<" threadMcycles="<<s.cycles/1e6;
        if (s.drawThread) log<<" firstScriptAtMs="<<s.firstDraw/1e6<<" lastScriptAtMs="<<s.lastDraw/1e6;
        driver(s.driver);
        log<<" hashMs="<<s.hash/1e6<<" prepareMs="<<s.prepare/1e6<<" scriptMs="<<s.script/1e6
           <<" bindingMs="<<s.binding/1e6<<" shaderMs="<<s.shader/1e6<<" uiMs="<<s.ui/1e6
           <<" inputMs="<<s.input/1e6<<" vmMs="<<s.vm/1e6<<" menuMs="<<s.menu/1e6
           <<" menuWaitMs="<<s.menuWait/1e6<<" menuSubmitMs="<<s.menuSubmit/1e6<<" lockMs="<<s.lock/1e6
           <<" pipelineMs="<<s.pipeline/1e6<<" firstUseMs="<<s.firstUse/1e6<<" warmWaitMs="<<s.warmWait/1e6
           <<" maintenanceMs="<<s.maintenance/1e6<<" reportMs="<<s.report/1e6<<'\n';
    }
    window={};
}

void log_frame() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    if (now - rt->last < seconds(10)) return;
    Timing::Measure reportTime{rt->metrics.reportCost};
    rt->graphicsCache.checkpoint(rt->device,rt->log,GetTickCount64());
    const auto &settings=rt->diagnostics;
    if (settings.enabled && settings.features) {
        uid::report(rt->log);
        lod::report(rt->log);
        camera::report(rt->log);
        squad::report(rt->log);
        crash_upload::report(rt->log);
        hdr_report(rt->log);
    }
    // Drain the interval counters even when output is off. A later report
    // must never attribute a silent interval to the following ten seconds.
    std::ostream muted(nullptr);
    std::ostream &out=settings.enabled && settings.statistics?rt->log:muted;
    auto frames=rt->frame-rt->lastFrame;
    rt->lastFrame=rt->frame;
    const auto secondsElapsed=duration<double>(now-rt->last).count();
    const auto presented=rt->metrics.presents.exchange(0);
    const auto [median,p95,p99,low1]=rt->frameTimes.report();
    out<<"game fps="<<frames/secondsElapsed<<" presents/s="<<presented/secondsElapsed
           <<" game frame ms p50="<<median<<" p95="<<p95<<" p99="<<p99<<" gameLow1Fps="<<low1<<std::endl;
    const auto vertexNs=rt->scripts.stats().vertexNs;
    const auto lastVertexNs=std::exchange(rt->metrics.lastVertexNs,vertexNs);
    out<<"game frames="<<frames<<" clock="<<(rt->clock.markerSeen?"reflex":rt->clock.submitSeen?"submit":"present")
           <<" seconds="<<secondsElapsed
           <<" ms/frame hash="<<rt->metrics.hashCost.per(frames)<<" inputs="<<rt->metrics.prepareCost.per(frames)
           <<" script="<<rt->metrics.scriptCost.per(frames)
           <<" binding="<<rt->metrics.bindCost.per(frames)<<" shader(included)="<<rt->metrics.gpuCost.per(frames)
           <<" UI="<<rt->metrics.uiCost.per(frames)<<" hashKB="<<std::exchange(rt->metrics.hashBytes,0ull)/1024/std::max(1u,frames)
           <<" uploadKB="<<std::exchange(rt->metrics.streamBytes,0ull)/1024/std::max(1u,frames)
           <<" constantKB="<<std::exchange(rt->metrics.constantBytes,0ull)/1024/std::max(1u,frames)
           <<" storageKB="<<std::exchange(rt->metrics.storageBytes,0ull)/1024/std::max(1u,frames)
           <<" bufferRefs="<<std::exchange(rt->metrics.directBufferRefs,0ull)
           <<" refKB="<<std::exchange(rt->metrics.directBufferBytes,0ull)/1024/std::max(1u,frames)
           <<" reusedZeroKB="<<std::exchange(rt->metrics.reusedZeros,0ull)/1024/std::max(1u,frames)
           <<" reusedBlockKB="<<std::exchange(rt->metrics.reusedBlocks,0ull)/1024/std::max(1u,frames)
           <<" mirrorKB="<<rt->mirrors.memory()/1024
           <<" menus="<<std::exchange(rt->metrics.painted,0ull)<<" menuCPU="<<rt->metrics.menuCost.per(frames)
           <<" recorded="<<std::exchange(rt->metrics.menuRecordings,0ull)<<" replayed="<<std::exchange(rt->metrics.menuReplays,0ull)
           <<" refreshed="<<std::exchange(rt->metrics.menuRefreshes,0ull)
           <<" spare="<<std::exchange(rt->metrics.menuSpare,0ull)<<" saturated="<<std::exchange(rt->metrics.menuSaturated,0ull)
           <<" menuWait(included)="<<rt->metrics.menuWait.per(frames)<<" menuSubmit(included)="<<rt->metrics.menuSubmit.per(frames)
           <<" input(included)="<<rt->metrics.inputCost.per(frames)
           <<" presentVM(included)="<<rt->metrics.presentScriptCost.per(frames)
           <<" vertices(included)="<<double(vertexNs-std::min(vertexNs,lastVertexNs))/(std::max(1u,frames)*1e6)<<std::endl;
    rt->last = now;
    out << "scripts=" << rt->metrics.scripted.exchange(0) << " fallback="<<rt->metrics.fallback.exchange(0)
        <<" dispatches="<<rt->scripts.stats().dispatches<<" errors="<<rt->scripts.stats().errors<<" ";
    out << "unavailableTextures="<<rt->scripts.stats().missingTextures<<" presents=" << presented << " indexed=" << rt->metrics.draws.exchange(0)
        << " hashed=" << rt->metrics.tested.exchange(0) << " skipped=" << rt->metrics.skipped.exchange(0)
        << " replaced=" << rt->metrics.replaced.exchange(0) << " unavailable=" << rt->metrics.unavailable.exchange(0)
        << " unmapped=" << rt->metrics.unmapped.exchange(0) << std::endl;
    if (out) out<<rt->scripts.diagnostics(5);
    const auto &script=rt->scripts.stats();
    if (script.features.shape) out<<"native shape totals built="<<script.shapeBuilds
        <<" reused="<<script.shapeReuses<<'\n';
    if (script.vertexReads) out<<"native vertex totals reads="<<script.vertexReads
        <<" shared="<<script.vertexShared<<" MiB="<<script.vertexBytes/1048576<<'\n';
    if (script.features.identity) out<<"native identity totals original="<<script.identityOriginal
        <<" ambiguous="<<script.identityAmbiguous<<" recycled="<<script.identityRecycled<<'\n';
    if (script.features.skeleton) out<<"native rig totals imports="<<script.skeletonImports
        <<" reused="<<script.skeletonReuses<<" rejected="<<script.skeletonFallbacks
        <<" retained="<<script.poseKeeps<<'\n';
    if (rt->metrics.nativeDraws || rt->metrics.emissions || rt->metrics.unavailableGlow ||
        rt->metrics.glowMisses.has_auxiliary()) {
        out<<"nativeDraws="<<std::exchange(rt->metrics.nativeDraws,0ull)
               <<" nativeGlow="<<std::exchange(rt->metrics.emissions,0ull)
               <<" unavailableGlow="<<std::exchange(rt->metrics.unavailableGlow,0ull);
        rt->metrics.glowMisses.append(out);
        out<<'\n';
    }
    if (rt->metrics.noFade) out<<"nativeNoFade="<<std::exchange(rt->metrics.noFade,0ull)<<'\n';
    if (rt->metrics.screenFade || rt->metrics.screenOpacity || rt->metrics.screenCoverage)
        out<<"visible modules distance="<<std::exchange(rt->metrics.screenFade,0u)
               <<" opacity="<<std::exchange(rt->metrics.screenOpacity,0u)
               <<" coverage="<<std::exchange(rt->metrics.screenCoverage,0u)<<'\n';
    if (rt->metrics.ttlRequests || rt->metrics.ttlDepthCopies)
        out<<"TTL requests="<<std::exchange(rt->metrics.ttlRequests,0ull)
               <<" lit="<<std::exchange(rt->metrics.ttlLit,0ull)
               <<" compatibleTargets="<<std::exchange(rt->metrics.ttlLayers,0ull)
               <<" matchingDepthCopies="<<std::exchange(rt->metrics.ttlDepthCopies,0ull)
               <<" storedInputs="<<std::exchange(rt->metrics.ttlInputs,0ull)
               <<" estimatedFits="<<std::exchange(rt->metrics.ttlBudgetFits,0ull)
               <<" limited="<<std::exchange(rt->metrics.ttlBudgetLimited,0ull)<<'\n';
    if (rt->metrics.ttlIneligible || rt->metrics.ttlPipelineMiss || rt->metrics.ttlResourceMiss ||
        rt->metrics.ttlArmed || rt->metrics.ttlCommitted || rt->metrics.ttlKept)
        out<<"TTL replay armed="<<std::exchange(rt->metrics.ttlArmed,0ull)
               <<" composed="<<std::exchange(rt->metrics.ttlCommitted,0ull)
               <<" opaque="<<std::exchange(rt->metrics.ttlKept,0ull)
               <<" ineligible="<<std::exchange(rt->metrics.ttlIneligible,0ull)
               <<" pipeline="<<std::exchange(rt->metrics.ttlPipelineMiss,0ull)
               <<" resources="<<std::exchange(rt->metrics.ttlResourceMiss,0ull)<<'\n';
    if (rt->metrics.cutouts || rt->metrics.unavailableCutouts || rt->metrics.discardMaps) {
        out<<"cutouts="<<std::exchange(rt->metrics.cutouts,0ull)<<" unavailableCutouts="
               <<std::exchange(rt->metrics.unavailableCutouts,0ull)
               <<" discardMaps="<<std::exchange(rt->metrics.discardMaps,0ull);
        rt->metrics.cutoutMisses.append(out);
        out<<'\n';
    }
    if (rt->metrics.rainSamples || rt->metrics.rainMaps || rt->metrics.unavailableRain)
        out<<"rainMaps="<<std::exchange(rt->metrics.rainMaps,0ull)
               <<" rainSamples="<<std::exchange(rt->metrics.rainSamples,0ull)
               <<" unavailableRain="<<std::exchange(rt->metrics.unavailableRain,0ull)<<'\n';
    const auto compute=rt->kernels.take_stats();
    if (compute.batches) out<<"compute batches="<<compute.batches<<" deviceLocal="<<compute.localBatches
        <<" avoidedSubmissions="<<compute.mergedDispatches<<'\n';
    constexpr double MiB=1024.0*1024;
    out<<"memory MiB usage="<<rt->budget.usage/MiB<<" budget="<<rt->budget.limit/MiB
           <<" peak="<<rt->budget.peak/MiB<<" capacity="<<rt->budget.capacity/MiB
           <<" fileImages="<<compute.fileBytes/MiB<<" peakFileImages="<<compute.peakFileBytes/MiB
           <<" sharedFiles="<<compute.fileShares<<" evictedFiles="<<compute.evictedFiles
           <<" released="<<compute.evictedBytes/MiB
           <<" reusedImages="<<compute.reusedImages<<" changedImages="<<compute.changedImages<<'\n';
    const auto perFrame=1.0/std::max(1u,frames);
    if (compute.compiled || compute.shared || compute.precompiled || compute.reloadHits || compute.decoded || rt->metrics.graphicsSetup.ns) {
        out<<"setup interval ms HLSL="<<compute.compileNs/1e6<<" compiled="<<compute.compiled
               <<" shared="<<compute.shared<<" computePipelines="<<compute.pipelineNs/1e6
               <<" firstUse="<<compute.firstUseNs/1e6<<" precompiled="<<compute.precompiled
               <<" background="<<compute.backgroundNs/1e6
               <<" graphicsSetup="<<rt->metrics.graphicsSetup.per(1)<<" patch(included)="<<rt->metrics.patchCost.per(1)
               <<" textureDecode="<<compute.decodeNs/1e6<<" images="<<compute.decoded
               <<" reducedImages="<<compute.reducedImages<<" reloadHits="<<compute.reloadHits<<std::endl;
    }
    auto &m=rt->metrics;
    if (m.poseDeferred || m.poseActivated)
        out<<"pose batches deferred="<<std::exchange(m.poseDeferred,0ull)
               <<" activated="<<std::exchange(m.poseActivated,0ull)<<'\n';
    if (m.customBuilt || m.customRejected || m.customDraws || m.customKept)
        out<<"custom graphics built="<<std::exchange(m.customBuilt,0ull)
               <<" rejected="<<std::exchange(m.customRejected,0ull)
               <<" recorded="<<std::exchange(m.customDraws,0ull)
               <<" retainedMesh="<<std::exchange(m.customKept,0ull)<<'\n';
    if (m.privateDraws || m.privateHits || m.privateMisses) {
        out<<"private passes submissions="<<std::exchange(m.privateDraws,0ull)
               <<" reused="<<std::exchange(m.privateHits,0ull)
               <<" rejected="<<std::exchange(m.privateMisses,0ull)
               <<" waitMs="<<m.privateWait.per(1)<<'\n';
    }
    if (m.indirectCalls) {
        const auto miss=std::exchange(m.indirectMiss,{});
        out<<"indirect calls="<<std::exchange(m.indirectCalls,0ull)<<" known="<<std::exchange(m.indirectKnown,0ull)
               <<" expandedDraws="<<std::exchange(m.indirectDraws,0ull)<<" unresolved="<<std::exchange(m.indirectUnresolved,0ull)
               <<" drawIndex="<<std::exchange(m.indirectDrawIndex,0ull)
               <<" state="<<miss.state<<" counter="<<miss.counter<<" writable="<<miss.writable
               <<" usage="<<miss.usage<<" noWrites="<<miss.noWrites<<" unknownBytes="<<miss.unknownBytes
               <<" partial="<<miss.partial<<" preserved="<<miss.preserved
               <<" shaderSkips="<<miss.shaderSkips<<" shaderRecords="<<miss.shaderRecords<<'\n';
    }
    if (m.deferred || m.immediate || m.builtVariants || m.failedVariants || m.variantFirstUse.ns)
        out<<"variants deferred="<<std::exchange(m.deferred,0ull)<<" immediate="<<std::exchange(m.immediate,0ull)
               <<" candidates="<<std::exchange(m.possibleVariants,0ull)<<" built="<<std::exchange(m.builtVariants,0ull)
               <<" failed="<<std::exchange(m.failedVariants,0ull)<<" createMs="<<m.variantCost.per(1)
               <<" longestMs="<<std::exchange(m.longestVariantNs,0ull)/1e6
               <<" firstDrawMs="<<m.variantFirstUse.per(1)<<" firstPatchMs="<<m.variantPatch.per(1)<<std::endl;
    if (settings.enabled && settings.slow) report_costs(rt->log,m.samplesByTime);
    else m.samplesByTime={};
    if (m.warmQueued || m.warmHits || m.warmWaits || m.warmMisses || m.warmFailed ||
        m.warmEvicted || m.warmLate || m.warmThrottled || m.warmQueueFull)
        out<<"prewarm queued="<<std::exchange(m.warmQueued,0u)<<" ready="<<std::exchange(m.warmHits,0u)
               <<" waited="<<std::exchange(m.warmWaits,0u)<<" waitMs="<<m.warmWait.per(1)
               <<" takenOver="<<std::exchange(m.warmMisses,0u)<<" failed="<<std::exchange(m.warmFailed,0u)
               <<" evicted="<<std::exchange(m.warmEvicted,0u)<<" late="<<std::exchange(m.warmLate,0u)
               <<" throttled="<<std::exchange(m.warmThrottled,0u)<<" queueFull="<<std::exchange(m.warmQueueFull,0u)<<'\n';
    // Driver calls on game threads can overlap. These are costs observed
    // during the longest game frame, not a partition of its wall time.
    if (m.driverFrames)
        out<<"pipeline interval frames="<<std::exchange(m.driverFrames,0u)
               <<" over16ms="<<std::exchange(m.driverSlowFrames,0u)
               <<" driverMs="<<std::exchange(m.driverNs,0ull)/1e6
               <<" editedOnlyMs="<<std::exchange(m.driverEditedNs,0ull)/1e6
               <<" longestCallMs="<<std::exchange(m.driverMaxNs,0ull)/1e6<<'\n';
    const auto slow=std::exchange(m.slowestPipelines,{});
    if (settings.enabled && settings.slow && slow.interval) rt->log<<"slowest frame="<<slow.frame<<" intervalMs="<<slow.interval/1e6
        <<" gamePipelineMs="<<slow.original/1e6<<" setupMs="<<slow.setup/1e6<<" firstDrawMs="<<slow.firstUse/1e6
        <<" gameCalls="<<slow.calls<<" gamePipelines="<<slow.pipelines<<" longestGameMs="<<slow.longest/1e6
        <<" gameCache="<<slow.gameCache<<" privateCache="<<slow.privateCache<<" editedPipelines="<<slow.edited
        <<" editedPrivate="<<slow.editedPrivate<<" editedOnlyMs="<<slow.editedOnly/1e6<<" mixedMs="<<slow.mixed/1e6<<'\n';
    out<<"draw lock waits="<<std::exchange(rt->metrics.lockStalls,0ull)<<" ms/frame="<<rt->metrics.lockWait.per(frames)
           <<" longestMs="<<std::exchange(rt->metrics.longestLockNs,0ull)/1e6<<std::endl;
    if (compute.samples) out<<"compute samples="<<compute.samples
        <<" GPU us/sample="<<compute.sampledGpuNs/compute.samples/1000
        <<" CPU fence us/sample="<<double(compute.sampledWaitNs)/compute.samples/1000<<std::endl;
    auto &mesh=rt->meshes;
    out<<"mesh hits="<<std::exchange(mesh.hits,0ull)<<" residentKB="<<mesh.bytes/1024
           <<" residentUploadKB/frame="<<std::exchange(mesh.uploaded,0ull)*perFrame/1024
           <<" streamedKB/frame="<<std::exchange(mesh.streamed,0ull)*perFrame/1024
           <<" indexHits="<<std::exchange(mesh.indexHits,0ull)<<" scans="<<std::exchange(mesh.indexChecks,0ull)
           <<" fileUploadKB="<<std::exchange(rt->uploads.uploaded,0ull)/1024
           <<" reloadHits="<<std::exchange(rt->uploads.reused,0ull)
           <<" reloadSavedKB="<<std::exchange(rt->uploads.savedBytes,0ull)/1024
           <<" reloadChanged="<<std::exchange(rt->uploads.changed,0ull)<<std::endl;
    const auto coreNs=rt->scripts.stats().coreNs;
    const auto previous=std::exchange(rt->metrics.lastCoreNs,coreNs);
    out<<"compute CPU ms/frame submit="<<compute.submitNs*perFrame/1e6
           <<" fence="<<compute.waitNs*perFrame/1e6<<" imageFence="<<compute.imageWaitNs*perFrame/1e6
           <<" core="<<(coreNs-std::min(coreNs,previous))*perFrame/1e6
           <<" readback="<<compute.readbackNs*perFrame/1e6<<" readbackKB="<<compute.readbackBytes*perFrame/1024
           <<" interval GPU="<<compute.dispatches<<" images="<<compute.images<<" small="<<compute.small
           <<" cpuHead="<<compute.cpuHead<<" gpuHead="<<compute.gpuHead
           <<" cpuWeighted="<<compute.cpuWeighted<<" gpuWeighted="<<compute.gpuWeighted
           <<" cpuShape="<<compute.cpuShape<<" zeroShape="<<compute.zeroShape<<" gpuShape="<<compute.gpuShape
           <<" repacked="<<compute.repacked<<" reusedDispatches="<<compute.replays<<"/"<<compute.comparisons
           <<" hostReplays="<<compute.directReplays<<" replayCopyKB/frame="<<compute.replayBytes*perFrame/1024
           <<" staticUploads="<<compute.staticUploads<<" staticHits="<<compute.staticHits
           <<" savedKB/frame="<<compute.staticBytesSaved*perFrame/1024
           <<" sparseUploads="<<compute.sparseUploads<<" sparseHits="<<compute.sparseHits
           <<" sparseSavedKB/frame="<<compute.sparseBytesSaved*perFrame/1024
           <<" inputKB/frame="<<compute.inputBytes*perFrame/1024<<" trimmedKB/frame="<<compute.trimmedBytes*perFrame/1024<<std::endl;
    std::vector<std::pair<uint64_t,std::string>> costs;
    for (auto &[name,c]:rt->metrics.costs) costs.emplace_back(c.ns,name);
    std::sort(costs.rbegin(),costs.rend());
    out<<"snapshot hits="<<std::exchange(rt->metrics.cacheHits,0ull)<<" vertexAliases="<<std::exchange(rt->metrics.aliasBindings,0ull)
           <<" sharedConstants="<<std::exchange(rt->metrics.sharedConstants,0ull)<<" patched="<<rt->metrics.patched
           <<" patch failures="<<rt->metrics.patchFailed<<"; shader CPU ms/frame and interval calls:";
    for (size_t i=0;i<std::min<size_t>(costs.size(),6);++i) {
        auto &[ns,name]=costs[i];
        out<<" "<<name<<" "<<double(ns)/1e6/std::max(1u,frames)<<"ms/"<<rt->metrics.costs[name].calls;
    }
    rt->metrics.costs.clear();
    out<<std::endl;
    std::vector<std::pair<u32,std::string>> reasons;
    for(auto &[why,n]:rt->metrics.reasons) reasons.emplace_back(n,why);
    std::sort(reasons.rbegin(),reasons.rend());
    for(size_t i=0;i<std::min<size_t>(reasons.size(),10);++i)
        out<<"fallback "<<reasons[i].first<<" x "<<reasons[i].second<<std::endl;
    rt->metrics.reasons.clear();
    if (rt->metrics.setsBuilt || rt->metrics.effectsBuilt)
        out<<"graphics sets built="<<std::exchange(rt->metrics.setsBuilt,0ull)
            <<" reused="<<std::exchange(rt->metrics.setsReused,0ull)<<" FX built="<<std::exchange(rt->metrics.effectsBuilt,0ull)
            <<" reused="<<std::exchange(rt->metrics.effectsReused,0ull)<<'\n';
    if (rt->desc.spanningWrites || rt->desc.spanningCopies || rt->desc.spanningTemplates)
        out<<"cross-binding updates writes="<<std::exchange(rt->desc.spanningWrites,0u)
            <<" copies="<<std::exchange(rt->desc.spanningCopies,0u)
            <<" templates="<<std::exchange(rt->desc.spanningTemplates,0u)<<'\n';
    if (rt->metrics.textureHashBytes || rt->metrics.gameImagesRead)
        out<<"texture uploads KB="<<std::exchange(rt->metrics.textureHashBytes,0ull)/1024
               <<" hash ms="<<rt->metrics.textureHashCost.per(1)<<" restored views="<<std::exchange(rt->metrics.gameImagesRead,0ull)<<'\n';
    if (rt->desc.retainedUploads || rt->desc.retainedHits || rt->desc.staleUploads ||
        rt->desc.pendingSources || rt->desc.missingStaging || rt->desc.reclaimedBytes)
        out<<"texture sources retainedKB="<<rt->desc.retainedBytes/1024
               <<" saved="<<std::exchange(rt->desc.retainedUploads,0ull)
               <<" hits="<<std::exchange(rt->desc.retainedHits,0ull)
               <<" stale="<<std::exchange(rt->desc.staleUploads,0ull)
               <<" pending="<<std::exchange(rt->desc.pendingSources,0ull)
               <<" stagingGone="<<std::exchange(rt->desc.missingStaging,0ull)
               <<" reclaimedKB="<<std::exchange(rt->desc.reclaimedBytes,0ull)/1024<<'\n';
    if (rt->metrics.checkedWindows || rt->metrics.unavailableWindows)
        out<<"instance windows checked="<<std::exchange(rt->metrics.checkedWindows,0u)
            <<" changed="<<std::exchange(rt->metrics.changedWindows,0u)<<" unavailable="<<std::exchange(rt->metrics.unavailableWindows,0u)<<'\n';
    auto &clock=rt->clock;
    out<<"frame submissions scripts="<<std::exchange(clock.batches,0u)
           <<" signalled="<<std::exchange(clock.signalled,0u)
           <<" beforeNextDraw="<<std::exchange(clock.handoffs,0u)
           <<" presentsDuringRecording="<<std::exchange(clock.duringRecording,0u)
           <<" earlierBatches="<<std::exchange(clock.late,0u)<<'\n';
    // The rows of one sample take several milliseconds of recording time.
    // Three after a start and then one a minute describe a scene well enough.
    if (const auto report=rt->metrics.reports++;settings.sampling() && !rt->metrics.sampleStart && (report<3 || report%6==0))
        rt->metrics.sampleStart=rt->frame+1;
}
} // namespace ef::vk
