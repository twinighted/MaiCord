#include "notice.hpp"
#include "state.hpp"
#include "surface_motion.hpp"
#include "../account/account_presentation.hpp"
#include "../account/account_ui_runtime.hpp"
#include "../settings/streamer_mode.hpp"
#include "../settings/settings.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/log.hpp"

namespace maicord::app_detail {
namespace {
constexpr u64 kNoticeMotionOwner = 0x4e4f'5449'4345'4231ull; // "NOTICEB1"
struct Notice {
    UiNoticeBand band;
    ApplicationNoticeSource source;
    u64 signature;
    bool streamer_dismissed;
    UiMotionTransition expand;
    // The laid-out height: the shell lays out again only when it changes by a whole DIP.
    float laid_out;
};
Notice g_notice{};

// The highest-priority notice that applies; none when none does.
ApplicationNoticeSource choose(u64* signature) noexcept {
    const bool streamer = application_streamer_mode_active();
    if (!streamer) g_notice.streamer_dismissed = false;
    const bool show = streamer && !g_notice.streamer_dismissed;
    *signature = show ? 1 : 0;
    return show ? ApplicationNoticeSource::streamer_mode : ApplicationNoticeSource::none;
}

void build(ApplicationNoticeSource source) noexcept {
    auto& band = g_notice.band;
    const float height = band.height;
    reset_value(&band);
    band.dismissible = true;
    band.height = height;
    (void)source;
    band.kind = UiNoticeKind::brand;
    band.text = utf8_literal("Streamer Mode is enabled.");
    band.action = utf8_literal("Disable");
}

bool relayout() noexcept {
    return synchronize_shell_layout() && refresh_account_text(true) && application_request_frame();
}
}

void application_notice_synchronize(u64 now_ms) noexcept {
    if (!g_app.account_ui || g_app.login.visible) return;
    u64 signature = 0;
    const auto source = choose(&signature);
    const bool shown = source != ApplicationNoticeSource::none;
    if (source != g_notice.source || signature != g_notice.signature) {
        // A notice replacing another keeps the band open and swaps its content; none collapses the last one.
        if (shown) build(source);
        g_notice.source = source;
        g_notice.signature = signature;
    }
    if (!g_notice.expand.scope.owner)
        ui_motion_transition_reset(&g_notice.expand, {kNoticeMotionOwner, 1}, 0);
    // The official bar appears at full height; it expands here (kUiMotionExpand), at once with reduced motion.
    const float value = application_motion_tick(&g_notice.expand, g_notice.expand.scope, shown ? 1.f : 0.f, now_ms,
                                                kUiMotionExpand);
    g_notice.band.height = static_cast<float>(static_cast<u32>(value * kUiNoticeBandHeight + .5f));
    // The shell scene draws the band over its root's top inset; the layout reads its height
    // (account_presentation.cpp).
    g_app.shell_scene.notice = application_notice_band();
    if (g_notice.band.height != g_notice.laid_out) {
        g_notice.laid_out = g_notice.band.height;
        if (!relayout()) log_write(LogLevel::warning, "notice", "layout_failed");
    }
}

const UiNoticeBand* application_notice_band() noexcept {
    return g_notice.band.height > 0 && g_notice.band.text.bytes ? &g_notice.band : nullptr;
}

bool application_notice_activate(UiNoticeBandPart part) noexcept {
    if (!application_notice_band() || g_notice.source == ApplicationNoticeSource::none) return false;
    // Disable turns the switch off; Streamer Mode a streaming tool turned on stays while it runs, so its notice hides.
    if (part == UiNoticeBandPart::action && g_notice.source == ApplicationNoticeSource::streamer_mode) {
        if (g_app.preferences.streamer_mode) return application_streamer_mode_toggle() || true;
        part = UiNoticeBandPart::dismiss;
    }
    if (part != UiNoticeBandPart::dismiss) return part == UiNoticeBandPart::band;
    if (g_notice.source == ApplicationNoticeSource::streamer_mode) g_notice.streamer_dismissed = true;
    application_request_frame();
    return true;
}

bool application_notice_click(float x, float y) noexcept {
    // Settings and dialogs cover the band.
    const auto* band = application_settings_active() || g_app.text_form ? nullptr : application_notice_band();
    const auto* root = band ? ui_scene_node(g_app.shell_scene, UiSemantic::root) : nullptr;
    if (!root) return false;
    const auto g = ui_notice_band_geometry(*band, root->rectangle,
                                           g_app.account_ui ? &g_app.account_ui->text_measure_cache : nullptr);
    const auto part = ui_notice_band_hit(g, x, y);
    return part != UiNoticeBandPart::none && application_notice_activate(part);
}
}
