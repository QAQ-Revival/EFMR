#include "squad_shortcut.h"
#include "script/scripts.h"
#include <ostream>

namespace ef::squad {
void Shortcut::configure(const Scripts &scripts,std::ostream &log) {
    hide.store(false,std::memory_order_relaxed);
    held=true;
    const auto &options=scripts.options();
    key=options.outline?options.outlineKey:"";
    if (!enabled()) return;
    // A single-key script binding, the HUD and the mods shortcut take precedence.
    if (scripts.uses_single_key(key) || options.hudKey==key || options.modsKey==key) {
        log<<"Outline shortcut conflict key="<<key<<'\n';
        key.clear();
    } else log<<"Outline shortcut toggle key="<<key<<'\n';
}

void Shortcut::sample(const Frame &input,std::ostream &log) {
    if (!enabled()) return;
    // Require a fresh press after focus returns.
    if (!input.focused || !input.pressed) {held=true;return;}
    const bool down=input.pressed(key);
    // One chord, so modifiers count as they were when the key went down.
    if (down && !held && input.pressed(key+" no_modifiers")) {
        const bool hidden=!hide.load(std::memory_order_relaxed);
        hide.store(hidden,std::memory_order_relaxed);
        log<<(hidden?"Outline hidden":"Outline shown")<<'\n';
    }
    held=down;
}
}
