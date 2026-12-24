#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace ef {
struct NativeOptions {
    std::string reloadKey="f10",captureKey="ctrl f8",skipKey="ctrl f9";
    std::string hudKey;
    // Shortcut that hides every mod and native menu until pressed again.
    std::string modsKey="f11";
    bool glow=true,rain=true,translucency=true,menu=true,proportions=true;
    // Default for a native material that sets no per-draw fade rule itself.
    bool noFade=true;
    // Off binds a twin of the game's final post-processing pass without
    // the radial blur of skills and dashes.
    bool radialBlur=true;
    // LOD0 lock: the game keeps characters, NPCs, enemies and weapons at
    // LOD0 at every distance (game/lod_lock.h).
    bool lod0=true;
    // Blocks in-game CrashSight exception and crash log uploads (game/crash_upload.h).
    bool blockLogUpload=true;
    // Longest edge of a Mod material texture in pixels, zero for no limit.
    // Only DDS files with enough stored levels start at a smaller level.
    unsigned textureMaxSize=0;
    // Script [Key] sections ignore input. Native menus, the control
    // channel and the runtime's own shortcuts still act.
    bool menuOnly{};
    // Outline of the squad members with the game's own photo-mode effect
    // (game/squad_fx.h): switch, shortcut that flips and saves the switch,
    // RGB colour and width.
    bool outline{};
    std::string outlineKey;
    uint32_t outlineColor=0xffffff;
    float outlineWidth=0.06f;
    struct Outline {
        std::optional<uint32_t> color;
        std::optional<float> width;
    };
    std::array<Outline,4> outlineSlots;
    uint32_t outline_color(size_t i) const {return outlineSlots[i].color.value_or(outlineColor);}
    float outline_width(size_t i) const {return outlineSlots[i].width.value_or(outlineWidth);}
    // Four material channels on squad members only, 0 to 1, pushed by
    // game/squad_fx.h; negative (off) leaves each to the game. Unrelated to
    // rain, which switches the rain maps of Mod materials.
    float squadRain=-1,squadWet=-1,squadWetGlobal=-1,squadSnow=-1;
    bool valid=true;
};
NativeOptions read_options(const std::filesystem::path &base,const NativeOptions &previous);
// Changes one option in efmr-options.ini and keeps every other byte: comments,
// order, spacing and line endings. False leaves the file as it was, also when
// it is not a valid options file.
bool save_option(const std::filesystem::path &base,std::string_view key,std::string_view value);
}
