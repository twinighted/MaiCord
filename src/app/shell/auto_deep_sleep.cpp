#include "maicord/app/shell/auto_deep_sleep_policy.hpp"
#include "maicord/app/settings/client_preferences.hpp"
#include "state.hpp"
#include "window_state.hpp"

namespace maicord::app_detail {

static_assert(kAutoDeepSleepMaximumMinutes == kClientPreferencesAutoDeepSleepMaximumMinutes);

void application_auto_deep_sleep_synchronize(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    auto_deep_sleep_observe(g_app.auto_deep_sleep, application_window_presenting(), now_ms);
}

void application_auto_deep_sleep_note_input(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    auto_deep_sleep_input(g_app.auto_deep_sleep, application_window_presenting(), now_ms);
}

void application_auto_deep_sleep_settings_changed(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    // A new delay or a turned-on timer counts from now, so a hidden window gets the full new delay.
    auto_deep_sleep_input(g_app.auto_deep_sleep, application_window_presenting(), now_ms);
}

u64 application_auto_deep_sleep_next_wake(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return 0;
    application_auto_deep_sleep_synchronize(now_ms);
    return auto_deep_sleep_deadline(g_app.auto_deep_sleep, g_app.preferences.auto_deep_sleep,
                                    g_app.preferences.auto_deep_sleep_minutes, now_ms);
}

bool application_auto_deep_sleep_tick(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return false;
    const bool presenting = application_window_presenting();
    auto_deep_sleep_observe(g_app.auto_deep_sleep, presenting, now_ms);
    if (presenting) return false;
    if (!auto_deep_sleep_due(g_app.auto_deep_sleep, g_app.preferences.auto_deep_sleep,
                             g_app.preferences.auto_deep_sleep_minutes, now_ms))
        return false;
    application_deep_sleep_enter();
    return g_app.deep_sleep_active;
}

}
