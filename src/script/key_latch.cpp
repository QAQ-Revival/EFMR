#include "key_latch.h"
#include "scripts.h"
#include <algorithm>
#include <iterator>
#include <ostream>
#include <windows.h>

namespace ef {
namespace {
template<class F> bool each_token(std::string_view chord,F &&f) {
    while (!chord.empty()) {
        const auto end=chord.find_first_of(" \t");
        const auto name=chord.substr(0,end);
        if (!name.empty() && !f(name)) return false;
        if (end==chord.npos) break;
        chord.remove_prefix(end+1);
    }
    return true;
}
bool is_modifier(int code) {return code==VK_SHIFT || code==VK_CONTROL || code==VK_MENU;}
uint8_t modifier_bit(int code) {return code==VK_SHIFT?ModShift:code==VK_CONTROL?ModControl:ModAlt;}
}

void KeyFrame::request(int code) {
    if (asked[code]) return;
    asked[code]=true;
    requested.push_back(code);
}

bool KeyFrame::chord(std::string_view chord) {
    if (!focused) return false;
    int trigger=0;
    const bool known=each_token(chord,[&](std::string_view name) {
        if (name=="no_modifiers") {
            for (int key:{VK_SHIFT,VK_CONTROL,VK_MENU}) request(key);
            return true;
        }
        const bool inverse=name.starts_with("no_");
        if (inverse) name.remove_prefix(3);
        const int code=input_code(name);
        if (!code) return false;
        request(code);
        if (!inverse && !is_modifier(code) && fresh[code] && (!trigger || order[code]>order[trigger])) trigger=code;
        return true;
    });
    if (!known) return false;
    // A modifier released just before the frame still counts for a key it
    // was held with, and one pressed after that key does not.
    const auto held=[&](int code) {
        if (trigger && is_modifier(code)) return (mods[trigger]&modifier_bit(code))!=0;
        return bool(down[code]);
    };
    return each_token(chord,[&](std::string_view name) {
        if (name=="no_modifiers") return !held(VK_SHIFT) && !held(VK_CONTROL) && !held(VK_MENU);
        const bool inverse=name.starts_with("no_");
        if (inverse) name.remove_prefix(3);
        return held(input_code(name))!=inverse;
    });
}

void FrameworkKeys::configure(const Scripts &scripts,bool hunting,std::ostream &log) {
    const auto &o=scripts.options();
    reload={input_code(o.reloadKey)};
    toggles={input_code(o.hudKey),input_code(o.modsKey),input_code(o.outlineKey)};
    if (o.reloadKey!="f10") log<<"Reload shortcut key="<<o.reloadKey<<'\n';
    if (scripts.uses_single_key(o.reloadKey)) log<<"Reload shortcut shared with script key="<<o.reloadKey<<'\n';
    auto bind=[&](std::string_view key,const char *label,bool taken) -> Binding {
        if (!hunting || key.empty()) return {};
        const bool ctrl=key.starts_with("ctrl ");
        if (taken || (!ctrl && (key==o.reloadKey || scripts.uses_single_key(key) || key==o.hudKey ||
                                key==o.modsKey || key==o.outlineKey))) {
            log<<label<<" shortcut conflict key="<<key<<'\n';
            return {};
        }
        log<<label<<" shortcut key="<<key<<'\n';
        return {input_code(ctrl?key.substr(5):key),ctrl};
    };
    capture=bind(o.captureKey,"Capture",false);
    skip=bind(o.skipKey,"Skip",capture.code && o.captureKey==o.skipKey);
}

void FrameworkKeys::watch(KeyFrame &frame) const {
    for (int code:{reload.code,capture.code,skip.code,toggles[0],toggles[1],toggles[2]})
        if (code) frame.request(code);
    if (toggles[0]) frame.request(VK_ESCAPE);
    for (int code:{VK_SHIFT,VK_CONTROL,VK_MENU}) frame.request(code);
}

bool FrameworkKeys::Binding::down(const KeyFrame &frame) {
    if (!code) return false;
    if (!frame.focused || frame.interrupted) blocked=true;
    if (!frame.focused) return false;
    if (!frame.down[code]) {blocked=false;return false;}
    if (blocked) return false;
    // Preserve F10 with any modifiers and the existing Ctrl chords. A
    // custom bare key must not fire when Ctrl is released before the key.
    if (code==VK_F10) return true;
    const auto mods=frame.fresh[code]?frame.mods[code]:
        (frame.down[VK_CONTROL]?ModControl:0)|(frame.down[VK_MENU]?ModAlt:0)|(frame.down[VK_SHIFT]?ModShift:0);
    if (ctrl) return (mods&ModControl)!=0;
    if (mods) blocked=true;
    return !blocked;
}

bool KeyLatches::watch(KeyFrame &frame,uint64_t now) {
    bool changed=false;
    for (int code:frame.requested) {
        wanted[code]=now;
        if (watching[code]) continue;
        watching[code]=true;
        keys[code]={};
        codes.push_back(code);
        changed=true;
    }
    frame.requested.clear();
    frame.asked.reset();
    const auto stale=std::remove_if(codes.begin(),codes.end(),[&](int code) {
        if (now-wanted[code]<=Linger) return false;
        watching[code]=false;
        keys[code]={};
        return true;
    });
    if (stale!=codes.end()) changed=true;
    codes.erase(stale,codes.end());
    return changed;
}

void KeyLatches::consume(KeyFrame &frame) {
    frame.interrupted=interrupted;
    interrupted=false;
    frame.down.reset();
    frame.fresh.reset();
    for (int code:codes) {
        bool fresh=false;
        frame.down[code]=keys[code].consume(fresh);
        if (!fresh) continue;
        frame.fresh[code]=true;
        frame.mods[code]=keys[code].mods;
        frame.order[code]=keys[code].order;
    }
}

bool presses_pad(std::string_view chord) {
    return !each_token(chord,[](std::string_view name) {
        return !pad_family(input_code(name));
    });
}

void follow_pad_layout(std::vector<std::string> &chords) {
    using namespace input;
    constexpr int families[]={PlayStation,Xbox,Switch};
    const auto family_of=[](std::string_view name) {
        if (name.starts_with("no_")) name.remove_prefix(3);
        return pad_family(input_code(name));
    };
    bool named[3]{};
    for (const auto &chord:chords)
        each_token(chord,[&](std::string_view name) {
            for (int i=0;i<3;++i) if (family_of(name)==families[i]) named[i]=true;
            return true;
        });
    const auto source=std::find(std::begin(named),std::end(named),true);
    if (source==std::end(named)) return;
    const int from=families[source-std::begin(named)];
    const size_t written=chords.size();
    for (int i=0;i<3;++i) {
        if (named[i]) continue;
        for (size_t c=0;c<written;++c) {
            std::string copy;
            bool mapped=false,complete=true;
            each_token(chords[c],[&](std::string_view name) {
                if (!copy.empty()) copy+=' ';
                if (family_of(name)!=from) {copy+=name;return true;}
                const bool inverse=name.starts_with("no_");
                if (inverse) {copy+="no_";name.remove_prefix(3);}
                const int code=pad_code(families[i],pad_position(input_code(name)));
                if (!code) return complete=false;
                copy+=pad_name(code);
                mapped=true;
                return true;
            });
            if (mapped && complete && std::find(chords.begin(),chords.end(),copy)==chords.end()) chords.push_back(copy);
        }
    }
}

uint32_t pad_buttons(uint32_t buttons,uint32_t pov) {
    using namespace input;
    uint32_t bits=buttons&((1u<<DpadUp)-1);
    // Hundredths of a degree clockwise from up. Centred is 0xffff.
    if (pov<36000) {
        if (pov>=31500 || pov<=4500) bits|=1u<<DpadUp;
        if (pov>=4500 && pov<=13500) bits|=1u<<DpadRight;
        if (pov>=13500 && pov<=22500) bits|=1u<<DpadDown;
        if (pov>=22500 && pov<=31500) bits|=1u<<DpadLeft;
    }
    return bits;
}
}
