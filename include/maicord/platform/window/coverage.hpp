#pragma once

#include "maicord/core/base.hpp"

namespace maicord {

// The coverage decision of the window backend, separated from Win32 so tests can drive it without a
// desktop. A visible, non-minimized window is covered when the foreground root window (not the window
// itself and not an owned window of it) covers its whole rectangle, or when every sample point of its
// 5x5 inset grid belongs to another top-level window (not this window and not an owned window of it).

struct CoverageRect {
    i32 left;
    i32 top;
    i32 right;
    i32 bottom;
};

inline constexpr u32 kCoverageGridAxis = 5;
inline constexpr u32 kCoverageGridSamples = kCoverageGridAxis * kCoverageGridAxis;

struct CoveragePoint {
    i32 x;
    i32 y;
};

// Sample point `index` (row-major) of the 5x5 grid inset from the window rectangle.
constexpr CoveragePoint coverage_grid_point(CoverageRect rect, u32 index) noexcept {
    static constexpr i32 kFractions[kCoverageGridAxis]{5, 27, 50, 73, 95};
    if (index >= kCoverageGridSamples) return {0, 0};
    const i32 width = rect.right - rect.left;
    const i32 height = rect.bottom - rect.top;
    const i32 fx = kFractions[index % kCoverageGridAxis];
    const i32 fy = kFractions[index / kCoverageGridAxis];
    return {rect.left + width * fx / 100, rect.top + height * fy / 100};
}

enum class CoveragePointOwner : u8 { none, self, other };

struct CoverageProbe {
    bool window_visible;
    bool window_minimized;
    bool window_rect_valid;
    CoverageRect window_rect;
    bool foreground_present;
    bool foreground_is_window;
    bool foreground_root_valid;
    bool foreground_root_is_window;
    bool foreground_root_visible;
    bool foreground_root_minimized;
    bool foreground_root_owned_by_window;
    bool foreground_root_rect_valid;
    CoverageRect foreground_root_rect;
    CoveragePointOwner points[kCoverageGridSamples];
};

constexpr bool coverage_rect_covers(CoverageRect outer, CoverageRect inner) noexcept {
    return outer.left <= inner.left && outer.top <= inner.top && outer.right >= inner.right &&
           outer.bottom >= inner.bottom;
}

constexpr bool window_coverage_decision(const CoverageProbe& probe) noexcept {
    if (!probe.window_visible || probe.window_minimized || !probe.window_rect_valid) return false;
    if (probe.window_rect.right <= probe.window_rect.left || probe.window_rect.bottom <= probe.window_rect.top)
        return false;
    if (probe.foreground_present && probe.foreground_is_window) return false;
    if (probe.foreground_present && !probe.foreground_is_window && probe.foreground_root_valid &&
        !probe.foreground_root_is_window && !probe.foreground_root_owned_by_window &&
        probe.foreground_root_visible && !probe.foreground_root_minimized && probe.foreground_root_rect_valid &&
        coverage_rect_covers(probe.foreground_root_rect, probe.window_rect))
        return true;
    for (u32 index = 0; index < kCoverageGridSamples; ++index)
        if (probe.points[index] != CoveragePointOwner::other) return false;
    return true;
}

}
