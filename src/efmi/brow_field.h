#pragma once
#include "resources.h"

namespace ef {
// Mimino's BrowDeform programs: an analytic head field plus the neck offset
// of one mapped body triangle. Frame16 covers only a zero head weight, which
// keeps the packed normal frame; Config40 moves positions only.
enum class BrowLayout { Frame16, Config40 };
bool deform_brow(BrowLayout layout,Compute &cs);
}
