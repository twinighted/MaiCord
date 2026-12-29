#include "../shell/load_trace.hpp"
#include "maicord/core/memory.hpp"
#include "channel_authority.hpp"
#include "channel_snapshots.hpp"

#include "../account/application_account_module.hpp"
#include "composer/composer.hpp"
#include "composer/attachments.hpp"
#include "composer/text_input.hpp"
#include "composer/input.hpp"
#include "messages/edit.hpp"
#include "messages/history_decode.hpp"
#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/ui/chat/messages/text_presentation.hpp"
#include "../shell/state.hpp"
#include "../shell/quick_switcher.hpp"
#include "../shell/ui_runtime.hpp"
#include "../shell/shutdown_metrics.hpp"
#include "../account/login/ui.hpp"
#include "../account/account_pump.hpp"
#include "../notifications/notifications.hpp"
#include "../chat/application_channel_memory.hpp"
#include "../packages/packages.hpp"
#include "../media/video.hpp"
#include "../media/image_viewer.hpp"
#include "maicord/core/heap.hpp"
#include "maicord/render/d3d11/renderer.hpp"
#include "../voice/application_voice_message.hpp"

#include "maicord/app/guild/member_list_channel_binding.hpp"
#include "maicord/app/chat/composer/message_composer_controller.hpp"
#include "maicord/app/chat/messages/history_sync.hpp"
#include "maicord/app/chat/messages/reaction_viewer_controller.hpp"
#include "maicord/core/log.hpp"
#include "maicord/core/time.hpp"
#include "../account/account_ui_runtime.hpp"
#include "../settings/settings.hpp"
#include "../settings/settings_internal.hpp"

