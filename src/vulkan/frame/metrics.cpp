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
void log_frame() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    if (now - rt->last < seconds(10)) return;
    rt->graphicsCache.checkpoint(rt->device,rt->log,GetTickCount64());
    uid::report(rt->log);
    lod::report(rt->log);
    camera::report(rt->log);
    squad::report(rt->log);
    crash_upload::report(rt->log);
    hdr_report(rt->log);
    auto frames=rt->frame-rt->lastFrame;
    rt->lastFrame=rt->frame;
    const auto secondsElapsed=duration<double>(now-rt->last).count();
    const auto presented=rt->metrics.presents.exchange(0);
    const auto [median,p95,p99,low1]=rt->frameTimes.report();
    rt->log<<"game fps="<<frames/secondsElapsed<<" presents/s="<<presented/secondsElapsed
           <<" game frame ms p50="<<median<<" p95="<<p95<<" p99="<<p99<<" gameLow1Fps="<<low1<<std::endl;
    const auto vertexNs=rt->scripts.stats().vertexNs;
    const auto lastVertexNs=std::exchange(rt->metrics.lastVertexNs,vertexNs);
    rt->log<<"game frames="<<frames<<" clock="<<(rt->clock.markerSeen?"reflex":rt->clock.submitSeen?"submit":"present")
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
           <<" menuWait(included)="<<rt->metrics.menuWait.per(frames)<<" menuSubmit(included)="<<rt->metrics.menuSubmit.per(frames)
           <<" input(included)="<<rt->metrics.inputCost.per(frames)
           <<" presentVM(included)="<<rt->metrics.presentScriptCost.per(frames)
           <<" vertices(included)="<<double(vertexNs-std::min(vertexNs,lastVertexNs))/(std::max(1u,frames)*1e6)<<std::endl;
    rt->last = now;
    rt->log << "scripts=" << rt->metrics.scripted.exchange(0) << " fallback="<<rt->metrics.fallback.exchange(0)
        <<" dispatches="<<rt->scripts.stats().dispatches<<" errors="<<rt->scripts.stats().errors<<" ";
    rt->log << "unavailableTextures="<<rt->scripts.stats().missingTextures<<" presents=" << presented << " indexed=" << rt->metrics.draws.exchange(0)
        << " hashed=" << rt->metrics.tested.exchange(0) << " skipped=" << rt->metrics.skipped.exchange(0)
        << " replaced=" << rt->metrics.replaced.exchange(0) << " unavailable=" << rt->metrics.unavailable.exchange(0)
        << " unmapped=" << rt->metrics.unmapped.exchange(0) << std::endl;
    rt->log<<rt->scripts.diagnostics(5);
    const auto &script=rt->scripts.stats();
    if (script.features.shape) rt->log<<"native shape totals built="<<script.shapeBuilds
        <<" reused="<<script.shapeReuses<<'\n';
    if (script.vertexReads) rt->log<<"native vertex totals reads="<<script.vertexReads
        <<" shared="<<script.vertexShared<<" MiB="<<script.vertexBytes/1048576<<'\n';
    if (script.features.identity) rt->log<<"native identity totals original="<<script.identityOriginal
        <<" ambiguous="<<script.identityAmbiguous<<" recycled="<<script.identityRecycled<<'\n';
    if (script.features.skeleton) rt->log<<"native rig totals imports="<<script.skeletonImports
        <<" reused="<<script.skeletonReuses<<" rejected="<<script.skeletonFallbacks
        <<" retained="<<script.poseKeeps<<'\n';
    if (rt->metrics.nativeDraws || rt->metrics.emissions || rt->metrics.unavailableGlow ||
        rt->metrics.glowMisses.has_auxiliary()) {
        rt->log<<"nativeDraws="<<std::exchange(rt->metrics.nativeDraws,0ull)
               <<" nativeGlow="<<std::exchange(rt->metrics.emissions,0ull)
               <<" unavailableGlow="<<std::exchange(rt->metrics.unavailableGlow,0ull);
        rt->metrics.glowMisses.append(rt->log);
        rt->log<<'\n';
    }
    if (rt->metrics.noFade) rt->log<<"nativeNoFade="<<std::exchange(rt->metrics.noFade,0ull)<<'\n';
    if (rt->metrics.screenFade || rt->metrics.screenOpacity || rt->metrics.screenCoverage)
        rt->log<<"visible modules distance="<<std::exchange(rt->metrics.screenFade,0u)
               <<" opacity="<<std::exchange(rt->metrics.screenOpacity,0u)
               <<" coverage="<<std::exchange(rt->metrics.screenCoverage,0u)<<'\n';
    if (rt->metrics.ttlRequests || rt->metrics.ttlDepthCopies)
        rt->log<<"TTL requests="<<std::exchange(rt->metrics.ttlRequests,0ull)
               <<" lit="<<std::exchange(rt->metrics.ttlLit,0ull)
               <<" compatibleTargets="<<std::exchange(rt->metrics.ttlLayers,0ull)
               <<" matchingDepthCopies="<<std::exchange(rt->metrics.ttlDepthCopies,0ull)
               <<" storedInputs="<<std::exchange(rt->metrics.ttlInputs,0ull)
               <<" estimatedFits="<<std::exchange(rt->metrics.ttlBudgetFits,0ull)
               <<" limited="<<std::exchange(rt->metrics.ttlBudgetLimited,0ull)<<'\n';
    if (rt->metrics.ttlIneligible || rt->metrics.ttlPipelineMiss || rt->metrics.ttlResourceMiss ||
        rt->metrics.ttlArmed || rt->metrics.ttlCommitted || rt->metrics.ttlKept)
        rt->log<<"TTL replay armed="<<std::exchange(rt->metrics.ttlArmed,0ull)
               <<" composed="<<std::exchange(rt->metrics.ttlCommitted,0ull)
               <<" opaque="<<std::exchange(rt->metrics.ttlKept,0ull)
               <<" ineligible="<<std::exchange(rt->metrics.ttlIneligible,0ull)
               <<" pipeline="<<std::exchange(rt->metrics.ttlPipelineMiss,0ull)
               <<" resources="<<std::exchange(rt->metrics.ttlResourceMiss,0ull)<<'\n';
    if (rt->metrics.cutouts || rt->metrics.unavailableCutouts || rt->metrics.discardMaps) {
        rt->log<<"cutouts="<<std::exchange(rt->metrics.cutouts,0ull)<<" unavailableCutouts="
               <<std::exchange(rt->metrics.unavailableCutouts,0ull)
               <<" discardMaps="<<std::exchange(rt->metrics.discardMaps,0ull);
        rt->metrics.cutoutMisses.append(rt->log);
        rt->log<<'\n';
    }
    if (rt->metrics.rainSamples || rt->metrics.rainMaps || rt->metrics.unavailableRain)
        rt->log<<"rainMaps="<<std::exchange(rt->metrics.rainMaps,0ull)
               <<" rainSamples="<<std::exchange(rt->metrics.rainSamples,0ull)
               <<" unavailableRain="<<std::exchange(rt->metrics.unavailableRain,0ull)<<'\n';
    const auto compute=rt->kernels.take_stats();
    if (compute.batches) rt->log<<"compute batches="<<compute.batches<<" deviceLocal="<<compute.localBatches
        <<" avoidedSubmissions="<<compute.mergedDispatches<<'\n';
    constexpr double MiB=1024.0*1024;
    rt->log<<"memory MiB usage="<<rt->budget.usage/MiB<<" budget="<<rt->budget.limit/MiB
           <<" peak="<<rt->budget.peak/MiB<<" capacity="<<rt->budget.capacity/MiB
           <<" fileImages="<<compute.fileBytes/MiB<<" peakFileImages="<<compute.peakFileBytes/MiB
           <<" sharedFiles="<<compute.fileShares<<" evictedFiles="<<compute.evictedFiles
           <<" released="<<compute.evictedBytes/MiB
           <<" reusedImages="<<compute.reusedImages<<" changedImages="<<compute.changedImages<<'\n';
    const auto perFrame=1.0/std::max(1u,frames);
    if (compute.compiled || compute.shared || compute.precompiled || compute.reloadHits || compute.decoded || rt->metrics.graphicsSetup.ns) {
        rt->log<<"setup interval ms HLSL="<<compute.compileNs/1e6<<" compiled="<<compute.compiled
               <<" shared="<<compute.shared<<" computePipelines="<<compute.pipelineNs/1e6
               <<" firstUse="<<compute.firstUseNs/1e6<<" precompiled="<<compute.precompiled
               <<" background="<<compute.backgroundNs/1e6
               <<" graphicsSetup="<<rt->metrics.graphicsSetup.per(1)<<" patch(included)="<<rt->metrics.patchCost.per(1)
               <<" textureDecode="<<compute.decodeNs/1e6<<" images="<<compute.decoded
               <<" reducedImages="<<compute.reducedImages<<" reloadHits="<<compute.reloadHits<<std::endl;
    }
    auto &m=rt->metrics;
    if (m.poseDeferred || m.poseActivated)
        rt->log<<"pose batches deferred="<<std::exchange(m.poseDeferred,0ull)
               <<" activated="<<std::exchange(m.poseActivated,0ull)<<'\n';
    if (m.customBuilt || m.customRejected || m.customDraws || m.customKept)
        rt->log<<"custom graphics built="<<std::exchange(m.customBuilt,0ull)
               <<" rejected="<<std::exchange(m.customRejected,0ull)
               <<" recorded="<<std::exchange(m.customDraws,0ull)
               <<" retainedMesh="<<std::exchange(m.customKept,0ull)<<'\n';
    if (m.privateDraws || m.privateHits || m.privateMisses) {
        rt->log<<"private passes submissions="<<std::exchange(m.privateDraws,0ull)
               <<" reused="<<std::exchange(m.privateHits,0ull)
               <<" rejected="<<std::exchange(m.privateMisses,0ull)
               <<" waitMs="<<m.privateWait.per(1)<<'\n';
    }
    if (m.indirectCalls) {
        const auto miss=std::exchange(m.indirectMiss,{});
        rt->log<<"indirect calls="<<std::exchange(m.indirectCalls,0ull)<<" known="<<std::exchange(m.indirectKnown,0ull)
               <<" expandedDraws="<<std::exchange(m.indirectDraws,0ull)<<" unresolved="<<std::exchange(m.indirectUnresolved,0ull)
               <<" drawIndex="<<std::exchange(m.indirectDrawIndex,0ull)
               <<" state="<<miss.state<<" counter="<<miss.counter<<" writable="<<miss.writable
               <<" usage="<<miss.usage<<" noWrites="<<miss.noWrites<<" unknownBytes="<<miss.unknownBytes
               <<" partial="<<miss.partial<<" preserved="<<miss.preserved
               <<" shaderSkips="<<miss.shaderSkips<<" shaderRecords="<<miss.shaderRecords<<'\n';
    }
    if (m.deferred || m.immediate || m.builtVariants || m.failedVariants || m.variantFirstUse.ns)
        rt->log<<"variants deferred="<<std::exchange(m.deferred,0ull)<<" immediate="<<std::exchange(m.immediate,0ull)
               <<" candidates="<<std::exchange(m.possibleVariants,0ull)<<" built="<<std::exchange(m.builtVariants,0ull)
               <<" failed="<<std::exchange(m.failedVariants,0ull)<<" createMs="<<m.variantCost.per(1)
               <<" longestMs="<<std::exchange(m.longestVariantNs,0ull)/1e6
               <<" firstDrawMs="<<m.variantFirstUse.per(1)<<" firstPatchMs="<<m.variantPatch.per(1)<<std::endl;
    if (m.warmQueued || m.warmHits || m.warmWaits || m.warmMisses || m.warmFailed)
        rt->log<<"prewarm queued="<<std::exchange(m.warmQueued,0u)<<" ready="<<std::exchange(m.warmHits,0u)
               <<" waited="<<std::exchange(m.warmWaits,0u)<<" waitMs="<<m.warmWait.per(1)
               <<" takenOver="<<std::exchange(m.warmMisses,0u)<<" failed="<<std::exchange(m.warmFailed,0u)<<'\n';
    // Driver calls on game threads can overlap. These are costs observed
    // during the longest game frame, not a partition of its wall time.
    if (m.driverFrames)
        rt->log<<"pipeline interval frames="<<std::exchange(m.driverFrames,0u)
               <<" over16ms="<<std::exchange(m.driverSlowFrames,0u)
               <<" driverMs="<<std::exchange(m.driverNs,0ull)/1e6
               <<" editedOnlyMs="<<std::exchange(m.driverEditedNs,0ull)/1e6
               <<" longestCallMs="<<std::exchange(m.driverMaxNs,0ull)/1e6<<'\n';
    const auto slow=std::exchange(m.slowestPipelines,{});
    if (slow.interval) rt->log<<"slowest frame="<<slow.frame<<" intervalMs="<<slow.interval/1e6
        <<" gamePipelineMs="<<slow.original/1e6<<" setupMs="<<slow.setup/1e6<<" firstDrawMs="<<slow.firstUse/1e6
        <<" gameCalls="<<slow.calls<<" gamePipelines="<<slow.pipelines<<" longestGameMs="<<slow.longest/1e6
        <<" gameCache="<<slow.gameCache<<" privateCache="<<slow.privateCache<<" editedPipelines="<<slow.edited
        <<" editedPrivate="<<slow.editedPrivate<<" editedOnlyMs="<<slow.editedOnly/1e6<<" mixedMs="<<slow.mixed/1e6<<'\n';
    rt->log<<"draw lock waits="<<std::exchange(rt->metrics.lockStalls,0ull)<<" ms/frame="<<rt->metrics.lockWait.per(frames)
           <<" longestMs="<<std::exchange(rt->metrics.longestLockNs,0ull)/1e6<<std::endl;
    if (compute.samples) rt->log<<"compute samples="<<compute.samples
        <<" GPU us/sample="<<compute.sampledGpuNs/compute.samples/1000
        <<" CPU fence us/sample="<<double(compute.sampledWaitNs)/compute.samples/1000<<std::endl;
    auto &mesh=rt->meshes;
    rt->log<<"mesh hits="<<std::exchange(mesh.hits,0ull)<<" residentKB="<<mesh.bytes/1024
           <<" residentUploadKB/frame="<<std::exchange(mesh.uploaded,0ull)*perFrame/1024
           <<" streamedKB/frame="<<std::exchange(mesh.streamed,0ull)*perFrame/1024
           <<" indexHits="<<std::exchange(mesh.indexHits,0ull)<<" scans="<<std::exchange(mesh.indexChecks,0ull)
           <<" fileUploadKB="<<std::exchange(rt->uploads.uploaded,0ull)/1024
           <<" reloadHits="<<std::exchange(rt->uploads.reused,0ull)
           <<" reloadSavedKB="<<std::exchange(rt->uploads.savedBytes,0ull)/1024
           <<" reloadChanged="<<std::exchange(rt->uploads.changed,0ull)<<std::endl;
    const auto coreNs=rt->scripts.stats().coreNs;
    const auto previous=std::exchange(rt->metrics.lastCoreNs,coreNs);
    rt->log<<"compute CPU ms/frame submit="<<compute.submitNs*perFrame/1e6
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
    rt->log<<"snapshot hits="<<std::exchange(rt->metrics.cacheHits,0ull)<<" vertexAliases="<<std::exchange(rt->metrics.aliasBindings,0ull)
           <<" sharedConstants="<<std::exchange(rt->metrics.sharedConstants,0ull)<<" patched="<<rt->metrics.patched
           <<" patch failures="<<rt->metrics.patchFailed<<"; shader CPU ms/frame and interval calls:";
    for (size_t i=0;i<std::min<size_t>(costs.size(),6);++i) {
        auto &[ns,name]=costs[i];
        rt->log<<" "<<name<<" "<<double(ns)/1e6/std::max(1u,frames)<<"ms/"<<rt->metrics.costs[name].calls;
    }
    rt->metrics.costs.clear();
    rt->log<<std::endl;
    std::vector<std::pair<u32,std::string>> reasons;
    for(auto &[why,n]:rt->metrics.reasons) reasons.emplace_back(n,why);
    std::sort(reasons.rbegin(),reasons.rend());
    for(size_t i=0;i<std::min<size_t>(reasons.size(),10);++i)
        rt->log<<"fallback "<<reasons[i].first<<" x "<<reasons[i].second<<std::endl;
    rt->metrics.reasons.clear();
    if (rt->metrics.setsBuilt || rt->metrics.effectsBuilt)
        rt->log<<"graphics sets built="<<std::exchange(rt->metrics.setsBuilt,0ull)
            <<" reused="<<std::exchange(rt->metrics.setsReused,0ull)<<" FX built="<<std::exchange(rt->metrics.effectsBuilt,0ull)
            <<" reused="<<std::exchange(rt->metrics.effectsReused,0ull)<<'\n';
    if (rt->desc.spanningWrites || rt->desc.spanningCopies || rt->desc.spanningTemplates)
        rt->log<<"cross-binding updates writes="<<std::exchange(rt->desc.spanningWrites,0u)
            <<" copies="<<std::exchange(rt->desc.spanningCopies,0u)
            <<" templates="<<std::exchange(rt->desc.spanningTemplates,0u)<<'\n';
    if (rt->metrics.textureHashBytes || rt->metrics.gameImagesRead)
        rt->log<<"texture uploads KB="<<std::exchange(rt->metrics.textureHashBytes,0ull)/1024
               <<" hash ms="<<rt->metrics.textureHashCost.per(1)<<" restored views="<<std::exchange(rt->metrics.gameImagesRead,0ull)<<'\n';
    if (rt->desc.retainedUploads || rt->desc.retainedHits || rt->desc.staleUploads ||
        rt->desc.pendingSources || rt->desc.missingStaging || rt->desc.reclaimedBytes)
        rt->log<<"texture sources retainedKB="<<rt->desc.retainedBytes/1024
               <<" saved="<<std::exchange(rt->desc.retainedUploads,0ull)
               <<" hits="<<std::exchange(rt->desc.retainedHits,0ull)
               <<" stale="<<std::exchange(rt->desc.staleUploads,0ull)
               <<" pending="<<std::exchange(rt->desc.pendingSources,0ull)
               <<" stagingGone="<<std::exchange(rt->desc.missingStaging,0ull)
               <<" reclaimedKB="<<std::exchange(rt->desc.reclaimedBytes,0ull)/1024<<'\n';
    if (rt->metrics.checkedWindows || rt->metrics.unavailableWindows)
        rt->log<<"instance windows checked="<<std::exchange(rt->metrics.checkedWindows,0u)
            <<" changed="<<std::exchange(rt->metrics.changedWindows,0u)<<" unavailable="<<std::exchange(rt->metrics.unavailableWindows,0u)<<'\n';
    auto &clock=rt->clock;
    rt->log<<"frame submissions scripts="<<std::exchange(clock.batches,0u)
           <<" signalled="<<std::exchange(clock.signalled,0u)
           <<" beforeNextDraw="<<std::exchange(clock.handoffs,0u)
           <<" presentsDuringRecording="<<std::exchange(clock.duringRecording,0u)
           <<" earlierBatches="<<std::exchange(clock.late,0u)<<'\n';
    // The rows of one sample take several milliseconds of recording time.
    // Three after a start and then one a minute describe a scene well enough.
    if (const auto report=rt->metrics.reports++;!rt->metrics.sampleStart && (report<3 || report%6==0))
        rt->metrics.sampleStart=rt->frame+1;
}
} // namespace ef::vk
