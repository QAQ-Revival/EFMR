#include "compiler.h"
#include "entries.h"
#include "recursive.h"
#include "script/functions.h"
#include "script/vm/machine.h"
#include <algorithm>

namespace ef::script {
// Conditions before the first section apply to the whole file, including
// nested includes. Do not resolve run-time state against an empty frame.
std::optional<bool> Compiler::include_condition(SV text) {
    try {
        auto vm=std::make_unique<Machine>();
        auto &program=vm->program;
        Compiler compiler(program);
        const auto id=compiler.expression(lower(string(text)));
        if (!id) return {};
        for (auto &expr:program.exprs) {
            if (expr.op==Code::Query || expr.op==Code::Index || expr.op==Code::Identity) return {};
            if (expr.op==Code::Func && !pure_function(expr)) return {};
            if (expr.op!=Code::Value) continue;
            const auto &name=program.symbols[expr.a].name;
            if (name=="true" || name=="false" || name.empty() || name.starts_with("dxgi_format_")) continue;
            if (name!="sli" && name!="stereo_active" && name!="stereo_available" && name!="dx12") return {};
            expr=Expr{Code::Num};
        }
        const auto result=vm->eval(id);
        if (std::isfinite(result)) return result!=0;
    } catch (const Fault &) {}
    return {};
}

File read_file(const fs::path &path,const fs::path &base,const JoinedEntries &joined) {
    auto logical=path.lexically_relative(base);
    const bool native=lower(utf(path.extension()))==".efvk";
    if (native) logical.replace_extension(".ini");
    File f{lower(utf(logical)),utf(path.lexically_relative(base)),{},path.parent_path(),{},native};
    if (auto found=joined.find(path);found!=joined.end())
        for (const auto &[line,part]:found->second.parts) f.parts.emplace_back(line,utf(part.lexically_relative(base)));
    auto in=entry_stream(path,joined);
    u32 number=0;
    for (string line;std::getline(*in,line);) {
        ++number;
        if (line.starts_with("\xef\xbb\xbf")) line.erase(0,3);
        auto comment=line.find(';');
        if (comment!=line.npos && line.find('"')<comment) {
            const auto end=line.find('"',line.find('"')+1);
            if (end!=line.npos && end>comment) comment=line.find(';',end+1);
        }
        line=trim(SV(line).substr(0,comment));
        if (line.empty()) continue;
        if (line.front()=='[' && line.back()==']') {
            f.sections.push_back({lower(trim(SV(line).substr(1,line.size()-2)))});
            f.sections.back().header=number;
        } else if (!f.sections.empty()) {
            f.sections.back().lines.emplace_back(std::move(line));
            f.sections.back().numbers.push_back(number);
        }
        else {
            auto [key,value]=pair_of(line);
            if (key=="namespace") f.ns=lower(value);
            if (key=="condition") {
                f.enabled=Compiler::include_condition(value);
                if (!f.enabled.value_or(false)) break;
            }
        }
    }
    return f;
}

// Compile into a temporary symbol table before replacing any legacy
// entry. This pass never runs constants, shaders or file-backed resources.
string Compiler::check_native(const fs::path &base,const std::vector<fs::path> &paths,MaterialFeatures features,
                              const JoinedEntries &joined) {
    Program candidate;
    Compiler check(candidate);
    check.root=base;
    for (const auto &path:paths) {
        try {
            auto file=read_file(path,base,joined);
            if (!file.enabled) return "invalid include condition in "+utf(path.filename());
            if (!*file.enabled) continue;
            if (file.sections.empty()) return "empty "+utf(path.filename());
            check.load_file(file);
            if (candidate.stats.features.glow && !features.glow) return "missing glow capability";
            if (candidate.stats.features.cutout && !features.cutout) return "missing cutout capability";
            if (candidate.stats.features.translucentDraws && !features.translucentDraws)
                return "missing translucent-draws capability";
            if (candidate.stats.features.rain && !features.rain) return "missing rain capability";
            if (candidate.stats.features.state && !features.state) return "missing material-state capability";
            if (candidate.stats.features.active && !features.active) return "missing active-material capability";
            if (candidate.stats.features.discard && !features.discard) return "missing discard capability";
            if (candidate.stats.features.skeleton && !features.skeleton) return "missing skeleton capability";
            if (candidate.stats.features.identity && !features.identity) return "missing spatial-identity capability";
            if (candidate.stats.features.identityConfig && !features.identityConfig) return "missing identity-config capability";
            if (candidate.stats.features.identityOnly && !features.identityOnly) return "missing identity-only capability";
            if (candidate.stats.features.identityComponents && !features.identityComponents) return "missing identity-components capability";
            if (candidate.stats.features.wideIdentity && !features.wideIdentity) return "missing wide-identity capability";
            if (candidate.stats.features.identityQuery && !features.identityQuery) return "missing identity-query capability";
            if (candidate.stats.features.identityConfirmed && !features.identityConfirmed) return "missing identity-confirmed capability";
            if (candidate.stats.features.weightedBones && !features.weightedBones) return "missing weighted-bones capability";
            if (candidate.stats.features.poseStatus && !features.poseStatus) return "missing pose-status capability";
            if (candidate.stats.features.poseDependencies && !features.poseDependencies) return "missing pose-dependencies capability";
            if (candidate.stats.features.posePass && !features.posePass) return "missing pose-pass capability";
            if (candidate.stats.features.bindCorrection && !features.bindCorrection) return "missing bind-correction capability";
            if (candidate.stats.features.shape && !features.shape) return "missing shape-keys capability";
            if (candidate.stats.features.sparseShape && !features.sparseShape) return "missing sparse-shape-keys capability";
            if (candidate.stats.features.quantizedShape && !features.quantizedShape) return "missing quantized-shape-keys capability";
            if (candidate.stats.features.proportions && !features.proportions) return "missing proportions capability";
            if (candidate.stats.features.proportionControls && !features.proportionControls)
                return "missing proportion-controls capability";
            if (candidate.stats.features.menu && !features.menu) return "missing menu capability";
            if (candidate.stats.features.menuActions && !features.menuActions) return "missing menu-actions capability";
            if (candidate.stats.features.menuInput && !features.menuInput) return "missing menu-input capability";
            if (candidate.stats.features.menuState && !features.menuState) return "missing menu-state capability";
            if (candidate.stats.features.menuPalette && !features.menuPalette) return "missing menu-palette capability";
            if (candidate.stats.features.menuVisuals && !features.menuVisuals) return "missing menu-visuals capability";
            if (candidate.stats.features.screenOpener && !features.screenOpener) return "missing screen-opener capability";
            if (candidate.stats.features.cameraFade && !features.cameraFade) return "missing camera-fade capability";
            if (candidate.stats.features.followScale && !features.followScale) return "missing follow-scale capability";
            if (candidate.stats.features.animation && !features.animation) return "missing animation capability";
            if (candidate.stats.invalid) return "unsupported commands in "+utf(path.filename());
        } catch (const Fault &e) { return utf(path.filename())+": "+e.what; }
    }
    try {check.check_skeletons();} catch (const Fault &e) {return e.what;}
    check.link_phases();
    try {check.check_menu_commands();} catch (const Fault &e) {return e.what;}
    for (const auto &shape:candidate.shapes) {
        if (!candidate.declarations.contains(shape.base)) return "missing shape base";
        for (const auto &key:shape.keys) {
            if (!candidate.declarations.contains(key.source)) return "missing shape target";
            if (key.indices && !candidate.declarations.contains(key.indices)) return "missing shape index map";
        }
    }
    return {};
}

// A source that flows from a game SRV through named aliases to a compute
// input can outlive its staging buffer. A copy_desc destination supplies
// an extent hint for retaining uploads. It never selects the source image.
void Compiler::find_compute_inputs() {
    std::unordered_set<Id> compute,game;
    std::unordered_map<Id,std::vector<Id>> aliases;
    std::vector<Id> queue;
    for (auto &t:program.transfers) {
        if (t.description || !t.from.name) continue;
        auto &dst=program.symbols[t.to.name].name;
        auto &src=program.symbols[t.from.name].name;
        if (dst.starts_with("cs-t")) compute.insert(t.from.name);
        if (!dst.starts_with("resource") && !dst.starts_with("pool")) continue;
        if (src.starts_with("ps-t") || src.starts_with("vs-t") || src=="this") {
            if (game.insert(t.to.name).second) queue.push_back(t.to.name);
        } else if (src.starts_with("resource") || src.starts_with("pool")) {
            aliases[t.from.name].push_back(t.to.name);
        }
    }
    for (size_t i=0;i<queue.size();++i) {
        auto it=aliases.find(queue[i]);
        if (it==aliases.end()) continue;
        for (auto id:it->second) if (game.insert(id).second) queue.push_back(id);
    }
    auto literal=[&](Id id) {
        auto &e=program.exprs[id];
        return e.op==Code::Num && e.value>=1 && e.value<=16384?u32(e.value):0u;
    };
    for (const auto &t:program.transfers) {
        if (!t.description || !game.contains(t.from.name) || !compute.contains(t.from.name)) continue;
        auto it=program.declarations.find(t.to.name);
        if (it==program.declarations.end() || !it->second.image) continue;
        const auto width=literal(it->second.width),height=literal(it->second.height);
        if (width && height) program.computeExtents.insert((uint64_t(width)<<32)|height);
    }
}

// Explicit, private colour writers are distinct from saved game views,
// copy_desc targets and the native depth-copy compositor.
static size_t private_passes(const Program &p) {
    if (p.triggers.empty() && p.shaderOverrides.empty() && p.pipelinePredicates.empty()) return 0;
    size_t count=0;
    for (const auto &[_,list]:p.lists) {
        const auto &g=list.graphics;
        if (!g || g->unsupported || g->vertex.empty() || g->pixel.empty() ||
            g->target.route!=TargetRoute::Resource || g->target.references!=1 || !g->target.viewport ||
            g->target.depth || g->target.secondaryMask) continue;
        for (const auto &i:list.code) {
            if (i.op!=Op::Bind) continue;
            const auto &t=p.transfers[i.a];
            if (p.symbols[t.to.name].name!="o0") continue;
            auto it=p.declarations.find(t.from.name);
            if (it==p.declarations.end()) continue;
            if (it->second.private_color()) ++count;
            break;
        }
    }
    // A clear can be the only writer of a colour image.
    if (!count) for (const auto &command:p.clears) {
        if (command.window) continue;
        auto it=p.declarations.find(command.dest.name);
        if (it!=p.declarations.end() && it->second.private_color()) return 1;
    }
    return count;
}

// A $ variable gets a value only from a declaration or assignment (Set,
// Store), a key or preset step, a native menu field or state output, a
// palette field, a follow result, an actor route or identity result, or a
// legacy UID flag. Saved values only apply to declared persistent variables.
void Compiler::check_reads() {
    std::vector<bool> provided(program.symbols.size());
    auto give=[&](Id id){if (id<provided.size()) provided[id]=true;};
    for (const auto &[_,list]:program.lists)
        for (const auto &i:list.code) if (i.op==Op::Set || i.op==Op::Store) give(i.a);
    auto steps=[&](const Key &key){for (const auto &step:key.steps) for (const auto &[id,_]:step.values) give(id);};
    for (const auto &key:program.keys) steps(key);
    for (const auto &[_,preset]:program.presets) steps(preset.action);
    for (const auto &menu:program.menus) {
        for (auto id:menu.variables) give(id);
        for (auto id:menu.outputs) give(id);
    }
    for (const auto &clock:program.animationClocks) {
        give(clock.seconds);give(clock.frame);give(clock.active);
    }
    for (const auto &[_,palette]:program.palettes) for (auto id:palette.ids) give(id);
    for (const auto &op:program.follows) give(op.moved);
    for (const auto &q:program.identityQueries) {
        give(q.slot);
        if (q.callback) give(q.record);
    }
    for (const auto &[id,_]:program.legacyUidFlags) give(id);
    program.unprovided.clear();
    for (const auto &[id,site]:program.reads) {
        if (provided[id]) continue;
        auto [file,line]=site;
        UnprovidedRead read{program.symbols[id].name,{},line};
        if (file<program.sources.size()) {
            const auto &source=program.sources[file];
            read.file=source.path;
            for (const auto &[start,part]:source.parts) if (line>=start) {read.file=part;read.line=line-start+1;}
        }
        program.unprovided.push_back(std::move(read));
    }
    std::sort(program.unprovided.begin(),program.unprovided.end(),[](const auto &a,const auto &b) {
        return std::tie(a.file,a.line,a.name)<std::tie(b.file,b.line,b.name);
    });
    program.stats.unprovided=program.unprovided.size();
}

// Only specialize after resolving pass IDs and projecting the post lists.
// Keep variable IDs live so writes and per-expression proportion defaults
// are visible without classifying each operand by name on every read.
static void specialize_reads(Program &p) {
    for (auto &e:p.exprs) if (e.op==Code::Value) {
        const auto &s=p.symbols[e.a];
        if (!s.passId && (s.name.starts_with('$') || s.name.starts_with('#'))) e.op=Code::Scalar;
    }
    // Unrolled instance loops test "instance_count > N" before each body.
    // Follow only false edges to equal or larger literal thresholds. Keep
    // every true path and independent entry point intact.
    for (auto &[_,list]:p.lists) {
        auto &code=list.code;
        for (size_t pc=code.size();pc>0;) {
            auto &i=code[--pc];
            if (i.op!=Op::Branch || i.c || i.b<=pc) continue;
            const auto &e=p.exprs[i.a];
            if (e.op!=Code::Gt || p.exprs[e.b].op!=Code::Num) continue;
            const auto &lhs=p.exprs[e.a];
            if (lhs.op!=Code::Value || p.symbols[lhs.a].name!="instance_count") continue;
            i.op=Op::BranchInstances;
            i.a=e.b;
            if (i.b>=code.size()) continue;
            const auto &next=code[i.b];
            if (next.op==Op::BranchInstances && p.exprs[next.a].value>=p.exprs[i.a].value) {
                i.b=next.b;
                i.c=next.c+1;
            }
        }
    }
}

void Compiler::load(const fs::path &mods,std::stop_token stop) {
    root=fs::absolute(mods).parent_path();
    RecursiveIncludes search(fs::absolute(mods));
    modsFolder=lower(utf(fs::absolute(mods).filename()));
    search.walk([&](const File &file) {
        const auto first=program.keys.size();
        load_file(file);
        // Leave the compiled actions and their control indices intact.
        // Releasing both bindings also frees conflicting runtime shortcuts.
        if (first==program.keys.size() || !search.entries.menu_only(file.dir)) return;
        for (auto i=first;i<program.keys.size();++i) {
            program.keys[i].forward.chords.clear();
            program.keys[i].back.chords.clear();
        }
    },stop);
    if (stop.stop_requested()) return;
    // Legacy material callbacks must be scoped by their own file first.
    program.stats.nativeTranslucency|=program.stats.features.translucentDraws;
    program.userConfig=std::move(search.userConfig);
    auto &entries=search.entries;
    program.stats.fallbackPacks=entries.warnings.size();
    for (auto &warning:entries.warnings) ++program.failures["native fallback "+warning];
    for (auto &file:search.invalidConditions) ++program.failures["invalid include condition in "+file];
    link_phases();
    find_compute_inputs();
    find_iterations();
    check_reads();
    specialize_reads(program);
    if (program.bufferCommands) {
        program.stats.shaderPredicates+=indexChecks.size();
        for (auto &rule:indexChecks) program.predicates.push_back(std::move(rule));
    }
    std::stable_sort(program.predicates.begin(),program.predicates.end(),
        [](const auto &a,const auto &b){return a.name<b.name;});
    program.pipelinePredicates.clear();
    for (const auto &p:program.predicates) {
        if (p.materialScope || p.single || p.fade || p.compositePoint) continue;
        if (p.commands.before || p.commands.after) program.pipelinePredicates.push_back(p);
    }
    program.stats.privatePasses=private_passes(program);
    std::stable_sort(program.bufferRules.begin(),program.bufferRules.end(),
        [](const auto &a,const auto &b){return a.priority<b.priority;});
    for (auto &[hash,v]:program.triggers)
        std::stable_sort(v.begin(),v.end(),[](auto &a,auto &b){return a.priority<b.priority;});
    program.imageCommands.clear();
    if (auto it=program.triggers.find(0);it!=program.triggers.end())
        for (const auto &t:it->second)
            if (t.post || !program.lists.at(t.command).code.empty()) program.imageCommands.push_back(t);
}
} // namespace ef::script
