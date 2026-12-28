#pragma once
#include "maicord/protocol/gateway/client_status.hpp"
#include "maicord/ui/core/paint.hpp"
namespace maicord {
enum class UiPresence : u8 { unknown, online, idle, busy, offline };

// Phone-shaped status for a user online on mobile only; replaces the online
// dot for other users.
constexpr bool ui_presence_mobile(UiPresence status, u8 client_status) noexcept {
    return status == UiPresence::online && client_status_mobile_online(client_status);
}

// Phone geometry for a status dot of extent s: the body keeps the dot's width
// and bottom-right corner and is 1.5s tall. The cutout grows the body by the
// avatar ring width, with corners 0.2 of its height.
struct UiMobilePresenceGeometry {
    UiRect cutout;
    float cutout_radius;
    UiRect body;
    float body_radius;
    UiRect screen;
    UiRect button;
};
inline UiMobilePresenceGeometry ui_presence_mobile_geometry(const UiRect& dot, float ring) noexcept {
    const float s = minimum(ui_rect_width(dot), ui_rect_height(dot));
    UiMobilePresenceGeometry g{};
    g.body = {dot.right - s, dot.bottom - 1.5f * s, dot.right, dot.bottom};
    g.body_radius = .1875f * s;
    g.cutout = {g.body.left - ring, g.body.top - ring, g.body.right + ring, g.body.bottom + ring};
    g.cutout_radius = .2f * (1.5f * s + 2.f * ring);
    g.screen = {g.body.left + .125f * s, g.body.top + .25f * s, g.body.left + .875f * s, g.body.top + s};
    const float cx = g.body.left + .5f * s, cy = g.body.top + 1.25f * s, r = .125f * s;
    g.button = {cx - r, cy - r, cx + r, cy + r};
    return g;
}

inline bool ui_presence_paint(PaintStream* paint, const UiRect& r, UiPresence status, const Color& background,
                              const Theme& theme, bool mobile = false) noexcept {
    const float extent = minimum(ui_rect_width(r), ui_rect_height(r)), radius = extent * .5f;
    const auto& tokens = theme.tokens.status;
    if (mobile && status == UiPresence::online) {
        const auto g = ui_presence_mobile_geometry(r, 2.f);
        const float button = ui_rect_width(g.button) * .5f;
        return paint_stream_push_rounded(paint, g.cutout, background, g.cutout_radius) &&
               paint_stream_push_rounded(paint, g.body, tokens.online, g.body_radius) &&
               paint_stream_push(paint, g.screen, background) &&
               paint_stream_push_rounded(paint, g.button, background, button);
    }
    const Color color = status == UiPresence::online ? tokens.online
                        : status == UiPresence::idle ? tokens.idle
                        : status == UiPresence::busy ? tokens.dnd
                                                     : tokens.offline;
    if (!paint_stream_push_rounded_border(paint, r.left - 2, r.top - 2, r.right + 2, r.bottom + 2, color,
                                          background, radius + 2, 2))
        return false;
    if (status == UiPresence::busy)
        return paint_stream_push_line(paint, {r.left + extent * .25f, r.top + radius},
                                      {r.right - extent * .25f, r.top + radius},
                                      maximum(1.f, extent * .17f), background);
    if (status == UiPresence::idle)
        return paint_stream_push_rounded(paint, r.left - extent * .05f, r.top - extent * .05f,
                                         r.left + extent * .65f, r.top + extent * .65f, background,
                                         extent * .35f);
    if (status == UiPresence::offline || status == UiPresence::unknown)
        return paint_stream_push_rounded(paint, r.left + extent * .25f, r.top + extent * .25f,
                                         r.right - extent * .25f, r.bottom - extent * .25f, background,
                                         extent * .25f);
    return true;
}

// Device indicators: the platforms a user's presence reports active (desktop, mobile, web); embedded consoles
// are ignored. A row paints at most three small glyphs, right-aligned in the row (where Discord shows its phone).
inline constexpr u8 kUiDeviceDesktop = 1, kUiDeviceMobile = 2, kUiDeviceWeb = 4;
constexpr u8 ui_presence_device_mask(u8 client_status) noexcept {
    return static_cast<u8>((client_status_get(client_status, ClientPlatform::desktop) != ClientPlatformStatus::offline
                                ? kUiDeviceDesktop
                                : 0) |
                           (client_status_get(client_status, ClientPlatform::mobile) != ClientPlatformStatus::offline
                                ? kUiDeviceMobile
                                : 0) |
                           (client_status_get(client_status, ClientPlatform::web) != ClientPlatformStatus::offline
                                ? kUiDeviceWeb
                                : 0));
}
struct UiDeviceIndicatorGeometry {
    UiRect desktop, mobile, web;
    u8 count;
};
inline constexpr float kUiDeviceIndicatorSize = 12.0f, kUiDeviceIndicatorGap = 3.0f,
                       kUiDeviceIndicatorRightInset = 8.0f;
// Right-aligned, vertically centred glyph rectangles within `row`; count is zero when no platform is active.
inline UiDeviceIndicatorGeometry ui_device_indicator_geometry(const UiRect& row, u8 mask) noexcept {
    UiDeviceIndicatorGeometry g{};
    mask &= static_cast<u8>(kUiDeviceDesktop | kUiDeviceMobile | kUiDeviceWeb);
    for (u8 bit = 1; bit <= kUiDeviceWeb; bit = static_cast<u8>(bit << 1))
        if (mask & bit) ++g.count;
    if (!g.count || ui_rect_height(row) < kUiDeviceIndicatorSize ||
        ui_rect_width(row) < kUiDeviceIndicatorRightInset + kUiDeviceIndicatorSize) {
        g.count = 0;
        return g;
    }
    const float width = static_cast<float>(g.count) * kUiDeviceIndicatorSize +
                        static_cast<float>(g.count - 1) * kUiDeviceIndicatorGap;
    float left = row.right - kUiDeviceIndicatorRightInset - width;
    const float top = row.top + (ui_rect_height(row) - kUiDeviceIndicatorSize) * .5f;
    const auto take = [&]() noexcept {
        const UiRect r{left, top, left + kUiDeviceIndicatorSize, top + kUiDeviceIndicatorSize};
        left += kUiDeviceIndicatorSize + kUiDeviceIndicatorGap;
        return r;
    };
    if (mask & kUiDeviceDesktop) g.desktop = take();
    if (mask & kUiDeviceMobile) g.mobile = take();
    if (mask & kUiDeviceWeb) g.web = take();
    return g;
}
// Paints the active platforms' glyphs: a monitor, a phone and a globe. Nothing is pushed when none is active.
inline bool ui_device_indicator_paint(PaintStream* paint, const UiRect& row, u8 client_status, const Color& ink,
                                      const Color& background) noexcept {
    const auto g = ui_device_indicator_geometry(row, ui_presence_device_mask(client_status));
    if (!g.count) return true;
    const float s = kUiDeviceIndicatorSize, stroke = maximum(1.0f, s * .085f);
    if (g.desktop.right > g.desktop.left) {
        const float cx = (g.desktop.left + g.desktop.right) * .5f, screen_bottom = g.desktop.top + s * .62f;
        if (!paint_stream_push_rounded_border(paint, g.desktop.left, g.desktop.top, g.desktop.right, screen_bottom,
                                              background, ink, s * .12f, stroke) ||
            !paint_stream_push(paint, cx - s * .09f, screen_bottom, cx + s * .09f, g.desktop.top + s * .86f, ink) ||
            !paint_stream_push(paint, cx - s * .28f, g.desktop.top + s * .86f, cx + s * .28f,
                               g.desktop.top + s * .98f, ink))
            return false;
    }
    if (g.mobile.right > g.mobile.left) {
        const float cx = (g.mobile.left + g.mobile.right) * .5f, half = s * .28f;
        if (!paint_stream_push_rounded_border(paint, cx - half, g.mobile.top, cx + half, g.mobile.bottom, background,
                                              ink, s * .18f, stroke) ||
            !paint_stream_push(paint, cx - s * .07f, g.mobile.bottom - s * .22f, cx + s * .07f,
                               g.mobile.bottom - s * .11f, ink))
            return false;
    }
    if (g.web.right > g.web.left) {
        const float cx = (g.web.left + g.web.right) * .5f, cy = (g.web.top + g.web.bottom) * .5f;
        if (!paint_stream_push_rounded_border(paint, g.web, background, ink, s * .5f, stroke) ||
            !paint_stream_push_rounded_border(paint, cx - s * .22f, g.web.top, cx + s * .22f, g.web.bottom,
                                              background, ink, s * .22f, stroke * .8f) ||
            !paint_stream_push_line(paint, {g.web.left, cy}, {g.web.right, cy}, stroke * .8f, ink))
            return false;
    }
    return true;
}

// One device icon in a member's status badge place, coloured by the user's state: green online, yellow idle, red
// dnd, grey offline. The platform picks the glyph: monitor (desktop, the fallback when none is reported), phone
// (mobile) or globe (web). A small disc in `background` behind it keeps it legible over the avatar.
inline bool ui_presence_device_paint(PaintStream* paint, const UiRect& r, u8 client_status, UiPresence status,
                                     const Color& background, const Theme& theme) noexcept {
    const float s = minimum(ui_rect_width(r), ui_rect_height(r));
    if (!(s > 0)) return true;
    const auto& tokens = theme.tokens.status;
    const Color ink = status == UiPresence::online ? tokens.online
                      : status == UiPresence::idle ? tokens.idle
                      : status == UiPresence::busy ? tokens.dnd
                                                   : tokens.offline;
    const float cx = (r.left + r.right) * .5f, cy = (r.top + r.bottom) * .5f;
    const float disc = s * .5f;
    if (!paint_stream_push_rounded(paint, cx - disc, cy - disc, cx + disc, cy + disc, background, disc)) return false;
    const float icon = s * .82f, left = cx - icon * .5f, top = cy - icon * .5f, stroke = maximum(1.f, icon * .12f);
    const u8 mask = ui_presence_device_mask(client_status);
    if (mask & kUiDeviceMobile) {
        const float half = icon * .27f;
        return paint_stream_push_rounded_border(paint, cx - half, top, cx + half, top + icon, {}, ink, icon * .18f,
                                                stroke) &&
               paint_stream_push(paint, cx - icon * .08f, top + icon * .8f, cx + icon * .08f, top + icon * .92f, ink);
    }
    if (!(mask & kUiDeviceDesktop) && (mask & kUiDeviceWeb)) {
        return paint_stream_push_rounded_border(paint, left, top, left + icon, top + icon, {}, ink, icon * .5f,
                                                stroke) &&
               paint_stream_push_rounded_border(paint, cx - icon * .2f, top, cx + icon * .2f, top + icon, {}, ink,
                                                icon * .2f, stroke * .8f) &&
               paint_stream_push_line(paint, {left, cy}, {left + icon, cy}, stroke * .8f, ink);
    }
    const float screen_bottom = top + icon * .64f;
    return paint_stream_push_rounded_border(paint, left, top, left + icon, screen_bottom, {}, ink, icon * .12f,
                                            stroke) &&
           paint_stream_push(paint, cx - icon * .08f, screen_bottom, cx + icon * .08f, top + icon * .84f, ink) &&
           paint_stream_push(paint, cx - icon * .28f, top + icon * .84f, cx + icon * .28f, top + icon * .96f, ink);
}
} // namespace maicord
