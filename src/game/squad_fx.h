#pragma once
#include <iosfwd>

namespace ef {
class Scripts;
struct Frame;
namespace squad {
// Effects on the squad members, scanned about four times a second on the
// game's main thread from the shared world tick (world_tick.h).
// Outline: the game's own photo-mode outline effect, a private copy of its
// material per member, added and removed through the member's
// EntityRenderHelperMaterialController by handle.
// Wetness: wet, rain and snow strengths pushed to each member through the
// game's EntityRenderHelper.SetFloatToCustomPerDraw, and zero for the same
// effects when a member leaves or the setting changes. Each effect works
// whichever the other's switch.
// configure, sample, on_frame and report run on the render thread.
void configure(const Scripts &scripts,std::ostream &log);
void sample(const Frame &input,std::ostream &log);
bool shortcut_enabled() noexcept;
void on_frame();
void report(std::ostream &log);
}
}
