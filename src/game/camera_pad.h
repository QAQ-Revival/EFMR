#pragma once
#include "camera_math.h"
#include <array>
#include <cstdint>
#include <string_view>

namespace ef::camera::pad {
// Beyond.Input.GamepadKeyCode, with face buttons named by Xbox position.
enum Button : uint8_t {
    Off=0,L3=3,R3=6,Up=7,Down=8,Left=9,Right=10,A=11,B=12,X=13,Y=14,LB=15,LT=16,RB=17,RT=18
};
inline constexpr std::string_view names[]={
    "off","","","l3","","","r3","up","down","left","right","a","b","x","y","lb","lt","rb","rt"
};
enum class Stick : uint8_t {Off,Left,Right};
inline constexpr std::string_view sticks[]={"off","left","right"};
enum Action : uint8_t {Rise,Sink,RollLeft,RollRight,ZoomIn,ZoomOut,Fast,Reset,Count};
inline constexpr std::string_view fields[Count]={
    "pad_rise","pad_sink","pad_roll_left","pad_roll_right","pad_zoom_in","pad_zoom_out","pad_fast","pad_reset"
};
struct Bindings {
    std::array<Button,2> chord{L3,R3};
    Stick move=Stick::Left,turn=Stick::Right;
    std::array<Button,Count> buttons{RT,LT,LB,RB,Up,Down,L3,R3};
};

struct Sample {
    Vec2 left{},right{};
    std::array<float,std::size(names)> values{};
    Vec2 stick(Stick source) const {
        return source==Stick::Left?left:source==Stick::Right?right:Vec2{};
    }
    // A button shared between an action and the chord is read once.
    template<class Read> void sample(const Bindings &b,bool toggle,Read read) {
        uint32_t seen=1u<<Off;
        auto get=[&](Button button) {
            if (seen&(1u<<button)) return;
            seen|=1u<<button;
            values[button]=read(button);
        };
        if (toggle) for (auto button:b.chord) get(button);
        for (auto button:b.buttons) get(button);
    }
};

struct Controls {
    Vec2 move{},turn{};
    float lift{},roll{},zoom{};
    bool fast{},reset{},toggle{};
};

// Only the main thread updates this. Consume both chord buttons until
// released, so releasing one stick first cannot reset the camera.
struct State {
    bool first=true;
    uint32_t suppressed{};
    Controls update(const Bindings &b,bool toggle,const Sample &raw) {
        Controls out;
        uint32_t held{};
        for (unsigned i=1;i<raw.values.size();++i) if (raw.values[i]>0.05f) held|=1u<<i;
        if (first) {suppressed=held;first=false;}
        suppressed&=held;
        const auto [a,c]=b.chord;
        if (toggle && raw.values[a]>=0.5f && raw.values[c]>=0.5f) {
            const auto mask=(1u<<a)|(1u<<c);
            out.toggle=!(suppressed&mask);
            suppressed|=mask;
        }
        auto value=[&](Action action) {
            const auto button=b.buttons[action];
            return suppressed&(1u<<button)?0.f:raw.values[button];
        };
        auto down=[&](Action action){return value(action)>=0.5f;};
        out.move=raw.stick(b.move);
        out.turn=raw.stick(b.turn);
        out.lift=value(Rise)-value(Sink);
        out.roll=float(down(RollLeft))-float(down(RollRight));
        out.zoom=float(down(ZoomIn))-float(down(ZoomOut));
        out.fast=down(Fast);
        out.reset=down(Reset);
        return out;
    }
};
}
