#pragma once
#include "maicord/ui/core/input_router.hpp"

#include "maicord/platform/window/event.hpp"

namespace maicord::app_detail {
// Keyboard shortcuts, custom keybinds and the shortcuts overlay are removed: the client is mouse only. The hooks stay
// as inline no-ops while the remaining call sites are retired.
inline bool application_custom_keybind_input(UiInputKind, u32, bool) noexcept { return false; }
inline bool application_custom_keybind_button(const WindowEvent&) noexcept { return false; }
inline bool application_shortcuts_pump() noexcept { return false; }
inline bool application_shortcuts_overlay_active() noexcept { return false; }
inline bool application_shortcuts_overlay_input(UiInputKind, u32, bool) noexcept { return false; }
inline bool application_shortcuts_overlay_window_event(const WindowEvent&) noexcept { return false; }
inline void application_shortcuts_overlay_synchronize() noexcept {}
inline void application_shortcuts_overlay_release() noexcept {}
}
