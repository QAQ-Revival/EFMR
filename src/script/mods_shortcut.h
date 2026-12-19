#pragma once
#include <atomic>
#include <iosfwd>
#include <string>

namespace ef {
class Scripts;
struct Frame;
// One press shows the unmodified game, the next restores every mod as it
// was. Only the render thread samples keys. Draws and Present read hidden().
class ModsShortcut {
    std::string key;
    bool held{};
    std::atomic<bool> hide{};
public:
    // Every load and reload starts with the mods shown.
    void configure(const Scripts &scripts,std::ostream &log);
    void sample(const Frame &input,std::ostream &log);
    // The same switch from the control channel, even without a key.
    // Returns false if the mods were already in that state.
    bool set(bool hidden,std::ostream &log);
    bool enabled() const {return !key.empty();}
    bool hidden() const {return hide.load(std::memory_order_relaxed);}
};
}
