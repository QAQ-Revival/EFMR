#include "machine.h"
#include "script/redirect.h"
#include <algorithm>

namespace ef::script {
// If a single, newly allocated image cannot be populated because
// its game source disappeared, keep the geometry and the original
// material. Do not commit a script's "already processed" marker.
bool Machine::omit_unavailable_texture() {
    if (!out || imageCopies.empty()) return false;
    const Data *output=nullptr;
    for (auto &v:cs.uav) if (v.data) {
        if (output && output!=v.data.get()) return false;
        output=v.data.get();
    }
    for (auto &copy:imageCopies) {
        if (copy.target.get()!=output || copy.missing || copy.source->gamePixels(nullptr)) continue;
        if (std::none_of(cs.inputs.begin(),cs.inputs.end(),[&](const auto &v){return v.data==copy.source;})) continue;
        copy.missing=true;
        out->missingTexture=true;
        ++program.stats.missingTextures;
        return true;
    }
    return false;
}

void Machine::remember_value(Id id) {
    auto &s=program.symbols[id];
    if ((!out && !menuTransaction) || s.savedValue) return;
    savedValues.push_back({id,s.alias,s.val,s.persist && changedValues.contains(id)});
    s.savedValue=true;
}

void Machine::finish_values(bool failed) {
    for (const auto &previous:savedValues) {
        auto &s=program.symbols[previous.id];
        s.savedValue=false;
        if (failed) {
            s.val=previous.value;
            s.alias=previous.alias;
            if (s.persist && !previous.dirty) changedValues.erase(previous.id);
        }
    }
    savedValues.clear();
}

void Machine::finish_draw(bool failed) {
    routes.clear();
    collectingRoutes=false;
    routedInstance.reset();
    queriedInstance.reset();
    finish_values(failed);
    if (!savedElements.empty()) finish_ranges(failed);
    for (auto &previous:savedBindings) {
        auto &s=*previous.symbol;
        s.savedBinding=false;
        if (failed) {
            s.resource=std::move(previous.view);
            s.assigned=previous.assigned;
        }
    }
    if (failed) {
        if (paramsSaved) cs.params=savedParams;
        cs.inputs={};cs.uav={};cs.cb={};
        slots.clear();targets={};snapshots.clear();
        computeTouched=false;
        checkedTexture={};material=nullptr;
    }
    paramsSaved=false;
    imageCopies.clear();
    native.reset();
    palette={};
    poseConfig={};
    poseSource={};
    poseMatrices={};
    rollingDraws.clear();
    pose={};
    poseSlot.reset();
    poseLayout=none;
    materialStack.clear();
    savedBindings.clear();
    input=nullptr;out=nullptr;
}

void Machine::capture(Packet &packet) {
    if (!input->normalChecks.empty() && !out->nativeOnly && smooth_normal_enabled())
        packet.smoothNormal=true;
    if (drawing && drawing->graphics) {
        if (drawing->graphics->unsupported) throw Fault{"unsupported graphics stage"};
        packet.graphics=drawing->graphics->redirected?active_graphics(*drawing->graphics,packet.slots):drawing->graphics;
    }
    if (packet.graphics) {
        if (auto &ids=packet.graphics->blendExpressions;ids) {
            // The VM can update a variable before the next draw in this batch.
            auto &color=packet.blendConstants.emplace();
            for (unsigned i=0;i<color.size();++i) {
                color[i]=eval((*ids)[i]);
                if (!(color[i]>=0.f && color[i]<=1.f)) throw Fault{"invalid blend factor"};
            }
        } else {
            packet.params=std::make_shared<std::array<float,1024>>(cs.params);
            if (!packet.graphics->vertex_only()) return;
        }
        // A state-only operation still needs the current pixel resources.
        if (!packet.blendConstants && (!native || !native->applied)) return;
    }
    if (native && native->applied) {
        native->capture(*input,packet,options);
        // An explicit value wins, then a legacy rule or switch, then the preference.
        packet.noFade=native->noFade.value_or(input->fade?cs.params[input->fade->parameter]!=0:
            material && material->fadeSwitch?read(material->fadeSwitch)!=0:options.noFade && input->fadeFamily);
        return;
    }
    if (out->nativeOnly) return;
    capture_legacy(packet);
}
static bool changed_bindings(const Slots &slots) {
    const auto changed=[](const auto &registers,DrawSlots::Stage stage) {
        bool result=false;
        registers.each([&](u32 i,const View &v){result|=DrawSlots::changed(v,stage,i);});
        return result;
    };
    if (slots.ib.data && (slots.ib.original!=16 || slots.ib.offset)) return true;
    bool vertex=false;
    slots.vb.each([&](u32 i,const View &v){vertex|=v.data && (v.original!=int(i) || v.offset);});
    if (vertex) return true;
    return changed(slots.vsCB,DrawSlots::VertexConstants) || changed(slots.psCB,DrawSlots::PixelConstants)
        || changed(slots.vs,DrawSlots::VertexViews) || changed(slots.ps,DrawSlots::PixelViews);
}

Output Machine::execute(const Input &draw) {
    Output result;
    const auto it=program.triggers.find(draw.hash);
    std::span<const Trigger> triggers;
    if (draw.hash && it!=program.triggers.end()) triggers=it->second;
    const auto overrides=draw.overrides?std::span<const ShaderCommands>(draw.overrides->commands):
                                        std::span<const ShaderCommands>{};
    if (draw.redirectAfterCopy) {
        if (!draw.redirect || !program.stats.opaqueTranslucency || !program.translucency.composite ||
            !draw.resolve || draw.vertices!=3 || draw.count || draw.first || draw.base || draw.start || draw.instances!=1 ||
            draw.outputs!=1 || draw.depth) return result;
    } else if (triggers.empty() && overrides.empty() && draw.shaderCommands.empty()) return result;
    RedirectBatch::Scope redirects(draw.redirect);
    if (!redirects.owns(draw.redirect)) return result;
    // Clear the registers materialized by the last draw. Avoid building
    // temporary arrays of empty views for every unused shader slot.
    auto unbind=[](auto &range) {
        for (auto &v:range) if (v.data || v.original!=-1) v={};
    };
    slots.clear();
    unbind(targets);
    snapshots.clear();
    if (computeTouched) {
        unbind(cs.inputs);unbind(cs.uav);unbind(cs.cb);
        computeTouched=false;
    }
    // A mapped buffer can change between two calls even in one frame.
    instance.source.reset();
    input=&draw;
    auto enabled=program.names.find("$\\efmiv1\\enable_mods");
    if (enabled!=program.names.end() && !program.symbols[enabled->second].val) { input=nullptr; return result; }
    checkedTexture={};
    out=&result;
    struct DrawScope {
        Machine &vm;
        size_t events=vm.presetEvents.size();
        bool failed=true;
        ~DrawScope(){
            if (failed) vm.presetEvents.resize(events);
            vm.finish_draw(failed);
        }
    } scope{*this};
    budget=500000;
    if (!draw.redirectAfterCopy) {
        if (draw.number) serial=draw.number; else ++serial;
    }
    try {
        material=nullptr;
        if (draw.redirectAfterCopy) {
            // Run just the deferred post list. No hash lookup, ordinary
            // shader callbacks or second draw of the depth-copy triangle.
            const auto post=program.translucency.composite;
            if (target(post)!=post) throw KeepOriginal{};
            run(post);
            if (aborted || result.skip || !result.draws.empty() || !materialStack.empty() ||
                !redirects.pending() || !redirects.finish(draw,result,frameNo)) throw KeepOriginal{};
            result.matched=true;
            scope.failed=false;
            return result;
        }
        // The same shader can serve native and legacy characters. Keep the
        // legacy material callbacks only for draws with a legacy participant.
        const bool scaled=follow_active();
        result.nativeOnly=program.stats.nativeEntries && !triggers.empty() && std::none_of(triggers.begin(),triggers.end(),
            [&](const Trigger &t){return !t.native && t.accepts(draw.arguments(),scaled);});
        result.matched=!overrides.empty() || !draw.shaderCommands.empty();
        for (auto hook:overrides) if (scaled || !hook.scaled) run(hook.before);
        for (auto hook:draw.shaderCommands) if (hook.before) run(hook.before);
        if (!draw.single) for (const auto &rule:program.materials) if (draw.pixelFilter==rule.filter) {
            material=&rule;
            if (!result.nativeOnly) run(rule.before);
            break;
        }
        collectingRoutes=true;
        for (const auto &t:triggers) {
            if (!t.accepts(draw.arguments(),scaled)) continue;
            result.matched=true;
            ++program.stats.matches;
            run(t.command);
        }
        collectingRoutes=false;
        if (!routes.empty()) resolve_routes();
        if (result.matched && result.draws.empty() && !result.skip &&
            (!redirects.pending() || draw.redirect->privateOnly)) {
            // Height and material helpers may replace a binding and rely on
            // the caller's original draw. Capture it before post restores.
            if (changed_bindings(slots) || (native && native->bind(draw,nullptr,options)) ||
                (!result.nativeOnly && smooth_normal_enabled())) {
                emit({Op::Caller});
                result.skip=true;
            }
        }
        for (const auto &t:triggers) if (t.post && t.accepts(draw.arguments(),scaled)) run(t.post);
        if (material && !result.nativeOnly) run(material->after);
        for (auto hook:draw.shaderCommands) if (hook.after) run(hook.after);
        for (auto hook:overrides) if (hook.after && (scaled || !hook.scaled)) run(hook.after);
        if (!materialStack.empty()) throw Fault{"unpaired material save"};
        if (draw.sharedPoseConfigs && !rollingDraws.bind(result,draw.sharedPoseConfigs)) throw KeepOriginal{};
        if ((aborted && redirects.pending()) || !redirects.finish(draw,result,frameNo)) throw KeepOriginal{};
    } catch (const KeepOriginal &) {
        result.poses.reset();
        // Keep the identity observations across frames. Roll back all
        // ordinary script changes and discard the entire partial batch.
        result.draws.clear();
        result.skip=false;
        return result;
    } catch (const Fault &e) {
        result.poses.reset();
        record_fault(e.what);
        result.draws.clear();
        result.skip=false;
    }
    scope.failed=result.failed || result.missingTexture;
    if (!scope.failed && result.matched) hiddenUidThisFrame|=draw.uidControlled&draw.uidHidden;
    return result;
}
} // namespace ef::script
