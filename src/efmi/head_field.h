#pragma once
#include "resources.h"

namespace ef {
enum class HeadLayout { Packed16, Packed40, HighSlots16, HighSlots40, Selected16, Selected40, Neck16 };
bool transform_head(HeadLayout layout,Compute &cs);
// Whether the config flags select a stream that is already in world space.
constexpr bool head_posed(u32 flags) {return !(flags&32) || !(flags&~48u);}
}
