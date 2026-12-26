#include "machine.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace ef::script {
namespace {
bool changed(KeyButton &button,Machine &vm,const Key &key,bool live) {
    const auto &frame=vm.frame;
    const bool now=live && frame.focused && frame.pressed &&
        std::any_of(button.chords.begin(),button.chords.end(),[&](const string &chord){return vm.sample_chord(chord);});
    if (now!=button.sampled || frame.time<button.since) {
        button.sampled=now;
        button.since=frame.time;
    }
    if (button.pressed==now) return false;
    const auto ms=now?key.delay:key.releaseDelay;
    if (ms && frame.focused && frame.time<button.since+float(ms)*0.001f) return false;
    button.pressed=now;
    return true;
}
}

float Machine::key_target(Id id) {
    auto it=transitions.find(id);
    return it==transitions.end()?read(id):it->second.to;
}

void Machine::release_key(Key &key) {
    if (!key.on || key.current<0) return;
    key.on=false;
    const auto &step=key.steps[key.current];
    if (key.restores()) {
        for (auto [id,_]:step.values) {
            auto it=overrides.find(id);
            if (it==overrides.end()) continue;
            auto &stack=it->second;
            auto saved=std::find_if(stack.begin(),stack.end(),[&](auto &value){return value.owner==&key;});
            if (saved==stack.end()) continue;
            // Releasing the lower of two held overrides must not overwrite
            // the still-active one, or lose the value to restore later.
            if (std::next(saved)!=stack.end()) std::next(saved)->previous=saved->previous;
            else transitions[id]={read(id),saved->previous,frame.time,step.release};
            stack.erase(saved);
            if (stack.empty()) overrides.erase(it);
        }
        if (step.down) {
            auto after=program.lists.at(step.down).post;
            if (after) run(after);
        }
    }
    if (step.up) run(step.up);
}

void Machine::press_key(Key &key,bool back) {
    int next=0;
    if (key.type==Key::Cycle) {
        const auto size=int(key.steps.size());
        auto matches=[&](int i) {
            const auto &values=key.steps[i].values;
            return !values.empty() && std::all_of(values.begin(),values.end(),[&](auto &pair) {
                return key_target(pair.first)==eval(pair.second);
            });
        };
        int current=key.current;
        if (key.smart && (current<0 || !matches(current))) {
            for (int i=0;i<size;++i) if (matches(i)) {current=i;break;}
        }
        next=current<0?(back?size-1:0):current+(back?-1:1);
        if (next<0 || next>=size) {
            if (!key.wrap) return;
            next=back?size-1:0;
        }
    }
    auto &step=key.steps[next];
    if (step.condition && !eval(step.condition)) return;
    if (key.type!=Key::Triggered) ++program.stats.keyActivations;
    if (key.type==Key::Toggle && key.on) {
        release_key(key);
        return;
    }
    const bool held=key.restores();
    std::vector<std::pair<Id,float>> targets;
    targets.reserve(step.values.size());
    for (auto [id,expr]:step.values) targets.emplace_back(id,eval(expr));
    key.current=next;
    key.on=true;
    for (auto [id,value]:targets) {
        if (held) overrides[id].push_back({&key,key_target(id)});
        transitions[id]={read(id),value,frame.time,step.press};
    }
    // The activation callback sees values before the transition. Cycle and
    // activate callbacks finish after the first update, even for zero duration.
    if (step.down) {
        run(step.down);
        auto after=program.lists.at(step.down).post;
        if (after && !held) keyPosts.push_back(after);
    }
}

void Machine::update_presets() {
    for (auto event:presetEvents) {
        auto &preset=program.presets.at(event->a);
        if (event->b) preset.excluded=true;
        else if (preset.sources.size()<preset.required) preset.sources.insert(event);
    }
    presetEvents.clear();
    for (auto &[_,preset]:program.presets) {
        const bool active=!preset.excluded && preset.sources.size()>=preset.required;
        preset.sources.clear();
        preset.excluded=false;
        if (active==preset.action.on) continue;
        budget=500000;
        try {
            if (active) press_key(preset.action,false);
            else release_key(preset.action);
        } catch (const Fault &e) {record_fault(e.what);}
    }
}

// A control action presses as a short tap. Cycle and activate keys release
// on the next frame, so their release callbacks run as after a real press.
void Machine::control_keys() {
    for (auto index:std::exchange(controlReleases,{})) {
        auto &key=program.keys[index];
        if (key.forward.pressed || key.back.pressed) continue;
        budget=500000;
        try {release_key(key);} catch (const Fault &e) {record_fault(e.what);}
    }
    for (auto &action:frame.actions) {
        if (action.kind!=ControlAction::Key || action.outcome!=ControlAction::Pending) continue;
        if (action.target>=program.keys.size()) {action.outcome=ControlAction::NotFound;continue;}
        auto &key=program.keys[action.target];
        if (key.type==Key::Hold || (action.alternate && key.type!=Key::Cycle)) {
            action.outcome=ControlAction::Unsupported;
            continue;
        }
        const auto before=program.stats.keyActivations;
        budget=500000;
        try {press_key(key,action.alternate);}
        catch (const Fault &e) {
            record_fault(e.what);
            action.outcome=ControlAction::Failed;
            continue;
        }
        // A false condition or the end of a cycle without wrap does nothing.
        if (program.stats.keyActivations==before) {action.outcome=ControlAction::Unavailable;continue;}
        action.outcome=ControlAction::Applied;
        if (key.type!=Key::Toggle) controlReleases.push_back(action.target);
    }
}

void Machine::update_keys() {
    for (auto &[_,sample]:chordSamples) sample.reset();
    if (!program.presets.empty()) update_presets();
    // Only menus and control actions drive script keys in menu-only mode.
    const bool live=!options.menuOnly;
    for (auto &key:program.keys) {
        const bool forward=changed(key.forward,*this,key,live);
        const bool back=key.type==Key::Cycle && changed(key.back,*this,key,live);
        if (!forward && !back) continue;
        budget=500000;
        try {
            if (forward && key.forward.pressed) press_key(key,false);
            else if (back && key.back.pressed) press_key(key,true);
            else if (key.type!=Key::Toggle && !key.forward.pressed && !key.back.pressed) release_key(key);
        } catch (const Fault &e) {record_fault(e.what);}
    }
    if (!controlReleases.empty() || !frame.actions.empty()) control_keys();
    for (auto it=transitions.begin();it!=transitions.end();) {
        const auto &t=it->second;
        const float amount=t.timing.ms?std::max(0.f,frame.time-t.start)*1000.f/t.timing.ms:1.f;
        if (amount>=1 || frame.time<t.start) {
            set(it->first,t.to);
            it=transitions.erase(it);
        } else {
            const float mix=t.timing.cosine?(1-std::cos(amount*std::numbers::pi_v<float>))*0.5f:amount;
            set(it->first,std::lerp(t.from,t.to,mix));
            ++it;
        }
    }
    for (auto post:keyPosts) {
        budget=500000;
        try {run(post);} catch (const Fault &e) {record_fault(e.what);}
    }
    keyPosts.clear();
}
} // namespace ef::script
