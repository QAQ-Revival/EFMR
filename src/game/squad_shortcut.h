#pragma once
#include <atomic>
#include <iosfwd>
#include <string>

namespace ef {
class Scripts;
struct Frame;
namespace squad {
// outline_key: one press hides the squad outline, the next shows it again.
// Only the render thread samples keys; the main thread reads hidden().
class Shortcut {
    std::string key;
    bool held{};
    std::atomic<bool> hide{};
public:
    // Every load and reload shows the outline again.
    void configure(const Scripts &scripts,std::ostream &log);
    void sample(const Frame &input,std::ostream &log);
    bool enabled() const {return !key.empty();}
    bool hidden() const {return hide.load(std::memory_order_relaxed);}
};
}
}
