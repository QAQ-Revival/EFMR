#pragma once
#include <filesystem>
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
// Four weather channels on each member's material. The game's own writes to a
// held channel carry the override instead (SetFloatToCustomPerDraw of the
// material controller), so the two never alternate. Restore only verified
// overrides.
// configure, sample, on_frame and report run on the render thread.
void configure(const std::filesystem::path &base,const Scripts &scripts,std::ostream &log);
void sample(const Frame &input,std::ostream &log);
bool shortcut_enabled() noexcept;
// The outline switch as outline_key last left it.
bool outline_shown() noexcept;
void on_frame();
void report(std::ostream &log);
}
}
