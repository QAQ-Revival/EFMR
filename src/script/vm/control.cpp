#include "machine.h"
#include "control/protocol.h"
#include <algorithm>
#include <cmath>
#include <variant>

namespace ef {
void Scripts::describe(control::Snapshot &out) {
    auto &vm=*impl;
    const auto &p=vm.program;
    out={};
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
    static constexpr std::array<std::string_view,5> types{"activate","hold","toggle","cycle","triggered"};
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
        for (const auto &c:model.controls) {
            const bool slider=c.slider.has_value();
            if (!slider && (c.pad || (c.primary==menu::none && c.secondary==menu::none))) continue;
            auto &control=item.controls.emplace_back();
            control.id=c.id;
            if (c.page!=menu::none) control.page=c.page;
            if (c.image!=menu::none) control.image=p.symbols[c.image].name;
            control.enabled=c.visible && c.enabled && condition(c.visibleIf) && condition(c.enabledIf);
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
