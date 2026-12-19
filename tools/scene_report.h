#pragma once
#include "material_report.h"
#include "reload_report.h"
#include "scene_inputs.h"
#include "scene_motion.h"

namespace ef::audit {
struct SceneResult {
    u32 inputs{},packets{},skipped{},failed{},missing{},overlays{},widgets{},digest{};
    bool operator==(const SceneResult &) const =default;
};

struct SceneStep {
    static constexpr u32 dwell=8;
    u32 frame,group=UINT32_MAX,outputs=3;
    bool paired{},reverse{},toggle{},focused=true;
    SceneStep(u32 index,u32 groups):frame(index) {
        const auto end=6+dwell*groups;
        if (index<6) {
            if (index==2) outputs=31;
            if (index==3) outputs=0;
            paired=index==4 || index==5;
            reverse=index==5;
        } else if (index<end) {
            group=(index-6)/dwell;
            // Let the previous owner expire and the current actor register
            // before testing the opener, release, close and focus loss.
            const auto phase=(index-6)%dwell;
            toggle=phase==4 || phase==6;
            focused=phase!=7;
        } else {
            if (index==end) outputs=1;
            reverse=index==end+3;
        }
    }
};

inline SceneResult scene_step(Scripts &scripts,const std::vector<SceneGroup> &groups,
                              std::vector<u32> &coverage,const SceneStep &step,bool indirect,
                              MotionReport *motion=nullptr) {
    SceneResult total;
    MaterialReport materials;
    const auto [frame,group,outputs,paired,reverse,toggle,focused]=step;
    const auto begin=u32(groups.size())*SceneStep::dwell+12;
    const auto time=frame<begin?0.25f*(frame+1):0.25f*begin+float(frame+1-begin)/120.f;
    Frame event{time,0.5f,0.5f,3840,2160};
    event.focused=focused;
    event.pressed=[toggle](std::string_view key){return key=="/" && toggle;};
    scripts.present(event);
    for (const auto &quad:scripts.overlay()) {
        ++total.overlays;
        total.widgets+=quad.widget;
        materials.word(quad.count);
        materials.word(quad.start);
        materials.image(quad.image);
    }
    auto visit=[&](u32 g,const SceneInput &source,MotionReport::Pass *pass,u32 ordinal) {
        const auto &actor=groups[g];
        auto in=source.make(scripts,pass?pass->outputs:outputs,paired?2:1,pass?4ull*frame+ordinal+1:frame+1);
        if (pass) {
            materials.word(pass->outputs);
            if (pass->outputs) {
                in.targetWidth=int(pass->width);
                in.targetHeight=int(pass->height);
            }
        }
        in.indirect=indirect;
        materials.word(g);
        const auto resolve=in.resolve;
        for (size_t i=0;i<actor.draws.size();++i) {
            const auto index=reverse?actor.draws.size()-i-1:i;
            const auto &[hash,count,first]=actor.draws[index];
            in.hash=hash;in.first=first;in.count=count;
            if (!actor.vertices.empty()) in.resolve=[&,vb=actor.vertices[index]](std::string_view name) {
                return name=="vb0"?vb:resolve(name);
            };
            if (!scripts.interested(hash,in.arguments())) continue;
            auto result=scripts.execute(in);
            if (pass) {
                ++pass->inputs;
                pass->original+=!result.skip;
                pass->hidden+=result.skip && result.draws.empty();
            }
            ++total.inputs;
            total.failed+=result.failed;
            total.missing+=result.missingTexture;
            total.skipped+=result.skip && result.draws.empty();
            total.packets+=u32(result.draws.size());
            coverage[g]+=u32(result.draws.size());
            materials.word(hash);materials.word(count);materials.word(first);
            materials.word(result.skip);materials.word(u32(result.draws.size()));
            for (const auto &packet:result.draws) {
                materials.add(in,packet);
                if (pass) MotionReport::sample(materials,packet,*pass);
                materials.word(bool(packet.graphics));
                materials.word(packet.namedMaterial);
                materials.word(packet.slots.wideBlend);
                materials.word(bool(packet.opacity));
            }
            if (result.failed && total.failed<=4)
                std::cerr<<"Failed frame="<<frame<<" group="<<g<<" ib="<<std::hex<<hash
                         <<std::dec<<" count="<<count<<" first="<<first<<" reason="<<result.reason<<'\n';
        }
    };
    if (motion) {
        const MotionStep tick{frame-begin};
        motion->pairs+=paired;
        motion->reversals+=paired && reverse;
        for (u32 g=0;g<groups.size();++g) {
            if (tick.present(g)) tick.animate(motion->input(g,tick),g);
            else ++motion->departures;
        }
        for (u32 p=0;p<motion->passes.size();++p) for (u32 k=0;k<groups.size();++k) {
            const u32 g=reverse?u32(groups.size())-1-k:k;
            if (tick.present(g)) visit(g,motion->input(g,tick),&motion->passes[p],p);
        }
    } else for (u32 k=0;k<groups.size();++k) {
        const auto g=reverse?u32(groups.size())-k-1:k;
        if (group!=UINT32_MAX && g!=group) continue;
        visit(g,reverse && paired?groups[g].reversed:groups[g].regular,nullptr,0);
    }
    total.digest=materials.digest;
    return total;
}

// Use a real reload transaction and the same compute device, never a
// persistence target. Compare packets, not the driver's timing or object IDs.
inline int scene_report(const std::filesystem::path &mods,Kernels &kernels,std::span<wchar_t *> paths) {
    u32 steady=0;
    bool indirect=false,moving=false,every=false;
    u32 vertices=0;
    while (!paths.empty()) {
        const std::wstring_view option=paths.front();
        if ((option==L"--vertices" || option==L"--vertices=16" || option==L"--vertices=24" || option==L"--vertices=40") && !vertices) {
            vertices=option.ends_with(L"40")?40:option.ends_with(L"24")?24:16;
            paths=paths.subspan(1);
            continue;
        }
        if ((option==L"--indirect" && !indirect) || (option==L"--frames" && !every)) {
            (option==L"--indirect"?indirect:every)=true;
            paths=paths.subspan(1);
            continue;
        }
        if (!option.starts_with(L"--steady=") && !option.starts_with(L"--motion=")) break;
        if (steady) return 2;
        moving=option.starts_with(L"--motion=");
        for (wchar_t c:std::wstring_view(paths[0]).substr(9)) {
            if (c<L'0' || c>L'9' || steady>10000) return 2;
            steady=steady*10+(c-L'0');
        }
        if (!steady || paths.size()<2) return 2;
        paths=paths.subspan(1);
    }
    if (paths.empty()) return 2;
    if (indirect) std::cout<<"Source draw type: decoded indirect\n";
    std::vector<SceneGroup> groups;
    for (auto path:paths) {
        const std::filesystem::path relative(path);
        if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory() ||
            std::find(relative.begin(),relative.end(),"..")!=relative.end() ||
            !std::filesystem::is_directory(mods/relative)) return 2;
        auto &g=groups.emplace_back(mods/relative,u32(groups.size()));
        if (vertices) g.add_vertices(vertices);
        std::cout<<"Group "<<groups.size()-1<<" selectors="<<g.draws.size()<<'\n';
        if (g.draws.empty()) return 2;
    }
    Scripts scripts;
    scripts.set_dispatch([&](auto &file,auto &cs){return kernels.execute(file,cs);});
    scripts.load(mods);
    kernels.prewarm(scripts.compute_files());
    kernels.finish_prewarm();
    std::vector<SceneResult> baseline;
    bool ok=true;
    for (u32 round=0;round<2;++round) {
        if (round) {
            ScriptReload reload;
            ScriptReload::Build build;
            if (!ready(reload,mods)) return 4;
            kernels.reload();
            if (!reload.activate(scripts,build)) return 4;
            kernels.prewarm(std::move(build.shaders));
            kernels.finish_prewarm();
        }
        const auto &stats=scripts.stats();
        std::cout<<"Run "<<round<<" files="<<stats.files<<" native="<<stats.nativeEntries
                 <<" invalid="<<stats.invalid<<" fallback="<<stats.fallbackPacks<<'\n';
        std::vector<u32> coverage(groups.size()),solo(groups.size());
        unsigned changes=0;
        const auto warm=u32(groups.size())*SceneStep::dwell+12;
        std::vector<double> times;
        times.reserve(steady);
        ComputeStats compute{};
        MotionReport motion;
        if (moving) motion.prepare(u32(groups.size()));
        for (u32 frame=0;frame<warm+steady;++frame) {
            SceneStep event(frame,u32(groups.size()));
            const bool active=moving && frame>=warm;
            if (active) {
                const MotionStep movement{frame-warm};
                event.paired=movement.paired();
                event.reverse=movement.reverse();
                event.focused=movement.tick%96!=71;
            }
            const auto start=std::chrono::steady_clock::now();
            auto step=scene_step(scripts,groups,coverage,event,indirect,active?&motion:nullptr);
            if (frame+1==warm) compute=kernels.take_stats();
            if (frame>=warm) times.push_back(std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-start).count());
            if (event.group!=UINT32_MAX) solo[event.group]+=step.packets;
            if (!round) baseline.push_back(step);
            else if (baseline[frame]!=step) {
                if (++changes<=4) std::cerr<<"Changed frame="<<frame<<" expected="<<std::hex
                    <<baseline[frame].digest<<" actual="<<step.digest<<std::dec<<'\n';
            }
            if (step.failed || step.missing) ok=false;
            // --frames prints every steady or motion frame, for comparing two runs frame by frame.
            if (!every && frame>=warm && frame+1<warm+steady && !step.failed && !step.missing) continue;
            std::cout<<"Frame "<<frame<<" group="<<int(event.group)<<" outputs="<<(active?"multi":std::to_string(event.outputs))
                     <<" instances="<<(event.paired?2:1)<<" inputs="<<step.inputs<<" packets="<<step.packets
                     <<" skips="<<step.skipped<<" errors="<<step.failed<<" missing="<<step.missing
                     <<" overlay="<<step.overlays<<" widgets="<<step.widgets<<" digest="<<std::hex
                     <<step.digest<<std::dec<<std::endl;
        }
        if (moving) motion.print(round);
        if (steady) {
            const auto t=kernels.take_stats();
            std::sort(times.begin(),times.end());
            auto ms=[&](size_t percent){return times[(times.size()*percent+99)/100-1];};
            std::cout<<(moving?"Moving ":"Steady ")<<round<<" frames="<<steady<<" p50Ms="<<ms(50)<<" p95Ms="<<ms(95)
                     <<" p99Ms="<<ms(99)<<" maxMs="<<times.back()<<" GPU="<<t.dispatches
                     <<" reused="<<t.replays<<" compared="<<t.comparisons<<" staged="<<t.inputBytes
                     <<" hostReplays="<<t.directReplays<<" hostCopy="<<t.replayBytes
                     <<" readback="<<t.readbackBytes<<" waitMs="<<(t.waitNs+t.imageWaitNs)/1e6
                     <<" fileImages="<<t.fileBytes<<" peakImages="<<t.peakFileBytes<<std::endl;
        }
        std::cout<<"Round "<<round<<" changes="<<changes<<" errors="<<stats.errors
                 <<" poseImports="<<stats.skeletonImports<<" poseReuses="<<stats.skeletonReuses
                 <<" poseFallbacks="<<stats.skeletonFallbacks<<" shapeBuilds="<<stats.shapeBuilds
                 <<" shapeReuses="<<stats.shapeReuses<<" warmGPU="<<compute.dispatches
                 <<" warmStaged="<<compute.inputBytes<<" warmReadback="<<compute.readbackBytes
                 <<" recompiled="<<compute.precompiled<<" reused="<<compute.reloadHits<<" coverage=";
        for (auto count:coverage) std::cout<<count<<',';
        std::cout<<" solo=";
        for (auto count:solo) std::cout<<count<<',';
        std::cout<<std::endl;
        if (changes || stats.invalid || stats.fallbackPacks || stats.errors ||
            std::find(solo.begin(),solo.end(),0u)!=solo.end()) ok=false;
    }
    if (steady && !moving) {
        // Isolate one additional diagnostic step from the timed frames.
        // Report basenames only. Leave uploads, variables and files intact.
        scripts.set_dispatch([&](auto &file,auto &cs) {
            const auto result=kernels.execute(file,cs);
            const auto t=kernels.take_stats();
            if (t.dispatches || t.readbackBytes || t.directReplays) {
                std::cout<<"Dispatch "<<file.filename().string()<<" groups="<<cs.groups[0]<<','
                         <<cs.groups[1]<<','<<cs.groups[2]<<" GPU="<<t.dispatches<<" reused="<<t.replays
                         <<" staged="<<t.inputBytes<<" readback="<<t.readbackBytes
                         <<" hostReplays="<<t.directReplays<<" hostCopy="<<t.replayBytes<<'\n';
            }
            return result;
        });
        std::vector<u32> coverage(groups.size());
        auto sample=scene_step(scripts,groups,coverage,SceneStep(u32(baseline.size()),u32(groups.size())),indirect);
        if (sample.failed || sample.missing) ok=false;
    }
    return ok?0:5;
}
} // namespace ef::audit
