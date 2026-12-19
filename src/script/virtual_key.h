#pragma once
#include <string_view>

namespace ef {
// Virtual-key code of a script key name, with an optional vk_ prefix.
// 0 if the name is unknown. Shared by script keys and efmr-camera.ini.
int virtual_key(std::string_view name);

// Codes 1-255 are virtual keys. Higher codes stand for inputs that the
// virtual-key state cannot report and for controller buttons.
namespace input {
constexpr int WheelUp=0x100,WheelDown=0x101,WheelLeft=0x102,WheelRight=0x103,NumpadEnter=0x104;
// Xbox codes add the XInput button bit, then XboxLeftTrigger and
// XboxRightTrigger. PlayStation and Switch codes add the DirectInput
// button index, or one of the d-pad offsets.
constexpr int Xbox=0x110,PlayStation=0x130,Switch=0x150;
constexpr int XboxLeftTrigger=16,XboxRightTrigger=17;
constexpr int DpadUp=28,DpadDown=29,DpadLeft=30,DpadRight=31;
constexpr int Count=0x170;
}
// Input code of a chord token: a virtual-key name, a wheel direction,
// numpad_enter or a controller button. 0 if the name is unknown.
int input_code(std::string_view name);
// Controller family of a code: input::PlayStation, Xbox or Switch, else 0.
int pad_family(int code);
// The PlayStation button at the same physical place, as an offset from
// input::PlayStation. -1 for buttons without a PlayStation counterpart.
int pad_position(int code);
// The button of a family at a PlayStation position. 0 if it has none.
int pad_code(int family,int position);
// A chord token naming a controller button, empty for other codes.
std::string_view pad_name(int code);
}
