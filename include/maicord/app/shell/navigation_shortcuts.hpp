#pragma once

#include "maicord/ui/layout/list_navigation.hpp"

namespace maicord {

struct NavigationView;

struct NavigationTarget { u64 id; u32 index; bool guild; bool home; };

// Keyboard focus movement between the rail and channel rows (keyboard accessibility, not app shortcuts).
NavigationTarget navigation_focus_target(const NavigationView& view, bool guild,
                                         u64 focused_id, UiListMove move) noexcept;

}
