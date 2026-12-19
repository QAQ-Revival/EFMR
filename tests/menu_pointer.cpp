#include "menu/pointer_gate.h"
#include <array>

namespace {
using namespace ef::menu;

int raw_flags() {
    // Left down, right up, X2 down, vertical wheel.
    const auto b=raw_buttons(0x0001|0x0008|0x0100|0x0400);
    if (b.down!=(1|16) || b.up!=2 || !b.wheel) return 1;
    const auto h=raw_buttons(0x0800|0x0020|0x0080);
    if (h.down || h.up!=(4|8) || !h.wheel) return 2;
    if (raw_buttons(0).down || raw_buttons(0).up || raw_buttons(0).wheel) return 3;
    return 0;
}

int region() {
    const std::array<Rect,2> r{Rect{0.1f,0.1f,0.2f,0.2f},Rect{0.5f,0.5f,0,0.1f}};
    if (!covers(r,{0.15f,0.25f}) || covers(r,{0.3f,0.15f}) || covers(r,{0.5f,0.55f})) return 10;
    if (covers({},{0.15f,0.15f})) return 11;
    return 0;
}

int messages() {
    PointerGate g;
    // A press on the menu is swallowed through its release, wherever that is.
    if (!g.button(1,true,true) || g.idle()) return 20;
    if (!g.wheel(false)) return 21;
    if (!g.button(1,false,false) || !g.idle()) return 22;
    // A press the game saw keeps its release even over the menu.
    if (g.button(2,true,false) || g.button(2,false,true)) return 23;
    // Buttons are independent.
    if (!g.button(4,true,true) || g.button(1,true,false) || g.button(1,false,true) || !g.button(4,false,false)) return 24;
    if (g.wheel(false) || !g.wheel(true)) return 25;
    // Focus loss forgets menu presses; the late release goes to the game.
    g.button(8,true,true);
    g.reset();
    if (!g.idle() || g.button(8,false,true)) return 26;
    return 0;
}

int packets() {
    PointerGate g;
    // Messages and raw input track presses separately.
    g.button(1,true,true);
    if (g.packet({0,1,false},true)) return 30;
    if (!g.button(1,false,true)) return 31;
    // Movement alone always passes; wheel only on the menu or during a menu press.
    if (g.packet({},true) || g.packet({0,0,true},false) || !g.packet({0,0,true},true)) return 32;
    if (!g.packet({1,0,false},true) || g.idle()) return 33;
    if (g.packet({},false) || !g.packet({0,0,true},false)) return 34;
    if (!g.packet({0,1,false},false) || !g.idle()) return 35;
    // A packet releasing a game press passes whole, even with a menu release in it.
    g.packet({1,0,false},true);
    if (g.packet({2,0,false},false)) return 36;
    if (g.packet({0,1|2,false},true) || !g.idle()) return 37;
    // A press off the menu passes and its release is not swallowed.
    if (g.packet({4,0,false},false) || g.packet({0,4,false},true)) return 38;
    return 0;
}
} // namespace

int main() {
    if (const int r=raw_flags()) return r;
    if (const int r=region()) return r;
    if (const int r=messages()) return r;
    return packets();
}
