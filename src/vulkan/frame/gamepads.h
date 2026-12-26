#pragma once
#include "script/virtual_key.h"
#include <cstdint>
#include <windows.h>

namespace ef::vk {
struct PadWatch {
    bool xbox{},direct{};
    bool operator==(const PadWatch &) const=default;
};

struct PadButtons {
    uint32_t xbox{},playstation{},nintendo{};
    bool down(int code) const {
        using namespace input;
        if (code<PlayStation) return (xbox>>(code-Xbox))&1;
        if (code<Switch) return (playstation>>(code-PlayStation))&1;
        return (nintendo>>(code-Switch))&1;
    }
};

// Shared under the key latch lock. Device reads happen outside it, so a
// result can arrive after a focus change, reset or change of bindings.
struct PadCache {
    PadWatch watch;
    uint64_t generation{};
    PadButtons buttons;
    uint64_t updated{};

    void reset() {++generation;buttons={};}
    void configure(PadWatch wanted) {
        if (wanted==watch) return;
        ++generation;
        watch=wanted;
        if (!watch.xbox) buttons.xbox=0;
        if (!watch.direct) buttons.playstation=buttons.nintendo=0;
    }
    bool publish(uint64_t started,PadButtons next,uint64_t now) {
        if (started!=generation) return false;
        buttons=next;
        updated=now;
        return true;
    }
    // A stalled driver must not leave menu navigation held indefinitely.
    PadButtons current(uint64_t now) const {return now-updated>250?PadButtons{}:buttons;}
};

struct PadStatus {
    unsigned sony{},nintendo{};
    bool unavailable{};
};

struct PadReading {
    PadButtons buttons;
    PadStatus status;
};

// Polling thread only. A null window releases the foreground devices.
PadReading read_gamepads(HWND window,PadWatch watch);
}
