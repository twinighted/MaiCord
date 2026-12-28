#include "maicord/ui/shell/shortcuts_scene.hpp"

namespace maicord {
// The keyboard shortcuts overlay is removed: the client is mouse only. The renderer's dormant surface hooks stay inert.
bool ui_shortcuts_scene_current(const UiShortcutsScene& s) noexcept { return s.active; }
bool ui_shortcuts_scene_paint(const UiShortcutsScene&, const Theme&, PaintStream*) noexcept { return false; }
bool ui_shortcuts_scene_text_output(const UiShortcutsScene&, const Theme&, UiTextOutput*) noexcept { return false; }
}
