#include "mods_shortcut.h"
#include "scripts.h"
#include <ostream>

namespace ef {
void ModsShortcut::configure(const Scripts &scripts,std::ostream &log) {
    if (hide.exchange(false,std::memory_order_relaxed)) log<<"Mods shown after reload\n";
    held=true;
    const auto &options=scripts.options();
    key=options.modsKey;
    if (!enabled()) return;
    // A single-key script binding and the HUD shortcut take precedence.
    if (scripts.uses_single_key(key) || options.hudKey==key) {
        log<<"Mods shortcut conflict key="<<key<<'\n';
        key.clear();
    } else log<<"Mods shortcut toggle key="<<key<<'\n';
}

void ModsShortcut::sample(const Frame &input,std::ostream &log) {
    if (!enabled()) return;
    // Require a fresh press after focus returns.
    if (!input.focused || !input.pressed) {held=true;return;}
    const bool down=input.pressed(key);
    // One chord, so modifiers count as they were when the key went down.
    if (down && !held && input.pressed(key+" no_modifiers")) {
        const bool hidden=!hide.load(std::memory_order_relaxed);
        hide.store(hidden,std::memory_order_relaxed);
        log<<(hidden?"Mods hidden":"Mods shown")<<'\n';
    }
    held=down;
}

bool ModsShortcut::set(bool hidden,std::ostream &log) {
    if (hide.exchange(hidden,std::memory_order_relaxed)==hidden) return false;
    log<<(hidden?"Mods hidden":"Mods shown")<<'\n';
    return true;
}
}
