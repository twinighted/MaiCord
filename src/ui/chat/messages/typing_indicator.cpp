#include "maicord/ui/chat/messages/typing_indicator.hpp"

namespace maicord {
u16 ui_typing_dots_phase(u64 now_ms, bool animate) noexcept {
    static_cast<void>(now_ms);
    static_cast<void>(animate);
    // No animation anywhere: the dots always hold the resting full-size pose.
    return kUiTypingDotsRest;
}
void ui_typing_dot_pose(u32 index, u16 phase, float* scale, float* opacity) noexcept {
    static_cast<void>(index);
    static_cast<void>(phase);
    *scale = *opacity = 1;
}
UiRect ui_typing_dots_row(UiRect row) noexcept {
    const float left = row.left + kUiTypingDotsInset;
    return {left, row.top, left + kUiTypingDotsWidth, row.bottom};
}
void ui_typing_dots_quads(const UiRect& row_view, const Color& color_view, u16 phase, PaintQuad output[kUiTypingDotCount]) noexcept {
    const UiRect row = row_view; // the quads are written below
    const Color color = color_view;
    static_cast<void>(phase);
    const float middle = (row.top + row.bottom) * .5f;
    for (u32 i = 0; i < kUiTypingDotCount; ++i) {
        const float cx = row.left + kUiTypingDotSize * .5f + static_cast<float>(i) * kUiTypingDotPitch;
        const float half = kUiTypingDotSize * .5f;
        const UiRect r{cx - half, middle - half, cx + half, middle + half};
        const float radius = minimum(r.right - r.left, r.bottom - r.top) * .5f;
        output[i] = {r.left, r.top, r.right, r.bottom, color, color, radius, 0, 0, 0};
    }
}
bool ui_typing_dots_paint(PaintStream* paint, const UiRect& row, const Color& color, u16 phase) noexcept {
    PaintQuad quads[kUiTypingDotCount];
    ui_typing_dots_quads(row, color, phase, quads);
    for (const auto& q : quads)
        if (!paint_stream_push_rounded(paint, q.left, q.top, q.right, q.bottom, q.fill, q.radius))
            return false;
    return true;
}
bool ui_typing_dots_clock_tick(UiTypingDotsClock* clock, u64 now_ms, bool visible, bool animate) noexcept {
    static_cast<void>(now_ms);
    static_cast<void>(animate);
    const u16 phase = kUiTypingDotsRest;
    const bool changed = visible && (!clock->visible || clock->phase != phase);
    clock->phase = phase;
    clock->visible = visible;
    clock->wake_ms = 0;
    return changed;
}
bool ui_typing_dots_clock_due(const UiTypingDotsClock& clock, u64 now_ms) noexcept {
    static_cast<void>(clock);
    static_cast<void>(now_ms);
    return false;
}
} // namespace maicord