namespace maicord::app_detail {

bool application_channel_messages_paused() noexcept {
    if (!g_app.preferences.pause_server_messages || !g_app.account_ui) return false;
    const ChatStateStore& state = g_app.account_ui->chat_state;
    if (!state.selected_channel_id) return false;
    const ChannelRecord* channel = chat_state_store_find_channel(state, state.selected_channel_id);
    // DMs and group DMs (no guild) always load; a server channel does not unless the user turns the setting off.
    return channel && channel->guild_id != 0;
}

void application_cache_clear() noexcept {
    // Same owners a channel switch releases: retained snapshots, decode pages, cached pictures and emoji memos,
    // media failure records, animation frames, account media caches, decoded videos, GPU media atlases and pages.
    application_channel_snapshots_begin_switch(0);
    application_channel_snapshots_reset();
    if (g_app.account_ui) application_history_decode_storage_trim(*g_app.account_ui);
    reset_value<MessageHistoryCatchup>(&g_app.message_catchup);
    reset_value<MessageHistoryOlder>(&g_app.message_older);
    reset_value<AttachmentRefresh>(&g_app.attachment_refresh);
    reset_value<ReplyReferenceRefresh>(&g_app.reply_refresh);
    message_media_controller_clear_channel(&g_app.message_media);
    reset_value<MediaAssetFailures>(&g_app.media_failures);
    animation_visual_runtime_reset(&g_app.animations);
    if (g_app.account.instance && g_app.account.status.running) {
        account_module_media_clear_caches(g_app.account.instance);
        account_module_media_release_videos(g_app.account.instance);
    }
    // Polls of the visible channel stay; other channels' polls and text pages return.
    if (g_app.account_ui)
        message_poll_store_trim_channel(&g_app.account_ui->message_poll_store,
                                        g_app.account_ui->active_channel_id);
    application_image_viewer_close();
    if (g_app.renderer_ready) renderer_channel_media_release(&g_app.renderer);
    // Visible pictures and avatars are loaded again by the next media scan.
    g_app.message_media.scan_pending = true;
    // The deleted and edited message log is part of the cache: Clear RAM and Deep Sleep wipe it from disk.
    message_log_wipe();
    message_log_reveal_clear();
    heap_trim();
    application_repaint();
    LogEvent("cache_cleared").write(LogLevel::info, "media");
}

void application_deep_sleep_enter() noexcept {
    if (g_app.deep_sleep_active) {
        g_app.deep_sleep_requested = false;
        return;
    }
    // Called from a Settings/caption message handler: keep the UI alive until window_pump returns and the turn
    // reaches its next boundary. The loop starts the actual teardown there.
    if (g_app.window_dispatch_active) {
        g_app.deep_sleep_requested = true;
        return;
    }
    g_app.deep_sleep_requested = false;
    g_app.deep_sleep_active = true;
    g_app.deep_sleep_channel_id =
        g_app.account_ui ? g_app.account_ui->chat_state.selected_channel_id : 0;
    g_app.deep_sleep_guild_id =
        g_app.account_ui ? g_app.account_ui->chat_state.selected_guild_id : 0;
    g_app.deep_sleep_resume_state_pending = false;
    if (g_app.settings) application_settings_close();
    application_cache_clear();
    application_prepare_account_stop();
    if (!application_release_attachments())
        log_write(LogLevel::warning, "attachments", "deep_sleep_release_pending");
    application_release_account_ui(g_app);
    application_release_login_ui();
    application_release_widget_storage(g_app);
    application_notifications_release(&g_app);
    g_app.renderer_ready = false;
    renderer_shutdown(&g_app.renderer);
    message_composer_release(&g_app.message_composer);
    application_packages_release();
    // Flush pending preference saves and retire the writer thread; the next save creates it again (wake persists
    // the Deep Sleep preference change through that lazy path).
    application_preferences_shutdown();
    message_view_runtime_release(&g_app.message_view);
    reset_value(&g_app.message_view.timeline);
    reset_value(&g_app.message_pump);
    reset_value(&g_app.message_scene);
    heap_trim();
    auto_deep_sleep_wait_shown(g_app.auto_deep_sleep);
    g_app.hidden_frame_last_present_ms = 0;
    if (g_app.window) window_show(g_app.window, ShowMode::hide);
    log_write(LogLevel::info, "platform", "deep_sleep_enter");
}

namespace {
// Frees everything the wake built up to the failing step, leaving the app able to retry a later wake.
void release_wake_rebuild() noexcept {
    application_release_account_ui(g_app);
    application_release_login_ui();
    application_release_widget_storage(g_app);
    message_composer_release(&g_app.message_composer);
    if (g_app.renderer_ready) {
        g_app.renderer_ready = false;
        renderer_shutdown(&g_app.renderer);
    }
    message_view_runtime_release(&g_app.message_view);
    reset_value(&g_app.message_view.timeline);
    reset_value(&g_app.message_pump);
    reset_value(&g_app.message_scene);
    heap_trim();
}
} // namespace

bool application_deep_sleep_leave() noexcept {
    if (!g_app.deep_sleep_active) return true;
    if (!g_app.window) return false;
    const u64 channel_id = g_app.deep_sleep_channel_id;
    const u64 guild_id = g_app.deep_sleep_guild_id;
    const u64 profile_id = g_app.account.status.profile_id;
    const MessageViewRuntimeResult view = message_view_runtime_initialize(
        &g_app.message_view, ui_extent_units(kUiBootstrapMessageRowHeight), 1, true);
    if (!view.ok()) {
        log_u64(LogLevel::error, "ui", "deep_sleep_message_view_failed", static_cast<u64>(view.error));
        release_wake_rebuild();
        return false;
    }
    if (!renderer_initialize(&g_app.renderer, renderer_window_surface(g_app.window))) {
        log_write(LogLevel::error, "gpu", "deep_sleep_renderer_failed");
        release_wake_rebuild();
        return false;
    }
    g_app.renderer_ready = true;
    renderer_set_dpi(&g_app.renderer, application_zoomed_dpi(g_app.renderer.dpi));
    g_app.renderer.zoom_lens = &g_app.image_zoom.lens;
    if (!application_initialize_ui_runtime()) {
        log_write(LogLevel::error, "ui", "deep_sleep_ui_failed");
        release_wake_rebuild();
        return false;
    }
    if (!application_initialize_account_ui(g_app)) {
        log_write(LogLevel::error, "ui", "deep_sleep_account_ui_failed");
        release_wake_rebuild();
        return false;
    }
    application_channel_memory_start(profile_id);
    if (!application_notifications_initialize(&g_app))
        log_write(LogLevel::warning, "notifications", "deep_sleep_notifications_unavailable");
    else
        application_notifications_attach_window(&g_app);
    if (AccountUiRuntime* ui = g_app.account_ui) {
        ui->active_channel_id = 0;
        ui->chat_state.selected_channel_id = 0;
        // A guild selected without a channel restores its default channel: the guild ID marks the pending target.
        ui->chat_state.restore_channel_id = channel_id ? channel_id : guild_id;
        ui->chat_state.restore_guild_id = guild_id;
        ui->chat_state.restore_deadline_ms = 0;
        ui->chat_state.home_selected = guild_id == 0;
        ++ui->chat_state.selection_revision;
    }
    application_deep_sleep_resume_account_ui(profile_id);
    g_app.deep_sleep_channel_id = 0;
    g_app.deep_sleep_guild_id = 0;
    g_app.deep_sleep_resume_state_pending = profile_id != 0 && g_app.account.instance != nullptr;
    g_app.deep_sleep_requested = false;
    g_app.deep_sleep_active = false;
    // Do not re-arm until the revealed window has been shown once.
    auto_deep_sleep_wait_shown(g_app.auto_deep_sleep);
    g_app.hidden_frame_last_present_ms = 0;
    if (g_app.preferences.deep_sleep) {
        g_app.preferences.deep_sleep = false;
        application_preferences_apply();
        settings_detail::persist();
    }
    g_app.message_media.scan_pending = true;
    application_request_frame();
    application_repaint();
    LogEvent("deep_sleep_leave").write(LogLevel::info, "platform");
    return true;
}

bool synchronize_selected_channel() noexcept {
    if (!g_app.account_ui) return true;
    AccountUiRuntime& ui = *g_app.account_ui;
    ChatStateStore& state = ui.chat_state;
    const u64 now_ms = clock_monotonic_milliseconds();
    if (ui.observed_selection_revision == state.selection_revision || ui.active_channel_id == state.selected_channel_id) {
        if (state.selected_channel_id && state.selected_channel_id == g_app.member_list_scene.restore_channel_id)
            g_app.member_list_scene.restore_channel_id = 0;
        ui.observed_selection_revision = state.selection_revision;
        return synchronize_member_subscription(now_ms);
    }
    if (application_shown_channel_restoring(ui)) return true;
    application_video_leave_channel();
    g_app.context_focus = nullptr;
    application_composer_text_input_suspend();
    ui_button_keyboard_cancel(&g_app.button_keyboard);
    if (g_app.reaction_viewer.active && g_app.reaction_viewer.channel_id != state.selected_channel_id) {
        const ReactionViewerControllerResult closed =
            reaction_viewer_controller_close(&g_app.reaction_viewer_controller);
        if (!closed.ok()) {
            log_write(LogLevel::error, "reaction_viewer", "channel_switch_close_failed");
            return false;
        }
    }
    if (g_app.message_edit.editor_active && g_app.message_edit.channel_id != state.selected_channel_id &&
        !cancel_message_edit_editor()) {
        log_write(LogLevel::error, "message", "message_edit_channel_cancel_failed");
        return false;
    }
    stop_local_typing(ui.active_channel_id);
    end_message_composer_pointer_selection();
    application_voice_message_channel_changed(state.selected_channel_id);
    const MessageComposerControllerResult selected = message_composer_controller_select_channel(
        &ui.message_composer_controller, state.selected_channel_id);
    if (!selected.ok()) {
        log_u64(LogLevel::error, "message", "composer_channel_select_error",
                static_cast<u64>(selected.error));
        return false;
    }
    member_list_subscription_complete(&g_app.member_list_subscription);
    guild_member_store_clear_pins(&ui.guild_member_store);
    const u64 restore_channel_id = g_app.member_list_scene.restore_channel_id;
    const bool restoring_members = restore_channel_id &&
        (state.selected_channel_id == restore_channel_id ||
         (!state.selected_channel_id && state.restore_channel_id == restore_channel_id));
    if (!restoring_members) {
        g_app.member_list_scene.scroll_dips = 0;
        g_app.member_list_scene.focused_user_id = 0;
        g_app.member_list_scene.focused_source_index = kUiListNoSelection;
    }
    if (state.selected_channel_id || !state.restore_channel_id)
        g_app.member_list_scene.restore_channel_id = 0;
    // Leaving a channel frees everything the left channel held: every other retained snapshot, media
    // cache bytes, decoded history pools, GPU media atlas entries and animation frames, parsed emoji memos
    // and the image popout. The selected channel's snapshot (when prefetched) stays until the restore.
    message_log_reveal_clear();
    application_channel_snapshots_begin_switch(state.selected_channel_id);
    application_channel_snapshot_capture(ui.active_channel_id);
    reset_value<MessageHistoryCatchup>(&g_app.message_catchup);
    reset_value<MessageHistoryOlder>(&g_app.message_older);
    reset_value<AttachmentRefresh>(&g_app.attachment_refresh);
    reset_value<ReplyReferenceRefresh>(&g_app.reply_refresh);
    if (!message_timeline_reset(&g_app.message_view.timeline) ||
        !message_timeline_set_scroll(&g_app.message_view.timeline, 0, true)) {
        log_write(LogLevel::error, "app", "selected_channel_timeline_reset_failed");
        return false;
    }
    // Polls and their text of the channel being left return. The selected channel's polls stay: its restored
    // snapshot or prefetch already owns them, and trimming to another channel's id keeps them for the new view.
    message_poll_store_trim_channel(&ui.message_poll_store, state.selected_channel_id);
    const bool restored = application_channel_snapshot_restore(state.selected_channel_id);
    // Restore finished: release the temporary RAM snapshot pool; the selected channel's disk page stays for switching
    // back, and Clear RAM, Deep Sleep and log out remove the disk cache.
    application_channel_snapshots_release_ram();
    application_history_decode_storage_trim(ui);
    message_media_controller_clear_channel(&g_app.message_media);
    reset_value<MediaAssetFailures>(&g_app.media_failures);
    animation_visual_runtime_reset(&g_app.animations);
    if (g_app.account.instance && g_app.account.status.running) {
        account_module_media_clear_caches(g_app.account.instance);
        account_module_media_release_videos(g_app.account.instance);
    }
    application_image_viewer_close();
    if (g_app.renderer_ready) renderer_channel_media_release(&g_app.renderer);
    heap_trim();
    application_repaint();
    // "Don't check server messages" (on by default): a server channel gets no catch-up or history request.
    const bool paused = application_channel_messages_paused();
    g_app.message_pump.catchup_required = state.selected_channel_id != 0 && !paused;
    g_app.message_view.timeline.newer_refetch_required = state.selected_channel_id != 0 && !paused;
    if (state.selected_channel_id != 0 && !paused &&
#if defined(MAICORD_ACCOUNT_IMAGE)
        // Before READY or RESUMED settles the start, a retained window came from the account image (or was kept from
        // one): no Gateway session followed it, so its latest page decides it (message_timeline_reconcile_page).
        !(restored && g_app.startup_shell_provisional
              ? message_history_catchup_begin_reconcile(&g_app.message_catchup, &g_app.message_pump,
                                                        state.selected_channel_id, kMessageHistoryRequestLimit)
              : message_history_catchup_begin(&g_app.message_catchup, &g_app.message_pump,
                                              state.selected_channel_id, kMessageHistoryRequestLimit)) &&
#else
        !message_history_catchup_begin(&g_app.message_catchup, &g_app.message_pump,
                                       state.selected_channel_id, kMessageHistoryRequestLimit) &&
#endif
        !restored) {
        log_write(LogLevel::error, "app", "selected_channel_catchup_begin_failed");
        return false;
    }
    // A retained window that holds the channel's last message needs no newer page, as Discord's client reads it.
    const ChannelRecord* channel = chat_state_store_find_channel(state, state.selected_channel_id);
    if (channel && channel->last_message_id &&
        g_app.message_catchup.state == MessageHistoryCatchupState::request_required &&
        g_app.message_catchup.cursor_after >= channel->last_message_id)
        message_history_catchup_complete(&g_app.message_catchup, &g_app.message_pump);
    // Commit the observation only after every derived owner accepted the
    // transition, so a transient allocation failure remains retryable.
    ui.active_channel_id = state.selected_channel_id;
    application_quick_switcher_note_channel(ui.active_channel_id);
    const u64 epoch = g_app.load_trace.channel_epoch + 1;
    reset_value(&g_app.load_trace);
    g_app.load_trace.channel_epoch = epoch;
    g_app.load_trace.channel_started = clock_now();
    application_trace_load_stage("channel_selected");
    if (restored) {
        g_app.load_trace.history_ready = true;
        application_trace_load_stage("snapshot_restored");
    }
    ui.observed_selection_revision = state.selection_revision;
    LogEvent("selected")
        .field("guild_id", state.selected_guild_id)
        .field("channel_id", state.selected_channel_id)
        .write(LogLevel::info, "model");
    return synchronize_member_subscription(now_ms);
}

}
