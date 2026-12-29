#include "maicord/app/shell/auto_deep_sleep_policy.hpp"
#include "maicord/app/settings/client_preferences.hpp"
#include "state.hpp"
#include "window_state.hpp"

namespace maicord::app_detail {

static_assert(kAutoDeepSleepMaximumMinutes == kClientPreferencesAutoDeepSleepMaximumMinutes);

void application_auto_deep_sleep_synchronize(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    const bool shown = application_window_shown();
    auto_deep_sleep_observe(g_app.auto_deep_sleep, shown, now_ms);
    if (shown) g_app.hidden_frame_last_present_ms = 0;
}

void application_auto_deep_sleep_note_input(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    auto_deep_sleep_input(g_app.auto_deep_sleep, application_window_shown(), now_ms);
}

void application_auto_deep_sleep_settings_changed(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    // A new delay or a turned-on timer counts from now, so a hidden window gets the full new delay.
    auto_deep_sleep_input(g_app.auto_deep_sleep, application_window_shown(), now_ms);
}

u64 application_auto_deep_sleep_next_wake(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return 0;
    application_auto_deep_sleep_synchronize(now_ms);
    return auto_deep_sleep_deadline(g_app.auto_deep_sleep, g_app.preferences.auto_deep_sleep,
                                    g_app.preferences.auto_deep_sleep_minutes, now_ms);
}

bool application_auto_deep_sleep_tick(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return false;
    const bool shown = application_window_shown();
    auto_deep_sleep_observe(g_app.auto_deep_sleep, shown, now_ms);
    if (shown) {
        g_app.hidden_frame_last_present_ms = 0;
        return false;
    }
    if (!auto_deep_sleep_due(g_app.auto_deep_sleep, g_app.preferences.auto_deep_sleep,
                             g_app.preferences.auto_deep_sleep_minutes, now_ms))
        return false;
    application_deep_sleep_enter();
    return g_app.deep_sleep_active;
}

u64 application_hidden_frame_next_wake(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return 0;
    const bool shown = application_window_shown();
    if (shown) return 0;
    return hidden_frame_deadline(shown, g_app.frame_pending, g_app.hidden_frame_last_present_ms, now_ms);
}

bool application_hidden_frame_allowed(u64 now_ms) noexcept {
    const bool shown = application_window_shown();
    return hidden_frame_allowed(shown, g_app.frame_pending, g_app.hidden_frame_last_present_ms, now_ms);
}

void application_hidden_frame_presented(u64 now_ms) noexcept {
    g_app.hidden_frame_last_present_ms = now_ms ? now_ms : 1;
}

} // namespace maicord::app_detail
