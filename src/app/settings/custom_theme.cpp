// Custom, imported and installed themes are removed: AMOLED black is the only look and accessibility preferences
// (chat text size, saturation) publish it directly (theme_publication.cpp). These entry points remain so the settings
// pages compile and report a settled, empty theme state.
#include "custom_theme.hpp"
#include "../shell/state.hpp"
#include "maicord/core/win32_kernel.hpp"

namespace maicord::app_detail {

bool application_custom_theme_initialize() noexcept { return true; }
HANDLE application_custom_theme_notification() noexcept { return nullptr; }
HANDLE application_custom_theme_watch_notification() noexcept { return nullptr; }
void application_custom_theme_watch_signaled(HANDLE) noexcept {}
u32 application_custom_theme_wait_timeout(u64) noexcept { return INFINITE; }
void application_custom_theme_poll() noexcept {}
bool application_custom_theme_synchronize() noexcept { return true; }
bool application_custom_theme_release(u32) noexcept { return true; }

const ClientThemeDocument* application_custom_theme_document() noexcept { return nullptr; }
ApplicationCustomThemeView application_custom_theme_view() noexcept {
    return {utf8_literal("AMOLED"), {}, {}, 0, false, false, false, false, false, false};
}
bool application_custom_theme_action(ApplicationCustomThemeAction) noexcept { return false; }
void application_custom_theme_cancel_interaction() noexcept {}
ConstSlice<ClientThemeCatalogEntry> application_custom_theme_installed() noexcept { return {}; }
u32 application_custom_theme_installed_active() noexcept { return ~0u; }
bool application_custom_theme_apply_installed(u32, bool) noexcept { return false; }
bool application_custom_theme_remove_installed(u32) noexcept { return false; }
bool application_custom_theme_offer(const ClientThemeDocument&) noexcept { return false; }
void application_custom_theme_rescan() noexcept {}
bool application_custom_theme_use_builtin() noexcept {
    g_app.preferences.theme = g_app.preferences.builtin_theme;
    return application_custom_theme_preferences_changed(true, true);
}
bool application_custom_theme_preferences_changed(bool, bool) noexcept {
    application_theme_follow_preferences();
    return true;
}
bool application_custom_theme_edit_background(const BackgroundTheme&) noexcept { return false; }
bool application_custom_theme_snapshot(ClientThemeStorageSnapshot*) noexcept { return false; }
bool application_custom_theme_restore(const ClientThemeStorageSnapshot&) noexcept { return false; }

}
