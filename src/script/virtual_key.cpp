#include "virtual_key.h"
#include "vulkan/slot.h"
#include <iterator>
#include <map>
#include <windows.h>

namespace ef {
int virtual_key(std::string_view s) {
    using vk::slot_of;
    if (s.starts_with("vk_")) s.remove_prefix(3);
    if (s=="/") return VK_OEM_2;
    if (s.size()==1) {
        if (s[0]>='a' && s[0]<='z') return int(s[0]-'a'+'A');
        if (s[0]>='0' && s[0]<='9') return s[0];
        return VkKeyScanA(s[0])&255;
    }
    const int f=slot_of(s,"f");
    if (f>=1 && f<=24) return VK_F1+f-1;
    const int num=slot_of(s,"numpad");
    if (num>=0 && num<=9) return VK_NUMPAD0+num;
    static const std::map<std::string_view,int> special={
        {"shift",VK_SHIFT},{"control",VK_CONTROL},{"ctrl",VK_CONTROL},{"alt",VK_MENU},{"menu",VK_MENU},
        {"left",VK_LEFT},{"right",VK_RIGHT},{"up",VK_UP},{"down",VK_DOWN},{"return",VK_RETURN},
        {"back",VK_BACK},{"tab",VK_TAB},{"escape",VK_ESCAPE},{"space",VK_SPACE},{"home",VK_HOME},
        {"end",VK_END},{"insert",VK_INSERT},{"delete",VK_DELETE},{"prior",VK_PRIOR},{"next",VK_NEXT},
        {"lbutton",VK_LBUTTON},{"mbutton",VK_MBUTTON},{"rbutton",VK_RBUTTON},{"xbutton1",VK_XBUTTON1},
        {"xbutton2",VK_XBUTTON2},{"add",VK_ADD},{"subtract",VK_SUBTRACT},{"multiply",VK_MULTIPLY},
        {"decimal",VK_DECIMAL},{"divide",VK_DIVIDE},{"oem_2",VK_OEM_2},{"oem_5",VK_OEM_5}
    };
    auto it=special.find(s);
    return it==special.end()?0:it->second;
}

using namespace input;
namespace {
// PlayStation and Switch indices follow the DirectInput button order of
// the DualShock 4, DualSense and Switch Pro Controller.
const std::map<std::string_view,int> &extra_names() {
    static const std::map<std::string_view,int> names={
        {"wheel_up",WheelUp},{"wheel_down",WheelDown},{"wheel_left",WheelLeft},{"wheel_right",WheelRight},
        {"numpad_enter",NumpadEnter},
        {"xb_dpad_up",Xbox+0},{"xb_dpad_down",Xbox+1},{"xb_dpad_left",Xbox+2},{"xb_dpad_right",Xbox+3},
        {"xb_start",Xbox+4},{"xb_back",Xbox+5},{"xb_left_thumb",Xbox+6},{"xb_right_thumb",Xbox+7},
        {"xb_left_shoulder",Xbox+8},{"xb_right_shoulder",Xbox+9},{"xb_guide",Xbox+10},
        {"xb_a",Xbox+12},{"xb_b",Xbox+13},{"xb_x",Xbox+14},{"xb_y",Xbox+15},
        {"xb_left_trigger",Xbox+XboxLeftTrigger},{"xb_right_trigger",Xbox+XboxRightTrigger},
        {"ps_square",PlayStation+0},{"ps_cross",PlayStation+1},{"ps_circle",PlayStation+2},
        {"ps_triangle",PlayStation+3},{"ps_l1",PlayStation+4},{"ps_r1",PlayStation+5},
        {"ps_l2",PlayStation+6},{"ps_r2",PlayStation+7},{"ps_share",PlayStation+8},{"ps_create",PlayStation+8},
        {"ps_options",PlayStation+9},{"ps_l3",PlayStation+10},{"ps_r3",PlayStation+11},
        {"ps_ps",PlayStation+12},{"ps_touchpad",PlayStation+13},{"ps_mute",PlayStation+14},
        {"ps_dpad_up",PlayStation+DpadUp},{"ps_dpad_down",PlayStation+DpadDown},
        {"ps_dpad_left",PlayStation+DpadLeft},{"ps_dpad_right",PlayStation+DpadRight},
        {"ns_b",Switch+0},{"ns_a",Switch+1},{"ns_y",Switch+2},{"ns_x",Switch+3},
        {"ns_l",Switch+4},{"ns_r",Switch+5},{"ns_zl",Switch+6},{"ns_zr",Switch+7},
        {"ns_minus",Switch+8},{"ns_plus",Switch+9},{"ns_left_stick",Switch+10},{"ns_right_stick",Switch+11},
        {"ns_home",Switch+12},{"ns_capture",Switch+13},
        {"ns_dpad_up",Switch+DpadUp},{"ns_dpad_down",Switch+DpadDown},
        {"ns_dpad_left",Switch+DpadLeft},{"ns_dpad_right",Switch+DpadRight}
    };
    return names;
}
// PlayStation positions by physical place: face buttons by bottom, right,
// left and top rather than by letter.
constexpr int none=-1;
constexpr int xboxPositions[]={DpadUp,DpadDown,DpadLeft,DpadRight,9,8,10,11,4,5,12,none,1,2,0,3,6,7};
constexpr int switchPositions[]={1,2,0,3,4,5,6,7,8,9,10,11,12,none};
}

int input_code(std::string_view s) {
    if (const int key=virtual_key(s)) return key;
    const auto &names=extra_names();
    auto it=names.find(s);
    return it==names.end()?0:it->second;
}

int pad_family(int code) {
    if (code>=Xbox && code<PlayStation) return Xbox;
    if (code>=PlayStation && code<Switch) return PlayStation;
    if (code>=Switch && code<Count) return Switch;
    return 0;
}

int pad_position(int code) {
    const int family=pad_family(code);
    const int i=code-family;
    if (family==PlayStation) return i;
    if (family==Xbox) return i<int(std::size(xboxPositions))?xboxPositions[i]:none;
    if (family==Switch) return i>=DpadUp?i:i<int(std::size(switchPositions))?switchPositions[i]:none;
    return none;
}

int pad_code(int family,int position) {
    if (position<0 || !family) return 0;
    for (int i=0;i<PlayStation-Xbox;++i)
        if (pad_position(family+i)==position && !pad_name(family+i).empty()) return family+i;
    return 0;
}

std::string_view pad_name(int code) {
    if (!pad_family(code)) return {};
    for (const auto &[name,value]:extra_names()) if (value==code) return name;
    return {};
}
}
