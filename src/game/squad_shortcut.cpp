#include "squad_shortcut.h"
#include "script/scripts.h"
#include <ostream>

namespace ef::squad {
void Shortcut::configure(const Scripts &scripts,std::ostream &log) {
    held=true;
    const auto &options=scripts.options();
    on.store(options.outline,std::memory_order_relaxed);
    key=options.outlineKey;
    if (!enabled()) return;
    if (options.reloadKey==key || scripts.uses_single_key(key) || options.hudKey==key || options.modsKey==key) {
        log<<"Outline shortcut conflict key="<<key<<'\n';
        key.clear();
    } else log<<"Outline shortcut toggle key="<<key<<'\n';
}

bool Shortcut::sample(const Frame &input) {
    if (!enabled()) return false;
    // Require a fresh press after focus returns.
    if (!input.focused || !input.pressed) {held=true;return false;}
    const bool down=input.pressed(key);
    // One chord, so modifiers count as they were when the key went down.
    const bool flip=down && !held && input.pressed(key+" no_modifiers");
    if (flip) on.store(!shown(),std::memory_order_relaxed);
    held=down;
    return flip;
}
}
