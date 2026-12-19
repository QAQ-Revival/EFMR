#pragma once
#include "script/key_latch.h"
#include <windows.h>
#include <iosfwd>

namespace ef::vk {
// Samples the inputs that chords read, both at each frame and on a polling
// thread in between, so a press shorter than a frame is not lost.
// Render thread only, under rt->guard.
KeyFrame &sample_keys(HWND window,bool focused,const FrameworkKeys &shortcuts,std::ostream &log);
// A new device starts with every input released.
void reset_keys();
}
