#pragma once
#include "camera_math.h"
#include "camera_pad.h"
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace ef::camera {
// Keyboard bindings, read with GetAsyncKeyState.
enum Key : unsigned {Forward,Back,Left,Right,Up,Down,RollLeft,RollRight,Fast,Reset,Hold,Toggle,
    FocusCloser,FocusFarther,BlurLess,BlurMore,PathAdd,PathPlay,PathClear,KeyCount};
inline constexpr std::string_view actionNames[KeyCount]={"forward","back","left","right","up","down","roll_left","roll_right",
    "fast","reset","hold","toggle","focus_closer","focus_farther","blur_less","blur_more","path_add","path_play","path_clear"};
// The depth of field keys, bound only with dof=on.
inline constexpr Key dofKeys[]={FocusCloser,FocusFarther,BlurLess,BlurMore};
// The keyframe keys, bound only with path=on.
inline constexpr Key pathKeys[]={PathAdd,PathPlay,PathClear};

struct Settings {
    // The file exists. Without it the module stays disconnected.
    bool present{};
    bool enabled=true;
    // Derived from the native no_fade preference on publication.
    bool closeUp{};
    bool holdExplicit{},autoHold{};
    // The chord can be disabled independently of the other pad controls.
    bool padToggle=true;
    pad::Bindings pad;
    // Virtual-key code per Key, 0 when unbound.
    std::array<int,KeyCount> keys{};
    // As written, for the single-key conflict check with scripts.
    std::string toggle,hold;
    std::array<std::string,KeyCount> names;
    Speeds speeds;
    // The free camera moves with the main character.
    bool follow{};
    // Vertical field of view of the game camera in degrees, 0 to leave it
    // to the game.
    float fov{};
    // Depth of field while the free camera is on. Focus in metres, 0 for
    // the main character; blur amounts and the in-focus band as the game's
    // HGDepthOfField.CalcDataByDistance takes them.
    bool dof{};
    float dofFocus{},dofNear{},dofFar=4,dofBand=0.25f;
    // Keyframes of the free camera: seconds from one keyframe to the next,
    // playing again from the start, and easing in and out of a whole pass.
    bool path{},pathLoop{},pathEase=true;
    float pathSegment=3;
    bool dollyZoom{};
    float pathSubjectDistance=5,pathTargetFov=35;
    bool valid=true;
    Settings();
    bool free_camera() const {return present && enabled && (keys[Toggle] || padToggle);}
    float global_fov() const {return present && enabled?fov:0;}
};
Settings parse_settings(std::string_view text);
// efmr-camera.ini beside the runtime. A malformed file keeps previous
// and marks it invalid.
Settings read_settings(const std::filesystem::path &base,const Settings &previous) noexcept;
}
