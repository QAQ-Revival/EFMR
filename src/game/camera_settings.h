#pragma once
#include "camera_math.h"
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace ef::camera {
// Keyboard bindings, read with GetAsyncKeyState.
enum Key : unsigned {Forward,Back,Left,Right,Up,Down,RollLeft,RollRight,Fast,Reset,Hold,Toggle,KeyCount};

struct Settings {
    // The file exists. Without it the module stays disconnected.
    bool present{};
    bool enabled=true;
    // Pressing both sticks toggles the camera.
    bool padToggle=true;
    // Virtual-key code per Key, 0 when unbound.
    std::array<int,KeyCount> keys{};
    // As written, for the single-key conflict check with scripts.
    std::string toggle,hold;
    Speeds speeds;
    // The free camera moves with the main character.
    bool follow{};
    // Vertical field of view of the game camera in degrees, 0 to leave it
    // to the game.
    float fov{};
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
