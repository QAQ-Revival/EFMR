#pragma once
#include "controller.h"
#include <atomic>
#include <string>

namespace ef {
class Scripts;
struct Frame;
namespace uid {
struct UnityScene;
enum class HudStatus { Idle, Hidden, Unavailable, Restored, Pending };

// Only the Unity thread adds or removes the UI camera mask entry.
class HudVisibility {
    std::uint64_t checkAt{};
    HudStatus state=HudStatus::Idle;
    bool wanted{},added{};
public:
    HudStatus update(UnityScene &scene,bool hide,std::uint64_t now);
    bool owned() const {return added;}
};

// The renderer toggles the request. Unity never reads key state.
class HudShortcut {
    std::string key;
    bool held{};
    std::atomic<bool> hide{};
    std::atomic<HudStatus> status{HudStatus::Idle};
    HudStatus reported=HudStatus::Idle;
    HudVisibility visibility;
public:
    void configure(const Scripts &scripts,std::ostream &log);
    void sample(const Frame &input);
    void cancel() {hide.store(false);held=true;}
    void canvas(UnityScene &scene,std::uint64_t now);
    void report(std::ostream &log,bool unavailable);
    bool enabled() const {return !key.empty();}
    bool hiding() const {return status.load()==HudStatus::Hidden;}
};
}
}
