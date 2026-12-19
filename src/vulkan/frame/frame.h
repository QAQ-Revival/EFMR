#pragma once
#include <cstdint>

namespace ef::vk {
void sample_focus(uint64_t now);
void end_frame(char boundary);
void reload_scripts(bool pressed);
void log_frame();
} // namespace ef::vk
