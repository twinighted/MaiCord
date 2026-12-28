#include "../shell/state.hpp"
#include "custom_theme.hpp"
#include "theme_publication.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/scratch_pages.hpp"
#include "maicord/render/d3d11/renderer.hpp"
#if defined(__ANDROID__)
#include "../android/system_settings.hpp"
#endif

namespace maicord::app_detail {
namespace {
// Publishes AMOLED black with the chosen accent. Custom themes, gradients and theme glides are removed.
bool publish() noexcept {
    auto& publication = theme_publication;
    if (publication.publishing) return false;
    publication.publishing = true;
    struct EndPublication {
        bool& flag;
        ~EndPublication() noexcept { flag = false; }
    } end{publication.publishing};

    Theme palette = client_theme_projection(g_app.preferences);
    theme_desaturate(&palette, 100u - g_app.preferences.desaturation);
    // Imported serialized documents cannot transfer any runtime style pointer.
    palette.styles = nullptr;
    palette.style_revision = 0;
    static constexpr UiThemeTypography default_typography{};
    static constexpr UiThemeIcons default_icons{};
    // Accessibility's Text size in chat sizes chat text only; the theme's body size stays the interface's. Unset (0),
    // or the size the theme already has, follows the body size.
    UiThemeTypography typography = default_typography;
    const u8 font_size = g_app.preferences.chat_font_size;
    typography.chat_size = font_size == typography.body_size ? 0.f : font_size;
#if defined(__ANDROID__)
    // The device's font size scales the interface's text and the chat's, as sp do (system_settings.hpp); a scaled body
    // size has a styles bank of its own, as a chat size has.
    const float text_scale = application_android_text_scale();
    typography.body_size = android_scaled_text(typography.body_size, text_scale);
    typography.chat_size = android_scaled_text(typography.chat_size, text_scale);
    const bool scaled = text_scale != 1;
    // The touch shell's menu rows and controls are at least a touch target high.
    const UiThemeMetrics metrics = ui_touch_theme_metrics(kUiThemeMetricsDefault);
#else
    constexpr bool scaled = false;
    const UiThemeMetrics& metrics = kUiThemeMetricsDefault;
#endif
    // Read before the commit below overwrites the published bank.
    const UiThemeMetrics& previous = publication.styles ? publication.styles->metrics : kUiThemeMetricsDefault;
    const float previous_sidebar_width = previous.shell_sidebar_width,
                previous_member_width = previous.shell_member_width;
    UiResolvedThemeStyles candidate;
    if (publication.styles) copy_value(&candidate, *publication.styles);
    else reset_value(&candidate);
    UiThemeStylesResult styles_result{};
    if (publication.styles || typography.chat_size || scaled || kUiTouchShell) {
        styles_result = ui_theme_styles_apply(&candidate, typography, metrics);
        if (!styles_result.ok()) return false;
        if (!bytes_equal(&candidate.icons, &default_icons, sizeof(default_icons)) ||
            !bytes_equal(&candidate.settings, &kUiThemeSettingsDefault, sizeof(kUiThemeSettingsDefault))) {
            candidate.icons = default_icons;
            candidate.settings = kUiThemeSettingsDefault;
            candidate.revision = candidate.revision == ~0u ? 1 : candidate.revision + 1;
            candidate.paint_revision = candidate.paint_revision == ~0u ? 1 : candidate.paint_revision + 1;
            styles_result.changes |= ui_theme_style_paint;
        }
    }
    auto* destination = publication.styles;
    bool allocated = false;
    if ((typography.chat_size || scaled) && !destination) {
        destination = static_cast<UiResolvedThemeStyles*>(commit_pages(sizeof(UiResolvedThemeStyles)));
        if (!destination) return false;
        allocated = true;
    }
    // Every fallible operation finishes while the published palette/bank and renderer remain intact.
    RendererTypographyCandidate fonts{};
    const u32 previous_typography = renderer_typography_revision(g_app.renderer);
    if (!renderer_prepare_typography(&g_app.renderer, typography, &fonts) ||
        !renderer_commit_typography(&g_app.renderer, &fonts)) {
        renderer_discard_typography(&fonts);
        if (allocated) pages_release(destination);
        return false;
    }
    const bool typography_changed = previous_typography != renderer_typography_revision(g_app.renderer);
    const bool geometry_changed = (styles_result.changes & ui_theme_style_geometry) != 0;
    const bool foreground_changed = !publication.ready || !ui_theme_palette_equal(publication.theme(), palette) ||
                                    publication.theme().brand_marks != palette.brand_marks;
    const bool background_changed = !publication.ready;

    if (destination) copy_bytes(destination, &candidate, sizeof(candidate));
    publication.styles = destination;
    publication.set_theme(palette, g_app.preferences);
    publication.custom = false;
    publication.scheduled = false;
    publication.ease_ms = 0;
    if (geometry_changed) {
        if (!g_app.channel_pane_width || g_app.channel_pane_width == previous_sidebar_width)
            g_app.channel_pane_width = metrics.shell_sidebar_width;
        if (!g_app.member_pane_width || g_app.member_pane_width == previous_member_width)
            g_app.member_pane_width = metrics.shell_member_width;
    }
    if (typography_changed || styles_result.changed() || foreground_changed || background_changed) {
        (void)application_refresh_theme_consumers(typography_changed, geometry_changed);
        application_request_frame();
    }
    return true;
}
} // namespace

u64 application_theme_schedule_wake() noexcept { return 0; }
bool application_theme_transition_active() noexcept { return false; }
void application_theme_schedule_tick(u64, bool) noexcept {}
bool application_custom_theme_publish(const ClientThemeDocument*, bool) noexcept { return publish(); }
bool application_theme_accessibility_refresh() noexcept { return publish(); }

}
