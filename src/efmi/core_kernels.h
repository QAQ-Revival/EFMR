#pragma once
#include "resources.h"

namespace ef {
enum class CoreKernel : uint8_t {
    Unknown, InitializeBones, ImportRolling, ImportConstant, ConfigRolling, ConfigConstant,
    SetShape, LoadShape, DequantizeShape, CopyPosition
};
CoreKernel core_kernel(const std::filesystem::path &source);
// Two older poses can overlap between draws. Keep the previous 4 MiB
// spare budget per skeleton, even for layouts with many instance slots.
struct PaletteSpare {
    struct Slot {
        std::shared_ptr<Bytes> bytes;
        size_t prefix{};
    };
    Slot recent,older;
};
void recycle_palette(Data &dst,PaletteSpare &spare);
// Copies one instance config and points its explicit pose lanes at rows of a
// merged palette. Returns false without writing if either side is too short.
bool pose_config(std::span<const unsigned char> config,std::span<unsigned char> output,bool rolling,
                 u32 current,u32 rows,size_t target=0);
// Bit zero is the current pose. Bit one is its motion history.
struct BoneImport {
    u32 requested=3,written{};
    PaletteSpare *spare{};
    // Only a native owner with a complete, matching pose can opt in.
    bool keepPrior{};
    u32 shortSource{};
};
// Static reason for a rejected bone import. Report it only if the fallback fails too.
bool core_dispatch(CoreKernel kernel,Compute &cs,InstanceWindow *window=nullptr,
                   std::string_view *reason=nullptr,BoneImport *selection=nullptr);
inline bool core_dispatch(const std::filesystem::path &source,Compute &cs,InstanceWindow *window=nullptr,
                          std::string_view *reason=nullptr) {
    return core_dispatch(core_kernel(source),cs,window,reason);
}
} // namespace ef
