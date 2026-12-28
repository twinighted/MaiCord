#include "call.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/scratch_pages.hpp"
#include "maicord/core/deadline.hpp"
#include "maicord/core/time.hpp"
#include "../shell/overlay_input.hpp"
#include "../shell/window_state.hpp"
#include "../shell/content_input.hpp"
#include "../account/account_presentation.hpp"
#include "../shell/cursor.hpp"
#include "../account/friends.hpp"
#include "../chat/messages/pinned_messages.hpp"
#include "../chat/search/search.hpp"
#include "../settings/settings.hpp"
#include "../shell/input.hpp"
#include "../shell/window_events.hpp"
#include "../shell/shortcuts.hpp"
#include "stage.hpp"
#include "soundboard.hpp"
#include "../shell/state.hpp"
#include "../chat/private_header.hpp"
#include "../chat/threads/browser.hpp"
#include "../shell/content_page.hpp"
#include "voice.hpp"
#include "maicord/app/voice/connection.hpp"
#include "../shell/window.hpp"
#include "maicord/app/voice/log.hpp"
#include "maicord/core/log.hpp"
#include "maicord/ui/voice/call_scene.hpp"
#include "maicord/ui/core/cursor.hpp"
#include "maicord/ui/chat/private_channel_title.hpp"
#include "../account/account_ui_runtime.hpp"

#include "maicord/platform/window/key.hpp"
#include "maicord/ui/account/profile_scene.hpp"
#if defined(__ANDROID__)
#include "../account/profile.hpp"
#include "../android/call.hpp"
#include "../android/permissions.hpp"
#include "../guild/lifecycle.hpp"
#include "../shell/touch_shell.hpp"
#include "maicord/app/voice/call_phone.hpp"
#include "maicord/render/d3d11/renderer.hpp"
#include "maicord/ui/chat/messages/touch.hpp"
#include "maicord/ui/media/avatar_media.hpp"
#include "maicord/ui/shell/popup_scene.hpp"
#include "maicord/ui/shell/presentation.hpp"
#include "maicord/ui/widgets/icon.hpp"
#include "../chat/composer/composer.hpp"
#include "../chat/messages/interaction.hpp"
#include "../guild/channel_overview.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/utf.hpp"
#include "../shell/toast.hpp"
#endif

