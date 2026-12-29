#pragma once

#include "maicord/core/base.hpp"
#include "maicord/core/deadline.hpp"

namespace maicord {

// One caret blink policy for every text module. A caret is visible while active; a finite interval blinks it
// (arm starts visible and sets the next deadline), and an interval of 0 or INFINITE keeps it solid.
inline u32 caret_blink_interval(u32 configured_ms) noexcept {
    return configured_ms != 0 && configured_ms != kInfiniteWaitMilliseconds ? configured_ms : 0;
}

inline void caret_blink_arm(bool& visible, u64& deadline, bool active, u64 now_ms, u32 configured_ms) noexcept {
    visible = active;
    const u32 interval = caret_blink_interval(configured_ms);
    deadline = active && interval ? deadline_after(now_ms, interval) : 0;
}

// Clears the state and returns whether the caret was visible; callers repaint only then, so disarming an
// already hidden caret (with or without a stale deadline) draws nothing.
inline bool caret_blink_disarm(bool& visible, u64& deadline) noexcept {
    const bool was_visible = visible;
    visible = false;
    deadline = 0;
    return was_visible;
}

// Advances one tick. Returns true only when the caret's visibility changed, so an inactive or hidden caret
// never requests a repaint.
inline bool caret_blink_update(bool& visible, u64& deadline, bool active, u64 now_ms, u32 configured_ms) noexcept {
    if (!active) return caret_blink_disarm(visible, deadline);
    const u32 interval = caret_blink_interval(configured_ms);
    if (!interval) {
        const bool changed = !visible;
        visible = true;
        deadline = 0;
        return changed;
    }
    if (!deadline) {
        const bool changed = !visible;
        visible = true;
        deadline = deadline_after(now_ms, interval);
        return changed;
    }
    if (now_ms < deadline) return false;
    visible = !visible;
    deadline = deadline_after(now_ms, interval);
    return true;
}

}
