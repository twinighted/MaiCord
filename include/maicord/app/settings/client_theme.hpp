#pragma once
#include "maicord/app/settings/client_preferences.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/ui/theme/background_color_math.hpp"
#include "maicord/ui/theme/styles.hpp"

namespace maicord {
// AMOLED black is the only theme: no light, dark or gradient themes remain.
constexpr bool client_theme_gradient(ClientTheme) noexcept { return false; }
// Kept for callers that still ask for a theme swatch: a flat, empty descriptor.
__declspec(noinline) inline BackgroundTheme client_theme_gradient_background(ClientTheme,
                                                                            const BackgroundTheme&) noexcept {
    return {};
}
// The one theme: AMOLED black with the fixed pink accent applied before the semantic tokens resolve, so buttons,
// highlights, links, selection and badges follow it. No theme choice, accent choice, gradient or background effect.
__declspec(noinline) inline Theme client_theme_projection(const ClientPreferences&) noexcept {
    Theme theme = ui_theme_amoled();
    theme.accent = color_from_rgb24(kClientAccentColors[kClientAccentFixed]);
    ui_theme_tokens_resolve(&theme, nullptr);
    theme.brand_marks = true;
    return theme;
}
}
