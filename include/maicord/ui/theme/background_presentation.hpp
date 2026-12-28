#pragma once
#include "maicord/ui/theme/theme.hpp"
#include "maicord/core/memory.hpp"

namespace maicord {
inline float ui_background_luminance(Color color) noexcept {
    return .2126f * color.red * color.red + .7152f * color.green * color.green +
           .0722f * color.blue * color.blue;
}
enum class UiBackgroundTier : u8 { chat, lowest, lower, low, high, higher, highest, app_frame = higher };
// AMOLED black is flat: there are no background gradients, so every surface keeps its own fill.
inline bool ui_background_active(const Theme&) noexcept { return false; }
inline float ui_background_tier_opacity(const Theme&, UiBackgroundTier) noexcept { return 1.f; }
inline bool ui_background_palette(const Theme&, Color* colors) noexcept {
    for (u32 i = 0; i < 5; ++i) reset_value(&colors[i]);
    return false;
}
inline Color ui_background_canvas_color(const Theme&, Color plate) noexcept { return plate; }
inline Color ui_background_surface_color(const Theme&, const Color& color, float) noexcept { return color; }
inline Color ui_background_hover_color(const Theme&, const Color& color, float = .20f) noexcept { return color; }
inline Color ui_background_line_color(const Theme& theme) noexcept { return theme.interactive_hover; }
inline Color ui_separator_color(const Theme& theme) noexcept { return theme.tokens.border.subtle; }
inline Color ui_background_muted_text_color(const Theme& theme) noexcept { return theme.text_secondary; }
} // namespace maicord
