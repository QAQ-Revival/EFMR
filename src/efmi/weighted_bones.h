#pragma once
#include "resources.h"
#include <array>

namespace ef {
struct PaletteSpare;
// Immutable R32_FLOAT rows. Keep positive contributions in source order.
struct BoneWeights {
    struct Term { u32 source;float weight; };
    struct Target { u32 bone;size_t first,count; };
    u32 columns{};
    std::vector<Term> terms;
    std::vector<Target> targets;
    bool prepare(const View &view,u32 rows,u32 sources,u32 bones);
};

struct WeightedImport {
    const BoneWeights &table;
    std::array<std::span<u32>,2> winners;
    u32 lod{},written{};
    PaletteSpare &spare;
    InstanceWindow *window{};
};
bool weighted_bones(Compute &cs,WeightedImport *selection=nullptr);
}
