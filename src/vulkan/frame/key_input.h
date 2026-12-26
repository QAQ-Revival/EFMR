#pragma once
#include "script/key_latch.h"
#include <windows.h>
#include <iosfwd>

namespace ef::vk {
// Consume latched presses, including taps between frames. Only the polling
// thread talks to controllers. Frames read its cached buttons.
// Render thread only, under rt->guard.
KeyFrame &sample_keys(HWND window,bool focused,const FrameworkKeys &shortcuts,std::ostream &log);
// A new device starts with every input released.
void reset_keys();
}