namespace maicord::app_detail {
namespace {
// A requested join gets this long to show up in the voice session.
constexpr u64 kJoinGraceMs = 15'000;
struct CallView {
    UiCallScene scene;
    UiCallParticipant participants[kUiCallMaximumTiles];
    char title[kUiCallTitleBytes];
    u64 channel_id, focus_user, opened_ms, pressed_user;
    u32 intent_revision, title_bytes;
    UiCallControl pressed;
    bool open, fullscreen, window_fullscreen, captured;
    // Navigation in the handler that opened the view (accepting a DM call
    // navigates to the DM) is absorbed by the first synchronize.
    bool intent_pending;
    // Text in voice: the channel chat shares the content column; split_width
    // is the call's share the shell layout reserved for it (zero: no split).
    bool chat_open;
    float split_width;
    // The channel search field this frame's search pass placed in the header.
    float search_width;
    // The call was seen joined since the view opened: its end closes the view at once, as the official client returns
    // to the text channel. Before that a join still in flight keeps the view for kJoinGraceMs.
    bool joined;
#if defined(__ANDROID__)
    // A phone's voice panel (call_phone.hpp): `preview` is the pre-join sheet of channel_id (no join asked), `sheet`
    // its slide and drag (started once `sheet_shown`), `sheet_rect` its place at rest; `chrome` the call page's header
    // and drawer; `tints` the avatars' dominant colours read so far (a GPU read each: kept).
    bool preview, sheet_shown, scrolling; // scrolling: a vertical pan moves the call page's tiles
    UiTouchSheet sheet;
    UiRect sheet_rect;
    u32 preview_count;
    CallPhoneChrome chrome;
    struct Tint {
        u64 user_id;
        u32 rgb;
    } tints[kUiCallMaximumTiles];
    u32 tint_count;
    // The details sheet's "N Members" line.
    char members_label[24], people_label[192];
    u32 members_bytes, people_bytes;
    // The call page's motion (call_phone.hpp): the header's and drawer's slides as they hide, the fade from
    // `fade_from` to `fade_to` since fade_us, `hiding` the hidden state they head for; the drawer's rise toward
    // `rise_target` (held: a drag moves it, `rows_scrolling` its rows instead) and its rows' scroll; each
    // participant's speaking ring.
    UiSpring header_lift, drawer_drop, drawer_rise;
    float fade_from, fade_to, rise_target, drawer_scroll;
    u64 fade_us;
    bool hiding, drawer_held, rows_scrolling;
    struct Ring {
        u64 user_id;
        UiSpring spring;
    } rings[kUiCallMaximumTiles];
    u32 ring_count;
    // The collapsed call's floating tile (call_phone.hpp): `floating` while the call shows as the tile, its page closed;
    // the tile's place on the region's border (`pip`), its springs (DIPs, its top left) and its drag; the participant
    // it showed last.
    bool floating, pip_held;
    CallPhonePip pip;
    UiSpring pip_x, pip_y;
    float pip_grab_x, pip_grab_y; // where the drag holds the tile (its top left)
    u64 pip_user;
    // The tile's morph to and from the call page: its growth toward the page's tile (`grow_from`, at 1) and the page's
    // backdrop (`shade`); `expanding` while a tap grows it into the page. page_tile: the call page's tile of whoever the
    // floating tile would show, where a collapse starts.
    UiSpring grow, shade;
    UiRect grow_from, page_tile;
    bool expanding;
#endif
};
// Committed when the view first opens or a call first runs, then kept for the process. Zero pages: a morph is
// reset with its scope before it can tick, so its stored style is never read before that.
CallView* view;
bool ensure_view() noexcept { return view || (view = commit_pages<CallView>()) != nullptr; }

inline bool modal_open() noexcept {
    return g_app.login.visible || g_app.popup_scene.active || g_app.text_form || g_app.reaction_viewer.active ||
           g_app.image_viewer.scene.active ||
           (g_app.renderer.profile_scene && g_app.renderer.profile_scene->active) ||
           application_friends_requests_active() || application_settings_active();
}
bool scene_visible() noexcept {
    return view && view->open && view->scene.active && g_app.renderer.call_scene == &view->scene &&
           !g_app.login.visible && !application_settings_active();
}
void set_window_fullscreen(bool on) noexcept {
    if (on != view->window_fullscreen && application_window_set_fullscreen(on))
        view->window_fullscreen = on;
}
void set_fullscreen(bool on) noexcept {
    if (view->fullscreen == on) return;
    view->fullscreen = on;
    set_window_fullscreen(on);
    application_repaint();
}
void release_pointer() noexcept {
    view->pressed = UiCallControl::none;
    view->pressed_user = 0;
    ui_call_scene_set_pressed(&view->scene, UiCallControl::none);
    if (view->captured) {
        view->captured = false;
        application_release_capture();
    }
}
inline Utf8View call_title(u64 channel_id) noexcept {
    auto& ui = *g_app.account_ui;
    const auto* channel = chat_state_store_find_channel(ui.chat_state, channel_id);
    if (!channel) return utf8_literal("Voice call");
    if (channel_is_private(channel->type)) {
        const Utf8View title = private_channel_title(ui.chat_state, &ui.user_store, *channel, {view->title, sizeof(view->title)});
        return title.bytes ? title : utf8_literal("Call");
    }
    return chat_state_store_channel_name(ui.chat_state, *channel);
}
void add_participant(u32* count, u64 user_id, u32 flags, bool self) noexcept {
    if (*count >= kUiCallMaximumTiles || !user_id) return;
    auto& ui = *g_app.account_ui;
    const auto* user = user_store_find(ui.user_store, user_id);
    // A server call names members by their nickname, as the sidebar does.
    const auto* channel = chat_state_store_find_channel(ui.chat_state, view->channel_id);
    const auto* member =
        channel && channel->guild_id ? guild_member_store_find(ui.guild_member_store, channel->guild_id, user_id)
                                     : nullptr;
    const Utf8View nickname = member ? guild_member_store_nickname(*member) : Utf8View{};
    UiCallParticipant p{};
    p.user_id = user_id;
    p.name = nickname.bytes ? nickname : user ? user_store_name(ui.user_store, *user) : Utf8View{};
    // The renderer draws custom avatars over the placeholder; others show initials.
    p.has_avatar = user && user->avatar_hash_bytes && user_avatar_variant(user_store_avatar_hash(*user)) != 0;
    p.speaking = (flags & voice_speaking) != 0;
    p.muted = (flags & (voice_mute | voice_self_mute)) != 0;
    p.deafened = (flags & (voice_deaf | voice_self_deaf)) != 0;
    p.self = self;
    p.effect = application_soundboard_effect(user_id);
    view->participants[(*count)++] = p;
}
inline u32 project_participants(u64 channel_id) noexcept {
    auto& ui = *g_app.account_ui;
    const u64 self = ui.chat_state.self_user_id;
    const auto* s = application_voice_call();
    const bool joined = s && s->channel_id == channel_id;
    u32 count = 0;
    bool self_seen = false;
    // A stage's tiles are its speakers; the audience is the stage band.
    const bool stage = application_stage_channel(channel_id);
    const ConstSlice<VoiceState> states = voice_state_store_channel(ui.voice_states, channel_id);
    for (u32 i = 0; i < states.count; ++i) {
        const auto* state = &states[i];
        self_seen = self_seen || state->user_id == self;
        if (!stage || application_stage_speaker(state->flags))
            add_participant(&count, state->user_id, state->flags, state->user_id == self);
    }
#if defined(__ANDROID__)
    if (view->preview) return count;
#endif
    if (!self_seen && self && !stage) {
        const auto& preferences = application_voice_preferences();
        u32 flags = (preferences.self_mute ? voice_self_mute : 0u) | (preferences.self_deaf ? voice_self_deaf : 0u);
        if (joined && (s->flags & gateway_voice_mute)) flags |= voice_mute;
        if (joined && (s->flags & gateway_voice_deaf)) flags |= voice_deaf;
        if (joined && s->transmitting) flags |= voice_speaking;
        if (count == kUiCallMaximumTiles) --count;
        for (u32 i = count; i > 0; --i) view->participants[i] = view->participants[i - 1];
        u32 at = 0;
        add_participant(&at, self, flags, true);
        ++count;
    }
    return count;
}
#if defined(__ANDROID__)
bool tile_morphing() noexcept { return view->grow.value > .001f || view->shade.value > .004f; }
#endif
UiRect call_viewport() noexcept {
    const UiRect window = application_viewport_dips();
    if (view->fullscreen) return window;
    const UiRect content = ui_scene_content_rectangle(g_app.shell_scene, UiSemantic::content);
#if defined(__ANDROID__)
    // Touch: the call page is the chat page inside the system bars (the column it laid out, wherever the stack has
    // it), or the whole small window in picture-in-picture.
    if (application_android_call_picture_in_picture()) return window;
    const UiInsets safe = application_touch_shell_safe_area();
    if (view->floating) {
        if (tile_morphing())
            return {window.left + safe.left, window.top + safe.top, window.right - safe.right,
                    window.bottom - safe.bottom};
        return {view->pip_x.value, view->pip_y.value, view->pip_x.value + kCallPhonePipSize,
                view->pip_y.value + kCallPhonePipSize};
    }
    if (view->preview) {
        // The preview: a sheet along the bottom inside the system bars, as tall as its content (at most the room under
        // the status bar), lowered by its slide; out of sight before its first step.
        const float bottom = window.bottom - safe.bottom, room = bottom - window.top - safe.top;
        const float height = minimum(ui_call_phone_preview_height(view->preview_count, ui_rect_height(window)), room);
        view->sheet_rect = {window.left + safe.left, bottom - height, window.right - safe.right, bottom};
        const float shift = view->sheet_shown ? view->sheet.offset.value : height;
        return {view->sheet_rect.left, view->sheet_rect.top + shift, view->sheet_rect.right, bottom + shift};
    }
    if (ui_rect_has_area(content))
        return {content.left, window.top + safe.top, content.right, window.bottom - safe.bottom};
#endif
    if (view->split_width > 0 && ui_rect_has_area(content))
        return {content.left - view->split_width, window.top, content.left, window.bottom};
    return {ui_rect_has_area(content) ? content.left : window.left, window.top, window.right, window.bottom};
}
// The channel's text chat can sit beside the call: a guild voice or stage
// channel whose messages this account may read.
bool chat_available(u64 channel_id) noexcept {
    const auto* channel = g_app.account_ui ? chat_state_store_find_channel(g_app.account_ui->chat_state, channel_id)
                                           : nullptr;
    constexpr u32 read = channel_action_view | channel_action_read_history;
    return channel && channel->guild_id && channel_is_voice_chat(channel->type) && channel->permissions_resolved &&
           (channel->actions & read) == read && !(channel->flags & kChannelObfuscatedFlag);
}
bool chat_showing() noexcept {
    return view->chat_open && g_app.account_ui && g_app.account_ui->active_channel_id == view->channel_id &&
           g_app.account_ui->chat_state.selected_channel_id == view->channel_id;
}
void relayout() noexcept {
    synchronize_shell_layout();
    application_repaint();
}
void set_chat(bool open) noexcept {
    if (open) {
        if (!chat_available(view->channel_id)) return;
        view->intent_pending = true;
        if (!application_navigate_known_message(view->channel_id, 0)) return;
        view->intent_pending = true;
    }
    if (view->chat_open == open) return;
    view->chat_open = open;
    relayout();
}
#if defined(__ANDROID__)
u64 channel_guild(u64 channel_id) noexcept {
    const auto* channel = chat_state_store_find_channel(g_app.account_ui->chat_state, channel_id);
    return channel ? channel->guild_id : 0;
}
#endif
void toggle_focus(u64 user_id) noexcept {
    view->focus_user = view->focus_user == user_id ? 0 : user_id;
    application_repaint();
}
// Opens the view on channel_id: a new channel (or a closed view) starts the join grace again. intent_pending: the
// navigation of the handler that opened it is absorbed by the first synchronize.
void open_view(u64 channel_id, u64 focus_user, bool intent_pending) noexcept {
    if (!view->open || view->channel_id != channel_id) {
        view->opened_ms = clock_monotonic_milliseconds();
        view->joined = false;
    }
    view->open = true;
    view->channel_id = channel_id;
    view->focus_user = focus_user;
    view->intent_revision = g_app.account_ui->chat_state.navigation_intent_revision;
    view->intent_pending = intent_pending;
}
#if defined(__ANDROID__)
inline u64 now_us() noexcept { return static_cast<u64>(clock_now()) / 1000; }
// Springs toward target; at_once (reduced motion) puts it there.
void spring_to(UiSpring* spring, UiSpringSpec spec, float target, float precision, u64 now, bool at_once) noexcept {
    if (at_once) ui_spring_set(spring, target, 0, now);
    ui_spring_animate(spring, spec, target, precision, now);
}
// The voice panel shown: Discord's on the touch shell, none in picture-in-picture.
UiCallPhone phone_mode() noexcept {
    if (application_android_call_picture_in_picture()) return UiCallPhone::off;
    return view->preview ? UiCallPhone::preview : view->floating ? UiCallPhone::floating : UiCallPhone::call;
}
// The floating tile's region, and the room it keeps at the bottom of the page under it: the page the stack rests on or
// heads for, so that a page change moves the tile once, on its spring, as the page starts to slide.
UiRect pip_region() noexcept {
    return call_phone_pip_region(application_viewport_dips(), application_touch_shell_safe_area());
}
float pip_avoid() noexcept {
    return application_touch_shell_focus_page() == UiTouchPage::chat ? kCallPhonePipAvoidChat : kCallPhonePipAvoidHome;
}
// The tile's springs settle where its place puts it now (a page change below moves it), on Discord's PIP_LAYOUT_PHYSICS
// (m .3, d 80, k 150: no overshoot); unless a finger holds it.
constexpr UiSpringSpec kPipLayout{5.963f, 500}, kPipHeld{.791f, 1000};
void pip_follow(u64 now) noexcept {
    if (view->pip_held) return;
    const UiRect r = call_phone_pip_rect(pip_region(), pip_avoid(), view->pip);
    const bool reduced = application_reduced_motion();
    if (view->pip_x.target != r.left || reduced) spring_to(&view->pip_x, kPipLayout, r.left, .5f, now, reduced);
    if (view->pip_y.target != r.top || reduced) spring_to(&view->pip_y, kPipLayout, r.top, .5f, now, reduced);
}
// The voice panel's sheets (PopupOwnerKind::call_panel): a row's action is popup_action_call_panel_first + its kind, a
// participant's popup_action_call_member_first + its place in the scene.
enum class CallPanelRow : u32 { invite, settings, channel_settings };
PopupItem panel_row(Utf8View label, CallPanelRow row, Utf8View detail, u8 trailing, bool on, bool icon,
                    UiIcon glyph = UiIcon::settings) noexcept {
    PopupItem item{};
    popup_item_set(&item, label, popup_action_call_panel_first + static_cast<u32>(row), popup_item_enabled);
    item.detail = detail;
    item.media_flags = static_cast<u8>(trailing | (on ? kPopupItemSheetSwitchOn : 0));
    item.presentation = icon ? ui_menu_row_presentation(glyph, detail.bytes != 0) : UiMenuRowPresentation{0, detail.bytes != 0};
    return item;
}
inline PopupItem card_start(PopupItem item) noexcept {
    item.flags = static_cast<u16>(item.flags | popup_item_separator_before);
    return item;
}
PopupItem group_title(Utf8View label) noexcept {
    PopupItem item{};
    popup_item_set(&item, label, 0, static_cast<u16>(popup_item_group_title | popup_item_separator_before));
    return item;
}
constexpr Utf8View kSettings = utf8_literal("Voice Settings"),
                   kSettingsDetail = utf8_literal("Your voice settings");
bool open_panel_sheet(ConstSlice<PopupItem> items, Utf8View title, Utf8View subtitle = {}) noexcept {
    g_app.popup_scene.sheet_title = title;
    g_app.popup_scene.sheet_subtitle = subtitle;
    if (!popup_scene_open(&g_app.popup_scene, PopupKind::popover, view->channel_id, items, view->scene.bar,
                          application_viewport_dips(), 360.0f)
             .ok())
        return false;
    set_popup_owner(PopupOwnerKind::call_panel);
    refresh_popup_text();
    application_repaint();
    return true;
}
// The call page's motion springs as damping ratio d / (2 sqrt(k m)) and stiffness k / m: the
// header's and the drawer's slides as they hide (UI_SHOW_HIDE: m .4, d 60, k 150), the drawer's rise (DRAWER: m .2,
// d 10, k 200; under the finger m .1, d 20, k 500), a speaking ring (m .32, d 10, k 300); the floating tile's morph to
// and from the page (measured: 50% in 70 ms, settled by 330 ms) and the page's backdrop
// (DrawerShade: m .6, d 30, k 400, no overshoot).
constexpr UiSpringSpec kHeaderSlide{3.873f, 375}, kDrawerSlide{3.873f, 375}, kDrawerRise{.791f, 1000},
                       kDrawerHeld{1.414f, 5000}, kSpeakingRing{.510f, 937.5f}, kTileMorph{1.1f, 552},
                       kShade{.968f, 666.7f};
constexpr float kDipPrecision = .5f, kRingPrecision = 1.f / 256;
void reset_motion() noexcept {
    reset_value(&view->header_lift);
    reset_value(&view->drawer_drop);
    reset_value(&view->drawer_rise);
    view->fade_from = view->fade_to = view->rise_target = view->drawer_scroll = 0;
    view->fade_us = 0;
    view->hiding = view->drawer_held = view->rows_scrolling = false;
}
void follow_chrome(u64 now) noexcept {
    const bool hiding = view->chrome.hidden;
    if (hiding == view->hiding) return;
    view->hiding = hiding;
    const bool reduced = application_reduced_motion();
    view->fade_from = reduced ? static_cast<float>(hiding)
                              : call_phone_fade(view->fade_from, view->fade_to, view->fade_us / 1000, now / 1000);
    view->fade_to = hiding ? 1.f : 0.f;
    view->fade_us = now;
    // Hidden, the header waits its height and 16 above the page and the drawer below it.
    const float lift = hiding ? kUiCallPhoneHeaderRow + 16 : 0.f, drop = hiding ? kUiCallPhoneDrawer : 0.f;
    spring_to(&view->header_lift, kHeaderSlide, lift, kDipPrecision, now, reduced);
    spring_to(&view->drawer_drop, kDrawerSlide, drop, kDipPrecision, now, reduced);
}
void drawer_rests(float* mid, float* top) noexcept {
    ui_call_phone_drawer_rests(view->scene.viewport, mid, top);
}
// Raises or lowers the drawer to `target` (DIPs), from `velocity` (DIPs a second, up positive) when released.
void raise_drawer(float target, UiSpringSpec spec, u64 now, const float* velocity = nullptr) noexcept {
    view->rise_target = target;
    if (target <= 0) view->drawer_scroll = 0;
    if (velocity) {
        ui_spring_step(&view->drawer_rise, now);
        ui_spring_set(&view->drawer_rise, view->drawer_rise.value, *velocity, now);
    }
    spring_to(&view->drawer_rise, spec, target, kDipPrecision, now, application_reduced_motion());
    application_request_frame();
    application_repaint();
}
// Each participant's speaking ring grows in as they speak and out as they stop (in participant order).
void follow_rings(const UiCallParticipant* people, u32 count, u64 now) noexcept {
    CallView::Ring rings[kUiCallMaximumTiles];
    const bool reduced = application_reduced_motion();
    for (u32 i = 0; i < count; ++i) {
        u32 at = 0;
        while (at < view->ring_count && view->rings[at].user_id != people[i].user_id) ++at;
        CallView::Ring ring{};
        if (at < view->ring_count) ring = view->rings[at];
        else ring.user_id = people[i].user_id;
        const float target = people[i].speaking ? 1.f : 0.f;
        if (ring.spring.target != target || reduced)
            spring_to(&ring.spring, kSpeakingRing, target, kRingPrecision, now, reduced);
        rings[i] = ring;
    }
    copy_bytes(view->rings, rings, sizeof(CallView::Ring) * count);
    view->ring_count = count;
}
float ring_of(u32 index) noexcept {
    return index < view->ring_count ? clamp_value(view->rings[index].spring.value, 0.f, 1.f) : 0.f;
}
// The tile's morph (UiCallContent::floating_grow): its growth and the page's backdrop head for `target` (1 the page's
// tile, 0 the tile at rest).
void morph_tile(float target, u64 now) noexcept {
    const bool reduced = application_reduced_motion();
    spring_to(&view->grow, kTileMorph, target, 1.f / 512, now, reduced);
    spring_to(&view->shade, kShade, target, 1.f / 256, now, reduced);
    application_request_frame();
}
// A call in progress floats as its tile once its page closes (Discord's collapse to the in-app PiP), at the place the
// tile last had, shrinking there from the page's tile `from` when given; false when there is no call, or in
// picture-in-picture.
bool float_call(const UiRect* from = nullptr) noexcept {
    const auto* s = application_voice_call();
    if (!s || application_android_call_picture_in_picture()) return false;
    open_view(s->channel_id, 0, false);
    view->floating = true;
    view->preview = view->sheet_shown = view->scrolling = view->pip_held = view->expanding = false;
    reset_motion();
    const u64 now = now_us();
    const UiRect r = call_phone_pip_rect(pip_region(), pip_avoid(), view->pip);
    spring_to(&view->pip_x, kPipLayout, r.left, .5f, now, true);
    spring_to(&view->pip_y, kPipLayout, r.top, .5f, now, true);
    reset_value(&view->grow);
    reset_value(&view->shade);
    if (from && ui_rect_has_area(*from)) {
        view->grow_from = *from;
        ui_spring_set(&view->grow, 1, 0, now);
        ui_spring_set(&view->shade, 1, 0, now);
        morph_tile(0, now);
    }
    application_request_frame();
    application_repaint();
    return true;
}
void collapse_call() noexcept {
    const UiRect from = view->page_tile;
    application_call_close();
    application_touch_shell_leave_chat();
    float_call(&from);
}
// A tap on the floating tile grows it into the call page's tile over the page's backdrop; the page opens once it
// arrives (application_call_touch_frame). Without a page tile seen yet it grows into a page's lone square.
void expand_call() noexcept {
    UiRect to = view->page_tile;
    if (!ui_rect_has_area(to)) {
        const UiRect window = application_viewport_dips();
        const UiInsets safe = application_touch_shell_safe_area();
        const float left = window.left + safe.left + kUiCallPhoneEdge,
                    right = window.right - safe.right - kUiCallPhoneEdge;
        const float top = window.top + safe.top + kUiCallPhoneHeaderRow + kUiCallPhoneEdge,
                    bottom = window.bottom - safe.bottom - kUiCallPhoneDrawer - kUiCallPhoneEdge;
        const float side = minimum(right - left, bottom - top), middle = (top + bottom) * .5f;
        to = {left, middle - side * .5f, left + side, middle + side * .5f};
    }
    view->grow_from = to;
    view->expanding = true;
    morph_tile(1, now_us());
}
// The grown tile becomes the call page: it opens at once, its header and drawer coming in as Discord's do.
void finish_expand(u64 now) noexcept {
    view->expanding = false;
    application_call_open(view->channel_id, 0);
    application_touch_shell_open(UiTouchPage::chat);
    view->hiding = true;
    view->fade_from = view->fade_to = 1;
    ui_spring_set(&view->header_lift, kUiCallPhoneHeaderRow + 16, 0, now);
    ui_spring_set(&view->drawer_drop, kUiCallPhoneDrawer, 0, now);
}
// The channel's details (the title's tap): its name and its people; Channel Settings for those who may
// manage it; Voice Settings, Deafen; "N Member(s)" over Invite a friend and a row per
// participant (their profile). Discord's encryption line needs the voice session's DAVE state, which the client does
// not publish.
bool open_details_sheet() noexcept {
    const u64 channel_id = view->channel_id;
    const auto& ui = *g_app.account_ui;
    const auto* channel = chat_state_store_find_channel(ui.chat_state, channel_id);
    const auto& preferences = application_voice_preferences();
    PopupItem items[8 + kUiCallMaximumTiles]{};
    u32 count = 0;
    if (channel && (channel->actions & channel_action_manage_channel))
        items[count++] = panel_row(utf8_literal("Channel Settings"), CallPanelRow::channel_settings,
                                   utf8_literal("Settings for this shared space"), kPopupItemSheetChevron,
                                   false, false);
    items[count++] = card_start(
        panel_row(kSettings, CallPanelRow::settings, kSettingsDetail, kPopupItemSheetChevron, false, true));
    const u32 members = view->scene.participant_count;
    char digits[12];
    const u32 bytes = decimal_write(digits, members);
    view->members_bytes = utf8_copy_truncated(view->members_label, sizeof(view->members_label), {digits, bytes});
    const Utf8View noun = members == 1 ? utf8_literal(" Member") : utf8_literal(" Members");
    view->members_bytes += utf8_copy_truncated(view->members_label + view->members_bytes,
                                               sizeof(view->members_label) - view->members_bytes, noun);
    items[count++] = group_title({view->members_label, view->members_bytes});
    if (channel_guild(channel_id))
        items[count++] = panel_row(utf8_literal("Invite a friend"), CallPanelRow::invite, {}, kPopupItemSheetChevron,
                                   false, true, UiIcon::user_plus);
    // The people in the channel under its name, ", " between them (as many as fit), as Discord's header lists them.
    view->people_bytes = 0;
    for (u32 i = 0; i < view->scene.participant_count; ++i) {
        const auto& p = view->scene.participants[i];
        const auto* user = user_store_find(ui.user_store, p.user_id);
        if (!user) continue;
        PopupItem& item = items[count++];
        popup_item_set(&item, p.name, popup_action_call_member_first + i,
                       static_cast<u16>(popup_item_enabled | popup_item_avatar));
        item.media_id = p.user_id;
        item.media_variant = user_avatar_variant(user_store_avatar_hash(*user));
        const u32 room = sizeof(view->people_label) - view->people_bytes;
        if (view->people_bytes && room > 2) {
            copy_bytes(view->people_label + view->people_bytes, ", ", 2);
            view->people_bytes += 2;
        }
        view->people_bytes += utf8_copy_truncated(view->people_label + view->people_bytes,
                                                  sizeof(view->people_label) - view->people_bytes, p.name);
    }
    return open_panel_sheet({items, count}, {view->scene.title, view->scene.title_bytes},
                            {view->people_label, view->people_bytes});
}
// The voice panel's own controls on a phone; false for those it shares with the desktop view.
bool activate_phone(UiCallControl control) noexcept {
    const u64 channel = view->channel_id;
    if (!view->preview) call_phone_chrome_show(&view->chrome, clock_monotonic_milliseconds());
    switch (control) {
    case UiCallControl::close:
        if (view->preview) touch_sheet_close(&view->sheet, now_us());
        else collapse_call();
        application_request_frame();
        return true;
    case UiCallControl::join:
        // Joins with the mute the mic shows (application_voice_join sends the saved self mute and deafen).
        application_voice_join(channel_guild(channel), channel);
        return true;
    case UiCallControl::invite:
    case UiCallControl::drawer_invite:
    case UiCallControl::invite_nudge:
        return true;
    case UiCallControl::chat:
    case UiCallControl::drawer_chat: {
        // The channel's text chat on the chat page, in the panel's place; a call goes on in its floating tile, whose tap
        // brings the call page back (Discord's text chat of a voice channel).
        const UiRect from = view->page_tile;
        application_call_close();
        if (application_navigate_known_message(channel, 0)) application_touch_shell_open_chat(now_us());
        float_call(&from);
        return true;
    }
    case UiCallControl::channel:
        release_pointer();
        open_details_sheet();
        return true;
    case UiCallControl::drawer: {
        float mid = 0, top = 0;
        drawer_rests(&mid, &top);
        raise_drawer(call_phone_drawer_toggle(view->rise_target, mid), kDrawerRise, now_us());
        return true;
    }
    case UiCallControl::drawer_output:
        release_pointer();
        application_android_call_routes_open(view->scene.controls[static_cast<u32>(control)]);
        return true;
    case UiCallControl::drawer_noise: {
        // Noise Suppression: the system's noise suppressor, or its whole voice processing where the device has no
        // noise suppressor of its own to switch (voice_effects_controlled).
        auto& preferences = application_voice_preferences();
        preferences.audio.voice_processing = !preferences.audio.voice_processing;
        // Discord's toast for the switch.
        application_toast_show(UiToastKind::message, preferences.audio.voice_processing
                                                         ? utf8_literal("Noise Suppression On")
                                                         : utf8_literal("Noise Suppression Off"));
        application_voice_settings_changed(true);
        return true;
    }
    case UiCallControl::drawer_settings:
        application_settings_open_key(utf8_literal("voice"));
        return true;
    default: return false;
    }
}
#endif
void activate(UiCallControl control, u64 user_id) noexcept {
#if defined(__ANDROID__)
    if (view->scene.phone != UiCallPhone::off && activate_phone(control)) {
        application_repaint();
        return;
    }
#endif
    switch (control) {
    case UiCallControl::close:
        application_call_close();
        break;
    case UiCallControl::mute:
        application_voice_toggle_mute();
        break;
    case UiCallControl::disconnect:
        application_voice_leave();
        application_call_close();
        break;
    case UiCallControl::fullscreen:
        set_fullscreen(!view->fullscreen);
        break;
    case UiCallControl::chat:
        release_pointer();
        set_chat(!chat_showing());
        break;
    case UiCallControl::tile_fullscreen:
        if (view->fullscreen && view->focus_user == user_id) set_fullscreen(false);
        else {
            view->focus_user = user_id;
            set_fullscreen(true);
        }
        break;
    case UiCallControl::stage_start:
    case UiCallControl::stage_topic:
    case UiCallControl::stage_end:
        release_pointer();
        application_stage_activate(view->channel_id, control, user_id);
        break;
    case UiCallControl::stage_hand:
    case UiCallControl::stage_become:
    case UiCallControl::stage_audience:
    case UiCallControl::stage_accept:
    case UiCallControl::stage_decline:
    case UiCallControl::stage_invite:
    case UiCallControl::stage_move:
        application_stage_activate(view->channel_id, control, user_id);
        break;
    case UiCallControl::soundboard:
        release_pointer();
        application_soundboard_toggle(view->channel_id,
                                      view->scene.controls[static_cast<u32>(UiCallControl::soundboard)]);
        break;
#if defined(__ANDROID__)
    case UiCallControl::route:
        release_pointer();
        application_android_call_routes_open(view->scene.controls[static_cast<u32>(UiCallControl::route)]);
        break;
#endif
    default: break;
    }
    application_repaint();
}
bool clear_hover() noexcept {
    if (!ui_call_scene_set_hover(&view->scene, -1e7f, -1e7f)) return false;
    application_repaint();
    return true;
}
// Keys that would edit or send through the hidden composer.
inline bool editing_key(u32 key) noexcept {
    const bool control = application_control_down(), alt = application_alt_down();
    if (alt) return false;
    if (control) return key == 'V' || key == 'Z' || key == 'Y' || key == key::backspace || key == key::del;
    switch (key) {
    case key::enter: case key::backspace: case key::del: case key::space: case key::tab: case key::up: case key::down:
    case key::left: case key::right: case key::page_up: case key::page_down: case key::home: case key::end:
        return true;
    default: return false;
    }
}
}

bool application_call_open(u64 channel_id, u64 focus_user) noexcept {
    if (!g_app.account_ui || g_app.login.visible || !ensure_view()) return false;
    if (!channel_id)
        if (const auto* s = application_voice_call()) channel_id = s->channel_id;
    if (!channel_id) return false;
    if (application_search_active()) application_search_close_panel();
    if (application_pinned_messages_active()) application_pinned_messages_close();
    if (application_thread_browser_active()) application_thread_browser_close();
    application_content_page_close();
    open_view(channel_id, focus_user, true);
#if defined(__ANDROID__)
    view->preview = view->sheet_shown = view->floating = view->pip_held = false;
    call_phone_chrome_show(&view->chrome, clock_monotonic_milliseconds());
    reset_motion();
    application_touch_shell_open_chat(now_us());
#endif
    application_repaint();
    return true;
}

void application_call_close() noexcept {
    if (!view || (!view->open && !view->window_fullscreen)) return;
    release_pointer();
    set_fullscreen(false);
    set_window_fullscreen(false);
    view->open = false;
    view->focus_user = 0;
#if defined(__ANDROID__)
    view->preview = view->sheet_shown = view->floating = view->pip_held = false;
#endif
    const bool split = view->split_width > 0;
    view->chat_open = false;
    view->split_width = 0;
    ui_call_scene_release(&view->scene);
    if (g_app.renderer.call_scene == &view->scene) g_app.renderer.call_scene = nullptr;
    if (split) relayout();
    application_repaint();
}

// The call view in sight: on a phone its page, not the floating tile.
bool application_call_visible() noexcept {
#if defined(__ANDROID__)
    if (view && view->floating) return false;
#endif
    return scene_visible();
}

void application_call_synchronize() noexcept {
    if (!view) return;
    if (!view->open) {
        if (g_app.renderer.call_scene == &view->scene) g_app.renderer.call_scene = nullptr;
        return;
    }
    if (g_app.account_ui && view->intent_pending) {
        view->intent_pending = false;
        view->intent_revision = g_app.account_ui->chat_state.navigation_intent_revision;
    }
#if defined(__ANDROID__)
    const bool floating = view->floating;
    if (floating && g_app.account_ui)
        view->intent_revision = g_app.account_ui->chat_state.navigation_intent_revision;
#else
    constexpr bool floating = false;
#endif
    if (!g_app.account_ui || g_app.login.visible ||
        g_app.account_ui->chat_state.navigation_intent_revision != view->intent_revision ||
        (!floating && (application_search_active() || application_pinned_messages_active() ||
                       application_thread_browser_read_blocked()))) {
        application_call_close();
        return;
    }
    const u64 now = clock_monotonic_milliseconds();
    const auto* s = application_voice_call();
    const bool call = s != nullptr;
#if defined(__ANDROID__)
    const bool preview = view->preview;
    if (!preview && !view->floating && phone_mode() == UiCallPhone::call && !application_touch_shell_chat_shown()) {
        application_call_close();
        float_call();
        return;
    }
#else
    constexpr bool preview = false;
#endif
    // Leaving, a server disconnect or a connection that failed for good ends the view; a join still in flight keeps
    // it for the grace period. A preview joins nothing: no join to wait for, nothing to follow.
    if (!preview) {
        const bool failed =
            call && (s->error != GatewayVoiceError::none || s->connection_error != VoiceConnectionError::none);
        if (call && !failed && s->channel_id == view->channel_id) view->joined = true;
        else if (failed || view->joined || now - view->opened_ms >= kJoinGraceMs) {
            if (!call || failed) {
                application_call_close();
                return;
            }
            view->channel_id = s->channel_id; // Moved by the server: follow the call.
        }
    }
    const u32 count = project_participants(view->channel_id);
#if defined(__ANDROID__)
    view->preview_count = count;
#endif
    const bool joined = call && s->channel_id == view->channel_id;
    const auto& preferences = application_voice_preferences();
    UiCallContent content{};
    content.title = call_title(view->channel_id);
    content.participants = {view->participants, count};
    content.focus_user = view->focus_user;
    content.gap = application_theme().scale.space_4;
    content.fullscreen = view->fullscreen;
    content.connected = joined && s->socket_phase == VoiceSocketPhase::open && s->udp_phase == VoiceUdpPhase::ready;
    content.self_mute = preferences.self_mute;
    content.self_deaf = preferences.self_deaf;
    content.server_mute = joined && (s->flags & gateway_voice_mute);
    content.server_deaf = joined && (s->flags & gateway_voice_deaf);
    content.stage = application_stage_content(view->channel_id);
    content.chat_available = chat_available(view->channel_id);
    if (view->chat_open && (!content.chat_available || !chat_showing())) {
        view->chat_open = false;
        relayout();
    }
    content.chat_open = view->chat_open;
    content.soundboard_available = joined && !content.stage.active && application_soundboard_available(view->channel_id);
    content.soundboard_open = content.soundboard_available && application_soundboard_picker_open();
#if defined(__ANDROID__)
    const CallRoute route = application_android_call_route();
    content.route = true;
    content.route_icon = route == CallRoute::earpiece  ? UiIcon::phone
                         : route == CallRoute::speaker ? UiIcon::speaker
                                                       : UiIcon::headphones;
    content.picture_in_picture = application_android_call_picture_in_picture();
    for (u32 i = 0; content.picture_in_picture && !content.focus_user && i < count; ++i)
        if (view->participants[i].speaking) content.focus_user = view->participants[i].user_id;
#endif
#if defined(__ANDROID__)
    content.phone = phone_mode();
    if (content.phone != UiCallPhone::off) {
        const auto* channel = chat_state_store_find_channel(g_app.account_ui->chat_state, view->channel_id);
        content.invite = channel && channel->guild_id;
        // Alone in a server's channel you are in: Discord's "Add people to Voice Chat" row.
        content.invite_nudge = content.invite && joined && count == 1;
        content.stage_join = channel && channel->type == 13;
        // The title's and the names' shaped widths in their own styles (fallback fonts included), at most the page's.
        const float page_width = ui_rect_width(call_viewport());
        content.title_width = shell_text_width(&g_app.account_ui->text_measure_cache, view->channel_id,
                                               kShellMeasureTouchCallTitle, content.title, kShellTouchTitleStyle,
                                               page_width);
        const u64 motion_us = now_us();
        // Edge to edge: the call page's surface (and the backdrop of a tile morphing to or from it) goes on under both
        // system bars, the preview sheet's under the navigation bar.
        const UiInsets safe = application_touch_shell_safe_area();
        const bool page = !view->fullscreen && (content.phone == UiCallPhone::call ||
                                                (content.phone == UiCallPhone::floating && tile_morphing()));
        content.bars_top = page ? safe.top : 0;
        content.bars_bottom = page || content.phone == UiCallPhone::preview ? safe.bottom : 0;
        if (content.phone == UiCallPhone::call) {
            if (view->rise_target > 0 || view->drawer_held) call_phone_chrome_show(&view->chrome, now);
            if (call_phone_chrome_step(&view->chrome, now)) application_repaint();
            follow_chrome(motion_us);
            content.chrome_fade =
                call_phone_fade(view->fade_from, view->fade_to, view->fade_us / 1000, motion_us / 1000);
            content.header_lift = view->header_lift.value;
            content.drawer_drop = view->drawer_drop.value;
            content.drawer_rise = view->drawer_rise.value;
            content.drawer_scroll = view->drawer_scroll;
            // The drawer's rows: Show Chat with a text chat, Invite a friend in a server.
            content.drawer_rows = static_cast<u16>(
                (content.chat_available ? ui_call_row_chat : 0u) | ui_call_row_output |
                (content.invite ? ui_call_row_invite : 0u) | ui_call_row_noise | ui_call_row_settings);
            content.drawer_on = static_cast<u16>(preferences.audio.voice_processing ? ui_call_row_noise : 0u);
        } else if (content.phone == UiCallPhone::floating) {
            // The floating tile: the participant Discord's PiP picks, at the place its springs head for, and its morph
            // to or from the page.
            view->pip_user = content.focus_user = call_phone_pip_user({view->participants, count}, view->pip_user);
            pip_follow(motion_us);
            content.floating_grow = view->grow.value;
            content.floating_shade = view->shade.value;
            content.floating_tile = {view->pip_x.value, view->pip_y.value, view->pip_x.value + kCallPhonePipSize,
                                     view->pip_y.value + kCallPhonePipSize};
            content.floating_from = view->grow_from;
        }
        content.chrome_hidden = view->chrome.hidden;
        follow_rings(view->participants, count, motion_us);
        for (u32 i = 0; i < count; ++i) {
            auto& p = view->participants[i];
            p.ring = content.phone == UiCallPhone::floating ? 0.f : ring_of(i);
            const Utf8View shown = p.name.bytes ? p.name : utf8_literal("Unknown user");
            p.name_width = shell_text_width(&g_app.account_ui->text_measure_cache, p.user_id,
                                            kShellMeasureTouchCallName, shown, kShellTouchCallNameStyle, page_width);
            const auto* user = p.has_avatar ? user_store_find(g_app.account_ui->user_store, p.user_id) : nullptr;
            u32 t = 0;
            while (t < view->tint_count && view->tints[t].user_id != p.user_id) ++t;
            MediaAssetKey key{};
            if (t == view->tint_count && user && view->tint_count < kUiCallMaximumTiles &&
                avatar_media_key(user->id, user_store_avatar_hash(*user), &key) &&
                renderer_media_dominant_color(&g_app.renderer, key, &view->tints[t].rgb))
                view->tints[view->tint_count++].user_id = p.user_id;
            if (t < view->tint_count) {
                p.tile_rgb = view->tints[t].rgb;
                p.tile_tinted = true;
            }
        }
    }
    // A page that rises over the shell's pages (You, Settings) covers the floating tile at rest, as Discord's do: the
    // tile neither shows nor takes a tap there (while such a page rises or falls the renderer draws it under it).
    if (content.phone == UiCallPhone::floating && application_touch_shell_covered()) {
        if (g_app.renderer.call_scene == &view->scene) {
            g_app.renderer.call_scene = nullptr;
            application_repaint();
        }
        return;
    }
#endif
    // The search pass (earlier this frame) placed its field in the header.
    content.search_width = g_app.renderer.search_scene ? view->search_width : 0;
    const u32 revision = view->scene.revision;
    if (!ui_call_scene_update(&view->scene, content, call_viewport(), application_motion_now_ms(),
                              application_reduced_motion())) {
        // Too small to lay out (a tiny window): leave the content visible.
        if (g_app.renderer.call_scene == &view->scene) {
            g_app.renderer.call_scene = nullptr;
            application_repaint();
        }
        return;
    }
    if (view->focus_user && !view->scene.focus_user) view->focus_user = 0;
#if defined(__ANDROID__)
    if (view->scene.phone == UiCallPhone::call)
        if (const auto* tile = ui_call_scene_find_tile(
                view->scene, call_phone_pip_user({view->participants, count}, view->pip_user)))
            view->page_tile = tile->display;
#endif
    if (g_app.renderer.call_scene != &view->scene || revision != view->scene.revision) {
        g_app.renderer.call_scene = &view->scene;
        g_app.renderer.retained_presentation.valid = false;
    }
}

void application_call_pump(bool* repaint_requested) noexcept {
    if (!g_app.account_ui) return;
    application_private_header_pump();
    const u64 now = clock_monotonic_milliseconds();
#if defined(__ANDROID__)
    // The channel list's voice session timers tick each second (touch_shell.hpp), with or without a call view.
    if (const u64 timer = application_touch_shell_voice_timer_wake(); timer && now >= timer)
        *repaint_requested = true;
#endif
    if (!view) return;
    const u64 morph = scene_visible() ? ui_call_scene_next_wake(view->scene, application_reduced_motion()) : 0;
#if defined(__ANDROID__)
    // The call page's header and drawer hide at their deadline (application_call_synchronize).
    const u64 chrome = scene_visible() && view->scene.phone == UiCallPhone::call
                           ? call_phone_chrome_deadline(view->chrome)
                           : 0;
#else
    constexpr u64 chrome = 0;
#endif
    if ((morph && now >= morph) || (chrome && now >= chrome)) *repaint_requested = true;
}

void application_call_voice_pump() noexcept {
    if (!g_app.account_ui) return;
    application_private_header_pump();
}

u64 application_call_next_wake() noexcept {
    u64 wake = application_private_header_next_wake();
#if defined(__ANDROID__)
    wake = earliest_deadline(wake, application_touch_shell_voice_timer_wake());
#endif
    if (!view) return wake;
    // A join that never shows up closes the view when its grace runs out.
    if (view->open && !view->joined) wake = earliest_deadline(wake, view->opened_ms + kJoinGraceMs);
    if (scene_visible())
        wake = earliest_deadline(wake, ui_call_scene_next_wake(view->scene, application_reduced_motion()));
#if defined(__ANDROID__)
    if (scene_visible() && view->scene.phone == UiCallPhone::call)
        wake = earliest_deadline(wake, call_phone_chrome_deadline(view->chrome));
#endif
    return wake;
}

bool application_call_window_event(const WindowEvent& event) noexcept {
    if (!view) return false;
    if (event.type == EventType::capture_lost || event.type == EventType::cancel_input || input_focus_lost(event)) {
        if (view->captured && (event.type != EventType::capture_lost || event.focus.other != g_app.window)) {
            view->captured = false;
            view->pressed = UiCallControl::none;
            view->pressed_user = 0;
            if (ui_call_scene_set_pressed(&view->scene, UiCallControl::none)) application_repaint();
        }
        return false;
    }
    if (!scene_visible()) return false;
    if (event.type == EventType::pointer_leave) {
        clear_hover();
        return false;
    }
    if (modal_open()) {
        if (event.type == EventType::pointer_move) clear_hover();
        return false;
    }
    auto& scene = view->scene;
#if defined(MAICORD_TOUCH_SHELL)
    // The floating tile covers no field: keys and text go to the one under it (the composer).
    if (scene.phone == UiCallPhone::floating && (input_plain_key(event) || event.type == EventType::character))
        return false;
#endif
    if (input_plain_key(event)) {
        const u32 key = event.key.key;
        const bool down = event.type == EventType::key_down;
        if (key == key::escape && down && !application_control_down() && !application_shift_down() &&
            !application_alt_down()) {
            if (view->fullscreen) {
                set_fullscreen(false);
                return true;
            }
            if (view->focus_user) {
                toggle_focus(view->focus_user);
                return true;
            }
            return false;
        }
        if (!editing_key(key) || view->split_width > 0) return false;
        application_custom_keybind_input(down ? UiInputKind::key_down : UiInputKind::key_up, key,
                                         input_key_was_down(event));
        return true;
    }
    if (event.type == EventType::character && (event.flags & ev_system) == 0) return view->split_width <= 0;
    if (event.type == EventType::pointer_move) {
        const float x = client_dip_x(event), y = client_dip_y(event);
        if (ui_call_scene_set_hover(&scene, x, y)) application_repaint();
        return view->captured || ui_call_scene_contains(scene, x, y);
    }
    if (window_event_sent(EventType::cursor_query) && event.type == EventType::cursor_query) {
        UiPoint point{};
        if (!client_cursor_dip(event, &point) || !ui_call_scene_contains(scene, point.x, point.y))
            return false;
        const auto hit = ui_call_scene_hit_test(scene, point.x, point.y);
        const bool actionable = hit.control != UiCallControl::none ? ui_call_control_enabled(scene, hit.control)
                                                                   : hit.user_id != 0;
        application_set_cursor(ui_action_cursor(actionable));
        return true;
    }
    if (input_down(event)) {
        const float x = client_dip_x(event), y = client_dip_y(event);
        if (!ui_call_scene_contains(scene, x, y)) return false;
        window_focus(g_app.window);
        const auto hit = ui_call_scene_hit_test(scene, x, y);
        if (input_double(event) && hit.control == UiCallControl::none && hit.user_id) {
            activate(UiCallControl::tile_fullscreen, hit.user_id);
            return true;
        }
        if (hit.control != UiCallControl::none && !ui_call_control_enabled(scene, hit.control)) return true;
        view->pressed = hit.control;
        view->pressed_user = hit.user_id;
        if (hit.control != UiCallControl::none || hit.user_id) {
            ui_call_scene_set_pressed(&scene, hit.control);
            window_capture_pointer(g_app.window);
            view->captured = true;
            application_repaint();
        }
        return true;
    }
    if (input_release(event)) {
        const float x = client_dip_x(event), y = client_dip_y(event);
        const bool pressed = view->pressed != UiCallControl::none || view->pressed_user;
        const auto control = view->pressed;
        const u64 user = view->pressed_user;
        release_pointer();
#if defined(__ANDROID__)
        // A phone's panel: a participant of the preview opens their profile, a tap on a call's stage shows or hides its
        // header and drawer (call_phone.hpp).
        if (scene.phone != UiCallPhone::off && control == UiCallControl::none) {
            if (!ui_call_scene_contains(scene, x, y)) return pressed;
            // The floating tile: a tap grows it back into the call page (Discord's setMode(PANEL)).
            if (scene.phone == UiCallPhone::floating) {
                if (!view->expanding) expand_call();
                return true;
            }
            // The drawer is a surface of its own: a tap on its blank part does nothing; raised, a tap above it lowers
            // it.
            if (scene.phone == UiCallPhone::call && !view->chrome.hidden) {
                if (ui_rect_contains(scene.bar, x, y)) return true;
                if (view->rise_target > 0) {
                    raise_drawer(0, kDrawerRise, now_us());
                    return true;
                }
            }
            const auto at = ui_call_scene_hit_test(scene, x, y);
            const auto* tile = ui_call_scene_find_tile(scene, at.user_id);
            switch (call_phone_tap(scene.phone, at)) {
            case CallPhoneTap::profile:
                if (tile) application_profile_open(at.user_id, tile->display);
                break;
            case CallPhoneTap::chrome:
                call_phone_chrome_toggle(&view->chrome, clock_monotonic_milliseconds());
                application_repaint();
                break;
            default: break;
            }
            return true;
        }
#endif
        if (!pressed) return ui_call_scene_contains(scene, x, y);
        const auto hit = ui_call_scene_hit_test(scene, x, y);
        if (control != UiCallControl::none && hit.control == control) activate(control, user);
        else if (control == UiCallControl::none && user && hit.user_id == user && hit.control == UiCallControl::none)
            toggle_focus(user);
        application_repaint();
        return true;
    }
    if (event.type == EventType::wheel) {
        const UiPoint point = client_wheel_dip(event);
        if (!ui_call_scene_contains(scene, point.x, point.y)) return false;
        const bool horizontal = input_horizontal_wheel(event);
        const float pixels = static_cast<float>(horizontal ? event.wheel.dx120 : event.wheel.dy120) / 120.0f * 80;
        if (ui_call_scene_scroll(&scene, point.x, point.y, horizontal ? pixels : -pixels))
            application_repaint();
        return true;
    }
    if (input_other_button(event) && (event.flags & ev_double_click) == 0)
        return ui_call_scene_contains(scene, client_dip_x(event), client_dip_y(event));
    if (event.type == EventType::context_menu) {
        if ((event.flags & ev_keyboard) != 0) return false;
        const UiPoint point = client_context_dip(event);
        if (!ui_call_scene_contains(scene, point.x, point.y)) return false;
        ui_call_scene_hit_test(scene, point.x, point.y);
        return true;
    }
    return false;
}

bool application_call_header_search(float width, UiRect* field) noexcept {
    reset_value(field);
    if (!view) return false;
    view->search_width = 0;
    if (!view->open || !g_app.account_ui || g_app.login.visible || application_settings_active() ||
        view->split_width > 0)
        return false;
    if (view->fullscreen) return true;
    const UiRect viewport = call_viewport();
    *field = ui_call_header_layout({viewport.left, viewport.top, viewport.right, viewport.top + kUiCallHeaderHeight},
                                   chat_available(view->channel_id), width)
                 .search;
    if (ui_rect_has_area(*field)) view->search_width = width;
    return true;
}

float application_call_chat_split(float available) noexcept {
    // The chat column keeps a readable width; the call keeps room for tiles.
    constexpr float kChatMinimum = 340, kChatMaximum = 520, kCallMinimum = 360;
    if (!view) return 0;
    float split = 0;
    if (view->open && view->chat_open && !view->fullscreen && available > 0) {
        const float chat = minimum(maximum(available * .4f, kChatMinimum), kChatMaximum);
        if (available - chat >= kCallMinimum) split = available - chat;
    }
    view->split_width = split;
    return split;
}

void application_call_toggle_tile_fullscreen(u64 tile_id) noexcept {
    if (view && view->open && tile_id) activate(UiCallControl::tile_fullscreen, tile_id);
}

void application_call_release() noexcept {
    application_call_close();
}

#if defined(__ANDROID__)
bool application_call_preview(u64 channel_id) noexcept {
    if (!g_app.account_ui || g_app.login.visible || !channel_id || !ensure_view()) return false;
    application_call_close();
    open_view(channel_id, 0, true);
    view->preview = true;
    view->sheet_shown = view->scrolling = false;
    reset_value(&view->sheet);
    // Its height from the start: the sheet slides in from below by exactly that.
    view->preview_count = project_participants(channel_id);
    application_request_frame();
    application_repaint();
    return true;
}

bool application_call_touch_gesture(const UiGestureEvent& event, u64 now_us) noexcept {
    if (!view || !view->open || !scene_visible()) return false;
    const bool start = event.kind == UiGestureKind::pan_start, end =
        event.kind == UiGestureKind::pan_end || event.kind == UiGestureKind::cancel;
    if (view->preview) {
        if (!view->sheet_shown || view->sheet.closing) return false;
        if (view->sheet.held) {
            if (event.kind == UiGestureKind::pan) touch_sheet_drag(&view->sheet, event.dy, now_us);
            else if (end)
                touch_sheet_release(&view->sheet, event.kind == UiGestureKind::pan_end ? event.vy : 0, now_us);
            return true;
        }
        if (!start || event.y - event.dy < view->sheet_rect.top + view->sheet.offset.value) return false;
        if (event.axis == UiGestureAxis::vertical) touch_sheet_drag(&view->sheet, event.dy, now_us);
        return true;
    }
    if (view->floating) {
        // The floating tile: a pan that starts on it carries it, the tile following the finger on Discord's drawer
        // spring; released, it goes to the border point its speed picks (call_phone_pip_release).
        if (start) {
            view->pip_held = ui_call_scene_contains(view->scene, event.x - event.dx, event.y - event.dy);
            view->pip_grab_x = view->pip_x.value;
            view->pip_grab_y = view->pip_y.value;
        }
        if (!view->pip_held) return false;
        if (end) {
            view->pip_held = false;
            const bool flung = event.kind == UiGestureKind::pan_end;
            const float vx = flung ? event.vx : 0, vy = flung ? event.vy : 0, half = kCallPhonePipSize * .5f;
            view->pip = call_phone_pip_release(pip_region(), view->pip_grab_x + half, view->pip_grab_y + half, vx, vy);
            ui_spring_step(&view->pip_x, now_us);
            ui_spring_step(&view->pip_y, now_us);
            ui_spring_set(&view->pip_x, view->pip_x.value, vx, now_us);
            ui_spring_set(&view->pip_y, view->pip_y.value, vy, now_us);
            view->pip_x.target = view->pip_y.target = -1;
            pip_follow(now_us);
        } else {
            view->pip_grab_x += event.dx;
            view->pip_grab_y += event.dy;
            ui_spring_animate(&view->pip_x, kPipHeld, view->pip_grab_x, .5f, now_us);
            ui_spring_animate(&view->pip_y, kPipHeld, view->pip_grab_y, .5f, now_us);
        }
        application_repaint();
        return true;
    }
    // The call page: a vertical pan that starts on the drawer raises or lowers it, its rows scrolling instead once it
    // is at the top; one elsewhere scrolls the tiles (more than fit), not the chat under it.
    const UiCallScene& scene = view->scene;
    float mid = 0, top = 0;
    drawer_rests(&mid, &top);
    if (start) {
        const float x = event.x - event.dx, y = event.y - event.dy;
        const bool vertical = event.axis == UiGestureAxis::vertical;
        view->drawer_held = vertical && scene.phone == UiCallPhone::call && !view->chrome.hidden &&
                            ui_rect_contains(scene.bar, x, y);
        view->rows_scrolling = view->drawer_held && view->rise_target >= top && scene.drawer_scroll_max > 0 &&
                               ui_rect_contains(scene.rows_clip, x, y) && (event.dy < 0 || view->drawer_scroll > 0);
        view->scrolling = vertical && !view->drawer_held && ui_call_scene_contains(scene, x, y);
    }
    if (view->drawer_held) {
        if (view->rows_scrolling) {
            if (!end) {
                view->drawer_scroll = clamp_value(view->drawer_scroll - event.dy, 0.f, scene.drawer_scroll_max);
                application_repaint();
            }
        } else if (end) {
            const float vy = event.kind == UiGestureKind::pan_end ? event.vy : 0, velocity = -vy;
            raise_drawer(call_phone_drawer_rest(view->rise_target, vy, mid, top), kDrawerRise, now_us, &velocity);
        } else raise_drawer(clamp_value(view->rise_target - event.dy, 0.f, top), kDrawerHeld, now_us);
        if (end) view->drawer_held = view->rows_scrolling = false;
        return true;
    }
    if (!view->scrolling) return false;
    if (end) view->scrolling = false;
    else if (ui_call_scene_scroll(&view->scene, event.x, event.y, -event.dy)) application_repaint();
    return true;
}

bool application_call_touch_frame(u64 present_us) noexcept {
    if (!view || !view->open) return false;
    bool rings = false;
    for (u32 i = 0; i < view->ring_count; ++i)
        rings = ui_spring_step(&view->rings[i].spring, present_us) || rings;
    if (!view->preview) {
        bool moving = rings || present_us < view->fade_us + kCallPhoneFadeMs * 1000;
        moving = ui_spring_step(&view->header_lift, present_us) || moving;
        moving = ui_spring_step(&view->drawer_drop, present_us) || moving;
        moving = ui_spring_step(&view->drawer_rise, present_us) || moving;
        moving = ui_spring_step(&view->pip_x, present_us) || moving;
        moving = ui_spring_step(&view->pip_y, present_us) || moving;
        const bool growing = ui_spring_step(&view->grow, present_us);
        moving = ui_spring_step(&view->shade, present_us) || growing || moving;
        if (view->floating && view->expanding && (!growing || view->grow.value > .995f)) {
            finish_expand(present_us);
            moving = true;
        }
        if (moving) application_repaint();
        return moving;
    }
    if (!view->sheet_shown) {
        // Slides up from below the window's bottom (Discord's sheet spring), all of it in sight once it rests.
        const UiRect window = application_viewport_dips();
        const UiInsets safe = application_touch_shell_safe_area();
        const float room = ui_rect_height(window) - safe.top - safe.bottom;
        view->sheet_shown = true;
        touch_sheet_open(&view->sheet,
                         minimum(ui_call_phone_preview_height(view->preview_count, ui_rect_height(window)), room), 0,
                         present_us);
        if (application_reduced_motion()) touch_sheet_reduce(&view->sheet, present_us);
    }
    const bool sliding = touch_sheet_step(&view->sheet, present_us), moving = sliding || rings;
    if (view->sheet.closing && !sliding && !view->sheet.held) {
        application_call_close();
        return float_call();
    }
    if (moving) application_repaint();
    return moving;
}

bool application_call_touch_back(u64 now_us) noexcept {
    if (!view || !view->open) return false;
    if (!view->preview) {
        if (view->rise_target > 0) raise_drawer(0, kDrawerRise, now_us);
        else if (!view->floating && view->scene.phone == UiCallPhone::call) collapse_call();
        else return false;
        return true;
    }
    if (view->sheet.closing) return false;
    touch_sheet_close(&view->sheet, now_us);
    application_request_frame();
    return true;
}

bool application_call_touch_contains(float x, float y) noexcept {
    return view && view->open && scene_visible() && ui_call_scene_contains(view->scene, x, y);
}

// The preview, the raised drawer and the call page (which back collapses) are what back has to close first.
bool application_call_touch_overlay() noexcept {
    return view && view->open &&
           (view->preview || view->rise_target > 0 || (!view->floating && view->scene.phone == UiCallPhone::call));
}

bool application_call_panel_action(u32 action) noexcept {
    if (!view || !view->open || !g_app.account_ui) return dismiss_popup();
    PopupScene& popup = g_app.popup_scene;
    u32 index = 0;
    while (index < popup.item_count && popup.items[index].action != action) ++index;
    const u64 channel = view->channel_id;
    if (action >= popup_action_call_member_first) {
        const u32 at = action - popup_action_call_member_first;
        const u64 user = at < view->scene.participant_count ? view->scene.participants[at].user_id : 0;
        dismiss_popup();
        return !user || application_profile_open(user, view->scene.viewport) || true;
    }
    auto& preferences = application_voice_preferences();
    switch (static_cast<CallPanelRow>(action - popup_action_call_panel_first)) {
    case CallPanelRow::invite:
        dismiss_popup();
        return true;
    case CallPanelRow::settings:
        dismiss_popup();
        return application_settings_open_key(utf8_literal("voice")) || true;
    case CallPanelRow::channel_settings:
        dismiss_popup();
        return application_channel_overview_open(channel) || true;
    default: return dismiss_popup();
    }
}
#endif
}
