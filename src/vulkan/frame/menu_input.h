#pragma once
#include "menu/controller.h"
#include <windows.h>
#include <iosfwd>
#include <span>

namespace ef::vk {
// Keeps mouse input on native menu widgets from reaching the game. Called
// once per Present, caller holds rt->guard. The window is the focused game
// window or null; the region holds the widget rectangles drawn this frame in
// normalized client coordinates. A non-empty region subclasses the window
// from its own thread; an empty one removes the subclass once no menu press
// is outstanding. Logs attach, detach and failures.
void filter_menu_input(HWND window,std::span<const menu::Rect> region,bool gamepad,std::ostream &log);
bool menu_mouse_activity();
} // namespace ef::vk
