#pragma once

#include "maicord/core/base.hpp"

namespace maicord {

// Auto Deep Sleep: while the window is hidden or minimized, enter Deep Sleep after the chosen number of minutes
// without input. The timer starts when the window becomes hidden (the user's input that hides it counts as the
// last input), restarts on any input while hidden, and is cancelled when the window is shown again. A wake from
// Deep Sleep waits for the window to be shown once before it can arm again.
inline constexpr u32 kAutoDeepSleepMaximumMinutes = 60;
inline constexpr u64 kAutoDeepSleepMinuteMs = 60'000;
// While the window is hidden, a changed frame repaints at most once per second. A hidden window with no change
// repaints nothing.
inline constexpr u32 kHiddenFrameIntervalMs = 1'000;
// Deep Sleep waits with no deadline timer (Windows INFINITE): only handles, tray/RPC messages or quit wake it.
inline constexpr u32 kDeepSleepWaitTimeoutMs = 0xFFFF'FFFFu;

struct AutoDeepSleepPolicy {
    bool hidden;
    bool wait_for_show;
    u64 reference_ms; // monotonic ms of the hide or the last input while hidden
};

constexpr u32 auto_deep_sleep_clamp_minutes(u32 minutes) noexcept {
    return minutes >= 1 && minutes <= kAutoDeepSleepMaximumMinutes ? minutes : 1;
}

constexpr u64 auto_deep_sleep_delay_ms(u32 minutes) noexcept {
    return static_cast<u64>(auto_deep_sleep_clamp_minutes(minutes)) * kAutoDeepSleepMinuteMs;
}

// Observes the window's shown state `shown` at `now_ms`. Hiding starts the timer; showing clears it. After a Deep
// Sleep wake, a still hidden window stays inactive until it is shown at least once.
inline void auto_deep_sleep_observe(AutoDeepSleepPolicy& policy, bool shown, u64 now_ms) noexcept {
    if (shown) {
        policy = {};
        return;
    }
    if (policy.wait_for_show) return;
    if (!policy.hidden) {
        policy.hidden = true;
        policy.reference_ms = now_ms;
    }
}

// Input while hidden restarts the timer; input while shown changes nothing (there is no timer while shown).
inline void auto_deep_sleep_input(AutoDeepSleepPolicy& policy, bool shown, u64 now_ms) noexcept {
    if (shown || policy.wait_for_show) return;
    policy.hidden = true;
    policy.reference_ms = now_ms;
}

// Leaves Deep Sleep: the timer stays off until the window is shown once, so a wake hidden window never re-sleeps
// before its reveal arrives.
inline void auto_deep_sleep_wait_shown(AutoDeepSleepPolicy& policy) noexcept {
    policy = {};
    policy.wait_for_show = true;
}

// Monotonic ms when the timer expires, or zero when Auto Deep Sleep is off or the window is shown. A value at or
// before now_ms means the timer is due.
inline u64 auto_deep_sleep_deadline(const AutoDeepSleepPolicy& policy, bool enabled, u32 minutes, u64 now_ms) noexcept {
    (void)now_ms;
    if (!enabled || !policy.hidden || policy.wait_for_show) return 0;
    const u64 delay = auto_deep_sleep_delay_ms(minutes);
    const u64 reference = policy.reference_ms;
    return reference > ~u64{0} - delay ? ~u64{0} : reference + delay;
}

inline bool auto_deep_sleep_due(const AutoDeepSleepPolicy& policy, bool enabled, u32 minutes, u64 now_ms) noexcept {
    const u64 deadline = auto_deep_sleep_deadline(policy, enabled, minutes, now_ms);
    return deadline != 0 && now_ms >= deadline;
}

// Hidden-window frame pacing: when hidden, one frame per second at most; shown windows keep their normal
// on-demand flow. Returns the next monotonic ms the hidden window should present, or zero if none is needed.
inline u64 hidden_frame_deadline(bool shown, bool frame_pending, u64 last_present_ms, u64 now_ms) noexcept {
    if (shown || !frame_pending) return 0;
    if (!last_present_ms) return now_ms ? now_ms : 1;
    const u64 due = last_present_ms + kHiddenFrameIntervalMs;
    if (due <= now_ms) return now_ms ? now_ms : 1;
    return due;
}

inline bool hidden_frame_allowed(bool shown, bool frame_pending, u64 last_present_ms, u64 now_ms) noexcept {
    if (!frame_pending) return false;
    if (shown) return true;
    return !last_present_ms || now_ms >= last_present_ms + kHiddenFrameIntervalMs;
}

} // namespace maicord
