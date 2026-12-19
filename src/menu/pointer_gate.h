#pragma once
#include "layout.h"
#include <algorithm>
#include <cstdint>
#include <span>

namespace ef::menu {
// Mouse buttons as bits: left, right, middle, X1, X2.
using Buttons=std::uint8_t;

// Raw input button flags come in down/up pairs in the same button order.
struct RawButtons {Buttons down{},up{};bool wheel{};};
inline RawButtons raw_buttons(std::uint16_t flags) noexcept {
    RawButtons r;
    for (unsigned i=0;i<5;++i) {
        if (flags&(1u<<(2*i))) r.down|=Buttons(1u<<i);
        if (flags&(2u<<(2*i))) r.up|=Buttons(1u<<i);
    }
    r.wheel=(flags&0xc00)!=0; // vertical and horizontal wheel
    return r;
}

// True when a normalized client point lies on a drawn native menu widget.
inline bool covers(std::span<const Rect> region,Point p) noexcept {
    return std::any_of(region.begin(),region.end(),[&](const Rect &r){return usable(r) && contains(r,p);});
}

// Decides which mouse input the game must not see while native menu widgets
// are on screen. Window messages and raw input arrive as separate messages in
// no fixed order, so each channel keeps its own presses: a press that starts
// on a menu is swallowed in that channel through its release. A release of a
// press the game saw always reaches the game.
class PointerGate {
    Buttons messages{},raw{};
public:
    bool idle() const noexcept {return !messages && !raw;}
    void reset() noexcept {messages=raw=0;}
    // A button message; true swallows it.
    bool button(Buttons bit,bool down,bool over) noexcept {
        const bool owned=(messages&bit)!=0;
        messages&=Buttons(~bit);
        if (!down) return owned;
        if (over) messages|=bit;
        return over;
    }
    // A wheel message over the menu or during a menu press is swallowed.
    bool wheel(bool over) const noexcept {return over || messages;}
    // One raw mouse packet is swallowed or passed whole. Movement alone passes.
    bool packet(RawButtons b,bool over) noexcept {
        const bool foreign=(b.up&~raw)!=0,owned=(b.up&raw)!=0;
        raw&=Buttons(~b.up);
        if (foreign || (b.down && !over)) return false;
        if (b.down) {raw|=b.down;return true;}
        return owned || (b.wheel && (over || raw));
    }
};
} // namespace ef::menu
