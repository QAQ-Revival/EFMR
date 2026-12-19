#pragma once
#include <cstdint>

namespace ef::vk {
void sample_focus(uint64_t now);
void end_frame(char boundary);
// pressed: the reload key is down. requested: the control pipe asks for a reload.
void reload_scripts(bool pressed,bool requested);
void log_frame();
} // namespace ef::vk
