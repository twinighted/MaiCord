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
// The one theme: AMOLED black, with the chosen accent colour (Appearance > Accent color) applied before the
// semantic tokens resolve so buttons, highlights, links, selection and badges follow it.
__declspec(noinline) inline Theme client_theme_projection(const ClientPreferences& preferences) noexcept {
    Theme theme = ui_theme_amoled();
    const u8 accent = client_preferences_accent(preferences);
    if (accent && accent < kClientAccentCount) {
        theme.accent = color_from_rgb24(kClientAccentColors[accent]);
        ui_theme_tokens_resolve(&theme, nullptr);
    }
    theme.brand_marks = true;
    // A background effect (stars/comets) can still play over the flat black canvas; the gradient colours never do.
    if (background_theme_valid(preferences.gradient) && preferences.gradient.effect != BackgroundEffect::none) {
        reset_value(&theme.background);
        theme.background.effect = preferences.gradient.effect;
        theme.background.speed = preferences.gradient.speed;
        theme.background.strength = preferences.gradient.strength;
        theme.background.density = preferences.gradient.density;
    }
    return theme;
}
}
