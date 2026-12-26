#include "machine.h"
#include "control/protocol.h"
#include "game/camera_settings.h"
#include <algorithm>
#include <cmath>
#include <variant>

namespace ef {
namespace {
constexpr std::array<std::string_view,5> types{"activate","hold","toggle","cycle","triggered"};

bool listed(const menu::Control &c) {
    return c.slider || (!c.pad && (c.primary!=menu::none || c.secondary!=menu::none));
}

// Mandatory JSON fields give a lower bound even before escaping and
// formatting numbers. Count shared symbol names at each use so a repeated
// long name cannot induce a large number of copies on the frame thread.
constexpr size_t minControlBytes=90;
size_t minimum_bytes(const script::Program &p,const script::NativeMenu &panel,const menu::Control &c) {
    size_t bytes=minControlBytes;
    auto name=[&](menu::Id field){return p.symbols[panel.variables.at(field)].name.size();};
    if (c.image!=menu::none) bytes+=p.symbols[c.image].name.size();
    if (c.slider) return bytes+name(c.slider->field);
    const auto &actions=panel.controller.definition().actions;
    for (auto index:{c.primary,c.secondary}) if (index<actions.size()) {
        bytes+=40; // action object instead of null
        for (const auto &write:actions[index].fields) {
            bytes+=32+name(write.field);
            if (bytes>control::MaxReply) return bytes;
        }
    }
    return bytes;
}

// Namespaces may be written by the author. Keep absolute paths and
// references outside the runtime out of both scope and the file table.
std::string_view relative_name(std::string_view name) {
    if (name.empty() || name.starts_with('/') || name.starts_with('\\') || name.find(':')!=name.npos) return {};
    for (auto rest=name;!rest.empty();) {
        const auto end=rest.find_first_of("/\\");
        if (rest.substr(0,end)=="..") return {};
        if (end==rest.npos) break;
        rest.remove_prefix(end+1);
    }
    return name;
}
}

std::span<const std::string_view> Scripts::loaded_files() const {
    auto &cache=impl->loadedFiles;
    if (!cache) {
        const auto &sources=impl->program.sources;
        std::vector<std::string_view> paths;
        paths.reserve(sources.size());
        auto add=[&](std::string_view path) {
            if (!relative_name(path).empty()) paths.push_back(path);
        };
        for (const auto &source:sources) {
            add(source.path);
            for (const auto &[line,part]:source.parts) add(part);
        }
        cache=std::move(paths);
    }
    return *cache;
}

void Scripts::hotkeys(control::Hotkeys &out,const control::RuntimeKeys &runtime) const {
    const auto &vm=*impl;
    const auto &p=vm.program;
    const auto &o=vm.options;
    out={};
    out.menuOnly=o.menuOnly;
    out.menu=o.menu;
    out.outline=o.outline;
    out.hunting=runtime.hunting;
    std::unordered_map<std::string_view,u32> files;
    auto file=[&](script::SectionSource site) -> std::optional<u32> {
        const auto &source=p.sources.at(site.file);
        std::string_view path=source.path;
        for (const auto &[line,part]:source.parts) {
            if (line>site.line) break;
            path=part;
        }
        if (relative_name(path).empty()) return {};
        auto [it,added]=files.try_emplace(path,u32(out.files.size()));
        if (added) out.files.push_back(path);
        return it->second;
    };
    out.keys.reserve(p.keys.size());
    for (const auto &key:p.keys)
        out.keys.push_back({relative_name(key.scope),key.section,types[key.type],key.forward.chords,key.back.chords,
                            u32(key.steps.size()),key.current,key.on,file(key.source)});
    out.menus.reserve(p.menus.size());
    for (const auto &panel:p.menus)
        out.menus.push_back({relative_name(panel.scope),panel.section,panel.inputActive,
                             panel.controller.status(vm.menuFocus).open,panel.inputCharacter,
                             panel.controller.current_page(),panel.controller.bindings(),file(panel.source)});

    // Only look up a winner when configuration actually cleared the key.
    // An inactive menu still reserves its binding until the next reload.
    auto shortcut=[&](std::string id,std::string_view key,bool lost) {
        auto &s=out.shortcuts.emplace_back();
        s.id=std::move(id);
        s.key=key.empty()?"off":key;
        if (key.empty() || !lost) return;
        if (key==o.reloadKey) s.row="framework:reload";
        else if (const auto owner=vm.single_key_owner(key)) {
            s.index=owner->index;
            s.binding=owner->binding;
        } else if (key==o.hudKey) s.row="framework:hud_key";
        else if (key==o.modsKey) s.row="framework:mods_key";
        else if (key==o.outlineKey) s.row="framework:outline_key";
        else if (key==o.captureKey) s.row="framework:capture";
    };
    shortcut("framework:hud_key",o.hudKey,!runtime.hud);
    shortcut("framework:mods_key",o.modsKey,!runtime.mods);
    shortcut("framework:outline_key",o.outlineKey,!runtime.outline);
    shortcut("framework:reload",o.reloadKey,false);
    shortcut("framework:capture",o.captureKey,runtime.hunting && !runtime.capture);
    shortcut("framework:skip",o.skipKey,runtime.hunting && !runtime.skip);
    const auto &c=runtime.camera;
    if (c.present) out.camera={true,c.enabled,c.padToggle,c.dof,c.path};
    namespace pad=camera::pad;
    auto &bindings=out.camera.pad;
    bindings.reserve(3+pad::Count);
    bindings.emplace_back("pad_chord",std::string(pad::names[c.pad.chord[0]])+"+"+std::string(pad::names[c.pad.chord[1]]));
    bindings.emplace_back("pad_move",pad::sticks[size_t(c.pad.move)]);
    bindings.emplace_back("pad_turn",pad::sticks[size_t(c.pad.turn)]);
    for (unsigned i=0;i<pad::Count;++i) bindings.emplace_back(pad::fields[i],pad::names[c.pad.buttons[i]]);
    if (!c.present) return;
    for (unsigned i=0;i<camera::KeyCount;++i)
        shortcut("camera:"+std::string(camera::actionNames[i]),c.names[i],!c.keys[i]);
}

void Scripts::describe(control::Snapshot &out) {
    auto &vm=*impl;
    const auto &p=vm.program;
    out={};
    const auto tracks=animations();
    out.animations.assign(tracks.begin(),tracks.end());
    size_t minimum=0;
    for (const auto &panel:p.menus) {
        const auto &model=panel.controller.definition();
        for (const auto &c:model.controls) if (listed(c)) {
            ++out.totalControls;
            if (minimum<=control::MaxReply) minimum+=minimum_bytes(p,panel,c);
        }
    }
    out.truncated=minimum>control::MaxReply;
    size_t remaining=control::MaxReply;
    // Reads never change a value. A faulting expression reports NaN or false.
    auto value=[&](script::Id id) -> float {
        vm.budget=500000;
        try {return vm.read(id);} catch (const script::Fault &) {return NAN;}
    };
    auto condition=[&](script::Id id) {
        if (id==menu::none) return true;
        vm.budget=500000;
        try {
            const float x=vm.eval(id);
            return std::isfinite(x) && x!=0;
        } catch (const script::Fault &) {return false;}
    };
    for (const auto &key:p.keys) {
        auto &item=out.keys.emplace_back();
        item.scope=key.scope;
        item.section=key.section;
        item.type=types[key.type];
        item.keys=key.forward.chords;
        item.back=key.back.chords;
        item.steps=u32(key.steps.size());
        item.current=key.current;
        item.on=key.on;
        for (const auto &step:key.steps)
            for (const auto &[id,_]:step.values) {
                const auto &name=p.symbols[id].name;
                if (std::none_of(item.variables.begin(),item.variables.end(),[&](const auto &v){return v.name==name;}))
                    item.variables.push_back({name,value(id)});
            }
    }
    for (const auto &panel:p.menus) {
        const auto &model=panel.controller.definition();
        auto action=[&](menu::Id index) -> std::optional<control::Action> {
            if (index==menu::none || index>=model.actions.size()) return std::nullopt;
            const auto &a=model.actions[index];
            control::Action result;
            for (const auto &assignment:a.fields) {
                auto &write=result.writes.emplace_back();
                const auto id=panel.variables.at(assignment.field);
                write.variable=p.symbols[id].name;
                write.value=value(id);
                if (const auto *set=std::get_if<float>(&assignment.value)) {
                    write.kind=control::Write::Set;
                    write.operand=*set;
                } else if (const auto *cycle=std::get_if<menu::Cycle>(&assignment.value)) {
                    write.kind=control::Write::Cycle;
                    write.operand=float(cycle->count);
                } else write.kind=std::holds_alternative<menu::Copy>(assignment.value)?control::Write::Copy:control::Write::Other;
            }
            if (a.page!=menu::none) result.page=a.page;
            result.close=a.close;
            result.run=a.command!=menu::none;
            return result;
        };
        auto &item=out.menus.emplace_back();
        item.scope=panel.scope;
        item.section=panel.section;
        item.active=vm.options.menu && condition(panel.enabled);
        item.open=panel.controller.status(vm.menuFocus).open;
        item.page=panel.controller.current_page();
        if (out.truncated && !item.active) continue;
        auto changes=[&](menu::Id id) {
            return id<model.actions.size() && (!model.actions[id].fields.empty() || model.actions[id].command!=menu::none);
        };
        for (const auto &c:model.controls) {
            if (!listed(c)) continue;
            const bool slider=c.slider.has_value();
            if (out.truncated && remaining<minControlBytes) break;
            if (out.truncated && !slider && !changes(c.primary) && !changes(c.secondary)) continue;
            const bool enabled=c.visible && c.enabled && condition(c.visibleIf) && condition(c.enabledIf);
            if (out.truncated) {
                if (!enabled) continue;
                const auto bytes=minimum_bytes(p,panel,c);
                if (bytes>remaining) continue;
                remaining-=bytes;
            }
            auto &control=item.controls.emplace_back();
            control.id=c.id;
            if (c.page!=menu::none) control.page=c.page;
            if (c.image!=menu::none) control.image=p.symbols[c.image].name;
            control.enabled=enabled;
            control.slider=slider;
            if (slider) {
                const auto &s=*c.slider;
                const auto field=panel.variables.at(s.field);
                control.variable=p.symbols[field].name;
                control.value=value(field);
                const float a=s.origin+s.inset*s.length,b=s.origin+(1-s.inset)*s.length;
                control.min=std::min(a,b);
                control.max=std::max(a,b);
            } else {
                control.primary=action(c.primary);
                control.secondary=action(c.secondary);
            }
        }
    }
}
} // namespace ef
