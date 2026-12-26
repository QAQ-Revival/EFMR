#include "compiler/compiler.h"
#include "vm/machine.h"
#include <algorithm>
#include <cmath>
#include <map>

namespace ef::script {
namespace {
string filename(const File &file) {
    return file.path.substr(file.path.find_last_of("\\/")+1);
}
void publish(Program &program,size_t index) {
    const auto &a=program.animations[index];
    const auto &clock=program.animationClocks[index];
    auto write=[&](Id id,float value) {
        if (id && !program.symbols[id].persist) program.symbols[id].val=value;
    };
    write(clock.seconds,float(a.seconds));
    write(clock.frame,float(std::floor(a.frame)));
    write(clock.active,a.active?1.f:0.f);
}
}

void Compiler::load_animation(const File &file,const Section &section) {
    Animation row{file.ns,file.path};
    Program::AnimationClock clock;
    std::unordered_set<string> keys;
    for (const auto &line:section.lines) {
        const auto [key,value]=pair_of(line);
        if (value.empty() || !keys.insert(key).second) throw Fault{"missing or duplicate animation setting"};
        if (key=="name") row.name=value;
        else if (key=="group") row.group=lower(value);
        else {
            if (value.size()<2 || value[0]!='$' || value.find_first_of("\\ \t!+-*/%<>|&^=,()[]~")!=string::npos)
                throw Fault{"expected local animation variable"};
            auto id=resolve(lower(value));
            if (key=="time") clock.seconds=id;
            else if (key=="frame") clock.frame=id;
            else if (key=="active") clock.active=id;
            else throw Fault{"unknown animation setting"};
        }
    }
    if (!clock.seconds && !clock.frame) throw Fault{"animation requires time or frame"};
    if (!row.group.empty() && !clock.active) throw Fault{"animation group requires active"};
    if (row.name.empty()) row.name=section.name.substr(SV("nativeanimation").size());
    if (row.name.empty()) row.name=filename(file);
    for (const auto &other:program.animations) {
        if (other.source==row.source && other.name==row.name) throw Fault{"duplicate animation name"};
        if (!row.group.empty() && row.group==other.group) row.active=false;
    }
    program.stats.features.animation=true;
    program.animations.push_back(std::move(row));
    program.animationClocks.push_back(clock);
    publish(program,program.animations.size()-1);
}

// Only bind scalar reads from this Mod's expressions. A separate symbol for
// each source keeps framework time, key delays and the other scripts live.
void Compiler::script_clock(const File &file,size_t firstExpression) {
    Program::AnimationClock clock;
    for (size_t i=firstExpression;i<program.exprs.size();++i) {
        auto &e=program.exprs[i];
        if (e.op!=Code::Value) continue;
        const auto &name=program.symbols[e.a].name;
        if (name!="time" && name!="frame_number") continue;
        auto &id=name=="time"?clock.seconds:clock.frame;
        if (!id) {
            id=Id(program.symbols.size());
            program.symbols.push_back("#animation."+name);
        }
        e.a=id;
    }
    if (!clock.seconds && !clock.frame) return;
    clock.original=true;
    auto &row=program.animations.emplace_back(Animation{file.ns,file.path,filename(file)});
    row.frame=1; // Machine::frameNo before the first present.
    program.animationClocks.push_back(clock);
    publish(program,program.animations.size()-1);
}

void Machine::update_animations() {
    for (size_t i=0;i<program.animations.size();++i) {
        auto &a=program.animations[i];
        auto &clock=program.animationClocks[i];
        if (clock.original) {
            a.seconds=frame.time;
            a.frame=frameNo;
        } else if (a.active && !a.paused && clock.previous) {
            a.seconds+=std::max(0.0,double(frame.time)-*clock.previous)*a.speed;
            a.frame+=a.speed;
        }
        clock.previous=frame.time;
        publish(program,i);
    }
}

void Machine::inherit_animations(const Machine &previous) {
    const auto &old=previous.program;
    if (program.animations.empty() || old.animations.empty()) return;
    // Load order can change while the new scripts are being prepared.
    std::map<std::pair<SV,SV>,size_t> byName;
    for (size_t i=0;i<old.animations.size();++i) {
        const auto &a=old.animations[i];
        byName.emplace(std::pair<SV,SV>{a.source,a.name},i);
    }
    std::map<SV,size_t> selected;
    for (size_t i=0;i<program.animations.size();++i) {
        auto &a=program.animations[i];
        auto found=byName.find({a.source,a.name});
        if (found==byName.end()) continue;
        const auto j=found->second;
        const auto &prior=old.animations[j];
        if (prior.group!=a.group || old.animationClocks[j].original) continue;
        a.paused=prior.paused;
        a.speed=prior.speed;
        a.seconds=prior.seconds;
        a.frame=prior.frame;
        program.animationClocks[i].original=false;
        if (prior.active && !a.group.empty()) selected[a.group]=i;
    }
    for (size_t i=0;i<program.animations.size();++i) {
        auto &a=program.animations[i];
        if (auto it=selected.find(a.group);it!=selected.end()) a.active=it->second==i;
        publish(program,i);
    }
}
} // namespace ef::script

namespace ef {
std::span<const Animation> Scripts::animations() const {return impl->program.animations;}

bool Scripts::play_animation(u32 index) {
    auto &p=impl->program;
    if (index>=p.animations.size()) return false;
    auto &a=p.animations[index];
    if (!a.active) {
        for (size_t i=0;i<p.animations.size();++i) {
            auto &other=p.animations[i];
            if (!other.active || other.group!=a.group) continue;
            other.active=false;
            script::publish(p,i);
        }
        a.active=true;
        script::publish(p,index);
    }
    a.paused=false;
    return true;
}

bool Scripts::pause_animation(u32 index,bool paused) {
    auto &p=impl->program;
    if (index>=p.animations.size() || !p.animations[index].active) return false;
    p.animations[index].paused=paused;
    if (paused) p.animationClocks[index].original=false;
    return true;
}

bool Scripts::speed_animation(u32 index,float speed) {
    auto &p=impl->program;
    if (index>=p.animations.size() || !(speed>=.1f && speed<=4.f)) return false;
    p.animations[index].speed=speed;
    if (speed!=1) p.animationClocks[index].original=false;
    return true;
}
} // namespace ef
