#pragma once
#include <atomic>
#include <iosfwd>
#include <string>

namespace ef {
class Scripts;
struct Frame;
namespace squad {
// The outline switch and outline_key, which flips it. A press is a choice to
// keep: the caller saves it as the outline option, so a reload or the next
// start begins with it. Render thread only, except shown().
class Shortcut {
    std::string key;
    bool held{};
    std::atomic<bool> on{};
public:
    // Every load and reload starts from the saved option.
    void configure(const Scripts &scripts,std::ostream &log);
    // True once for each press that flipped the switch.
    bool sample(const Frame &input);
    bool enabled() const {return !key.empty();}
    bool shown() const {return on.load(std::memory_order_relaxed);}
};
}
}
