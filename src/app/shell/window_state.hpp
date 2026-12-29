#pragma once

#include "maicord/core/base.hpp"
#include "maicord/platform/desktop/integration.hpp"
#include "maicord/platform/window/window.hpp"

namespace maicord::app_detail {

// StateFlag state_covered: the window system reports the main window as fully covered by another top-level window.
inline constexpr u32 kApplicationWindowStateCovered = 1u << 8;

// The main window's show state, activation, keyboard focus, DPI and client
// size, kept by the sink from the events that change them (state_changed,
// activation_changed, focus_changed, scale_changed) so decisions read a flag
// instead of querying the window system.
struct ApplicationWindowState {
    bool minimized;
    bool visible;
    // Visible, not minimized, and another top-level window fully covers it: nothing drawn can be seen.
    bool covered;
    bool foreground;
    bool keyboard_focus;
    // Zero until first queried; then the value of the last scale_changed.
    u32 dpi;
    i32 client_width;
    i32 client_height;
    // clock_monotonic_milliseconds() when the window last lost the activation.
    u64 deactivated_ms;
};
inline ApplicationWindowState g_window_state{};

// Reads the show state `state` (StateFlag bits, as window_state or a state_changed event reports them) a position
// change (show, hide, minimize, restore, move, resize) left, and the client size when `state` has state_geometry.
inline void application_window_observe_position(Window window, u32 state) noexcept {
    g_window_state.minimized = (state & state_minimized) != 0;
    g_window_state.visible = (state & state_visible) != 0;
    g_window_state.covered = (state & kApplicationWindowStateCovered) != 0 && g_window_state.visible &&
                             !g_window_state.minimized;
    if (!(state & state_geometry)) return;
    const WindowMetrics client = window_metrics(window);
    g_window_state.client_width = static_cast<i32>(client.width_px);
    g_window_state.client_height = static_cast<i32>(client.height_px);
}

inline void application_window_observe_activation(bool gained, u64 now_ms) noexcept {
    g_window_state.foreground = gained;
    if (!gained) g_window_state.deactivated_ms = now_ms;
}

// The single "a frame can be seen" predicate: visible, not minimized, and not fully covered. Hidden, minimized and
// covered windows take the same pause path: they do not present, trim glyphs, wake visual timers or release media
// early; they draw the pending state when they present again. The account, gateway and app state keep running.
inline bool application_window_presenting() noexcept {
    return g_window_state.visible && !g_window_state.minimized && !g_window_state.covered;
}
// Runs the one pause/resume transition after the state changed. `was_shown` is the old visible-and-unminimized
// state (presenting or covered); `was_presenting` is the old presenting predicate. Entering a pause trims the
// working set and holds animations; leaving it asks for a repaint, rescans media released while paused, and resumes
// animations. Every event and live-state path uses this so hidden, minimized and covered take the same path.
void application_window_presenting_synchronize(bool was_presenting, bool was_shown) noexcept;
inline bool application_window_foreground() noexcept { return g_window_state.foreground; }
inline bool application_window_keyboard_focus() noexcept { return g_window_state.keyboard_focus; }
// Window focus as the official client sees it (its WINDOW_FOCUS state): a
// background, minimized or tray-hidden window is unfocused.
inline bool application_window_focused() noexcept {
    return g_window_state.foreground && application_window_presenting();
}
// What a click on the notification-area icon at `now_ms` does to this window (desktop_tray_click).
inline DesktopTrayClick application_window_tray_click(bool tray_visible, u64 now_ms) noexcept {
    return desktop_tray_click(tray_visible, g_window_state.visible, g_window_state.minimized, g_window_state.foreground,
                              now_ms - g_window_state.deactivated_ms);
}
// The window's DPI; zero while the system cannot tell.
inline u32 application_window_dpi(Window window) noexcept {
    if (!g_window_state.dpi && window) g_window_state.dpi = window_metrics(window).dpi;
    return g_window_state.dpi;
}

}
