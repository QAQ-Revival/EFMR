#pragma once
#include "resources.h"

namespace ef {
enum class SmallKernel {
    None, Face, Height, HeightSelected, HeightRows, HeightRows245, Hide,
    Owner, OwnerOffset, OwnerSelect, SelectedMorph, SelectedMorph40, NeckMorph,
    Head16, Head40, HeadHigh16, HeadHigh40, Brow16, Brow40, PositionDelta, WeightedBones, SparsePositionDelta, TextLayout
};
constexpr bool head_field_kernel(SmallKernel k) {
    return k==SmallKernel::Head16 || k==SmallKernel::Head40 ||
           k==SmallKernel::SelectedMorph || k==SmallKernel::SelectedMorph40 || k==SmallKernel::NeckMorph ||
           k==SmallKernel::HeadHigh16 || k==SmallKernel::HeadHigh40 ||
           k==SmallKernel::Brow16 || k==SmallKernel::Brow40;
}
SmallKernel recognize_kernel(std::string_view source);
bool run_small(SmallKernel kernel, Compute &cs);
}
