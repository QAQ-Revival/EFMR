#pragma once
#include <filesystem>
#include <string>

namespace ef {
struct NativeOptions {
    std::string hudKey;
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
    bool valid=true;
};
NativeOptions read_options(const std::filesystem::path &base,const NativeOptions &previous);
}
