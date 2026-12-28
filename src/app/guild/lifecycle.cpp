#include "lifecycle.hpp"
#include "control_rows.hpp"
#include "../shell/toast.hpp"
#include "channel_overview.hpp"
#include "../chat/composer/text_input.hpp"
#include "../shell/content_input.hpp"
#include "folders.hpp"
#include "settings/settings.hpp"
#include "../chat/messages/history.hpp"
#include "../settings/settings.hpp"
#include "../settings/layer.hpp"
#include "../settings/modal.hpp"
#include "../shell/state.hpp"
#include "../chat/composer/text_form.hpp"
#include "../settings/user_settings.hpp"
#include "../settings/streamer_mode.hpp"
#include "maicord/core/deadline.hpp"
#include "maicord/core/log.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/name_list.hpp"
#include "maicord/core/text_bank.hpp"
#include "maicord/core/time.hpp"
#include "maicord/model/guild/settings_model.hpp"
#include "maicord/platform/desktop/file_picker.hpp"
#include "maicord/protocol/encoding/json_ids.hpp"
#include "maicord/protocol/guild/assets.hpp"
#include "maicord/protocol/guild/folders.hpp"
#include "maicord/model/chat/bounded_edit.hpp"
#include "maicord/ui/guild/context_policy.hpp"
#include "maicord/ui/chat/messages/markdown.hpp"
#include "../account/account_access.hpp"

#include "maicord/core/virtual_memory.hpp"

namespace maicord::app_detail {
namespace {
constexpr u64 kPageOwner = 0x4D4149474C494645ull;
constexpr UiPageKey kPage{kPageOwner, 1};
constexpr u32 kControlCapacity = 12;
constexpr u32 kFolderNameCodepoints = 32;
constexpr u32 kNameBytes = kFolderNameCodepoints * 4;
static_assert(kFolderNameCodepoints * 4 <= kGuildFolderNameBytes);

enum class Mode : u8 { none, folder, privacy };
enum : u64 {
    control_name = 1,
    control_color,
    // Privacy settings, in the official client's order.
    control_privacy_dms,
    control_privacy_requests,
    control_privacy_activity,
    control_privacy_joining,
};

struct Owner : SettingsDialog {
    UiSettingsControl controls[kControlCapacity];
    UiSettingsControlPresentation presentation[kControlCapacity];
    UiSettingsAvatarMedia avatar_media[kControlCapacity];
    u32 control_count;
    UiSettingsEditor editor;
    UiSettingsFooter footer;
    MessageComposer model;
    BoundedEdit binding;
    char name[kNameBytes];
    Utf8View color_labels[1 + kGuildRoleColorCount];
    u64 palette_revision;
    char title[192];
    Mode mode;
    u64 lifetime, account_scope, profile_id;
    u64 guild_id, folder_id;
    u16 guild_generation;
    u32 color_index;
    // Privacy settings: the synced settings revision last projected.
    u64 settings_revision;
    bool failed;
    Utf8View status;
    char size_error[192];
    char banks[2][1024];
    u32 bank_index;
};
Owner* owner;
u64 lifetime_serial;

struct Background {
    u64 account_scope;
    u64 leave_guild, leave_request, leave_retry;
    u64 leave_revision;
    char leave_title[192], leave_context[512];
    u16 leave_title_bytes, leave_context_bytes;
    Utf8View leave_status;
    bool leave_queued, leave_owner, leave_dialog, leave_done;
    u64 reorder_guild, reorder_request, reorder_retry;
    u32 position_count;
    bool reorder_queued;
#if defined(MAICORD_TOUCH_SHELL)
    u64 adopt_guild, adopt_request, adopt_retry;
    bool adopt_queued;
#endif
    // Read only below position_count: a reset clears the members above and leaves these 12 KiB unwritten.
    GuildAdminPosition positions[kGuildAdminMaximumPositions];
};
Background g_background{};
inline void reset_background() noexcept {
    clear_bytes(&g_background, static_cast<u32>(offsetof(Background, positions)));
}

ChatStateStore& state() noexcept { return g_app.account_ui->chat_state; }
bool background_scope() noexcept {
    if (!g_app.account_ui) return false;
    if (g_background.account_scope != application_account_scope()) {
        reset_background();
        g_background.account_scope = application_account_scope();
    }
    return true;
}
bool lane_free() noexcept { return g_app.details_request_owner == MessageHistoryRequestOwner::none; }
inline void claim_lane(u64 id) noexcept {
    g_app.details_request_owner = MessageHistoryRequestOwner::channel_overview;
    g_app.details_request_id = id;
}
bool scope_current() noexcept {
    if (!owner || !application_account_available() || owner->account_scope != application_account_scope() ||
        owner->profile_id != g_app.account.status.profile_id)
        return false;
    if (owner->mode == Mode::privacy) {
        const auto* guild = chat_state_store_find_guild(state(), owner->guild_id);
        return guild && guild->generation == owner->guild_generation && !guild->unavailable;
    }
    if (owner->mode == Mode::folder) {
        ApplicationGuildFolder folder{};
        return application_guild_folders_folder(owner->folder_id, &folder);
    }
    return true;
}
bool editable() noexcept { return owner && owner->scene.active; }

using Bank = TextBank;

using Editors = SettingsEditors<&owner, editable>;
void load_editor(const Utf8View& text, u32 limit) noexcept {
    application_composer_text_input_suspend();
    const u32 bytes = minimum<u32>(text.bytes, kNameBytes);
    copy_bytes(owner->name, text.data, bytes);
    message_composer_refresh_borrowed(&owner->model, bytes);
    message_composer_set_selection(&owner->model, bytes, bytes);
    bounded_edit_bind(&owner->binding, &owner->model, limit, false, owner->lifetime, Editors::ready, &owner->model);
}
Utf8View editor_text() noexcept { return message_composer_text(owner->model); }

UiSettingsControl& add_control(u64 id, const Utf8View& label, const Utf8View& description, UiSettingsControlKind kind,
                               bool enabled, bool checked = false,
                               UiSettingsControlPresentation presentation = {UiSettingsVariant::standard, 0,
                                                                             kUiSettingsNoDefault}) noexcept {
    return control_row_add({owner->controls, owner->presentation, owner->avatar_media, &owner->control_count,
                            kControlCapacity},
                           id, label, description, kind, enabled, checked, presentation);
}
bool resolve_color(void*, u64 id, u32 choice, BackgroundTheme* theme) noexcept {
    if (id != control_color || choice > kGuildRoleColorCount) return false;
    const u32 color = choice ? kGuildRoleColors[choice - 1] : kGuildFolderDefaultColor;
    reset_value(theme);
    theme->colors[0] = color;
    theme->color_count = 1;
    return true;
}
Utf8View footer_status(Bank& bank) noexcept {
    (void)bank;
    if (owner->failed && owner->status.bytes) return owner->status;
    if (!application_account_connected()) return utf8_literal("Available when MaiCord is connected.");
    if (owner->mode == Mode::folder)
        return owner->status.bytes ? owner->status : utf8_literal("Only you can see folders.");
    return {};
}
void project_folder(Bank& bank) noexcept {
    auto& p = *owner;
    ApplicationGuildFolder folder{};
    const bool known = application_guild_folders_folder(p.folder_id, &folder);
    p.editor = settings_layer_editor_view(&p.layer, control_name, p.model,
                                          known ? bank.add({folder.placeholder, folder.placeholder_bytes})
                                                : utf8_literal("Folder name"),
                                          known);
    add_control(control_name, utf8_literal("Folder name"), {}, UiSettingsControlKind::edit, known).editor = &p.editor;
    p.color_labels[0] = utf8_literal("Default");
    for (u32 i = 0; i < kGuildRoleColorCount; ++i) p.color_labels[i + 1] = utf8_literal("Colour");
    auto& colors = add_control(control_color, utf8_literal("Folder colour"), {}, UiSettingsControlKind::swatches, known);
    colors.choices = {p.color_labels, kGuildRoleColorCount + 1};
    colors.selected_choice = p.color_index;
    p.footer = {footer_status(bank), utf8_literal("Done"), utf8_literal("Cancel"), true,
                known && application_account_connected(), false, p.failed};
    reset_value(&p.content.description);
}
// Privacy settings: the official client's per-server modal. Each switch edits one
// privacy.*_guild_ids list of the synced settings at once (batched into the
// settings-proto PATCH); USER_SETTINGS_PROTO_UPDATE repaints it live.
GuildPrivacyList privacy_list(u64 control) noexcept {
    return control == control_privacy_dms        ? GuildPrivacyList::direct_messages
           : control == control_privacy_requests ? GuildPrivacyList::message_requests
           : control == control_privacy_activity ? GuildPrivacyList::activity_status
                                                 : GuildPrivacyList::activity_joining;
}
bool privacy_allowed(u64 control) noexcept {
    return !application_user_settings_guild_restricted(privacy_list(control), owner->guild_id);
}
void project_privacy(Bank& bank) noexcept {
    auto& p = *owner;
    p.settings_revision = application_user_settings_revision();
    const bool connected = application_account_connected();
    const bool ready = application_user_settings_ready() && connected;
    const bool dms = privacy_allowed(control_privacy_dms);
    add_control(control_privacy_dms, utf8_literal("Direct messages"),
                utf8_literal("Members of this server can send me direct messages."),
                UiSettingsControlKind::toggle, ready, dms);
    add_control(control_privacy_requests, utf8_literal("Message requests"),
                utf8_literal("If direct messages are enabled, filter messages from server members you may not know."),
                UiSettingsControlKind::toggle, ready && dms, dms && privacy_allowed(control_privacy_requests));
    add_control(control_privacy_activity, utf8_literal("Activity status"),
                utf8_literal("Show my activity in this server."), UiSettingsControlKind::toggle, ready,
                privacy_allowed(control_privacy_activity));
    add_control(control_privacy_joining, utf8_literal("Activity joining"),
                utf8_literal("Members can join my activity in this server."), UiSettingsControlKind::toggle,
                ready, privacy_allowed(control_privacy_joining));
    const Utf8View failure = application_user_settings_failure();
    const Utf8View status = p.failed && p.status.bytes ? p.status
                            : failure.bytes            ? failure
                            : !connected               ? utf8_literal("Available when MaiCord is connected.")
                            : !ready                   ? utf8_literal("Loading your Discord settings\xE2\x80\xA6")
                                                       : Utf8View{};
    p.footer = {status, utf8_literal("Done"), utf8_literal("Global settings"), true, true, false,
                p.failed || failure.bytes != 0};
    const auto* guild = chat_state_store_find_guild(state(), p.guild_id);
    p.content.description = guild ? bank.add(chat_state_store_guild_name(state(), *guild)) : Utf8View{};
}
bool project() noexcept {
    if (!owner || !owner->scene.active) return true;
    auto& p = *owner;
    p.bank_index ^= 1;
    Bank bank{p.banks[p.bank_index], sizeof(p.banks[0]), 0};
    p.control_count = 0;
    if (p.mode == Mode::privacy) project_privacy(bank);
    else project_folder(bank);
    p.content.controls = {p.controls, p.control_count};
    p.content.presentation = p.presentation;
    p.content.avatar_media = p.avatar_media;
    p.content.footer = &p.footer;
    ++p.content.revision;
    return settings_modal_update(p);
}
bool repaint() noexcept { return settings_modal_present(project()); }

void save_folder() noexcept {
    auto& p = *owner;
    const u32 color = p.color_index && p.color_index <= kGuildRoleColorCount ? kGuildRoleColors[p.color_index - 1]
                                                                            : kGuildFolderDefaultColor;
    const auto result = application_guild_folders_edit(p.folder_id, editor_text(), color, p.color_index != 0);
    if (result == GuildFolderEditError::none || result == GuildFolderEditError::unchanged) {
        application_guild_lifecycle_close();
        return;
    }
    p.failed = true;
    p.status = utf8_literal("This folder couldn't be saved.");
}
void activate(SettingsLayer*, const SettingsLayerActivation& activation) noexcept  {
    auto& p = *owner;
    const auto target = activation.value.target;
    switch (target.kind) {
    case UiSettingsTargetKind::reset: {
        // Privacy: the secondary button opens the global DM settings, as
        // the official client's modal links to them.
        const bool privacy = p.mode == Mode::privacy;
        application_guild_lifecycle_close();
        if (privacy) application_settings_open_key(utf8_literal("content.dms"));
        return;
    }
    case UiSettingsTargetKind::close:
        application_guild_lifecycle_close();
        return;
    case UiSettingsTargetKind::save:
        if (p.mode == Mode::folder) save_folder();
        repaint();
        return;
    case UiSettingsTargetKind::control: break;
    default: return;
    }
    const u64 id = target.control_id;
    if (id == control_name) {
        settings_layer_focus(&p.layer, target);
        return;
    }
    if (!editable()) {
        return;
    } else if (id == control_color) {
        p.color_index = activation.value.selected_choice <= kGuildRoleColorCount ? activation.value.selected_choice : 0;
    } else if (p.mode == Mode::privacy && id >= control_privacy_dms && id <= control_privacy_joining) {
        // A switch on allows the server: its ID leaves the restricted list.
        const bool allowed = activation.value.checked;
        if (!application_user_settings_set_guild_restricted(privacy_list(id), p.guild_id, !allowed)) {
            p.failed = true;
            p.status = utf8_literal("This setting couldn\xE2\x80\x99t be changed right now.");
            repaint();
            return;
        }
        ui_settings_scene_animate_toggle(&p.scene, target, allowed, clock_monotonic_milliseconds());
    } else {
        return;
    }
    p.failed = false;
    repaint();
}
void choose(SettingsLayer*, u32) noexcept {}
bool edited(SettingsLayer*, u64 control) noexcept {
    if (control != control_name) return false;
    owner->failed = false;
    return true;
}
SettingsLayerEditor editor_hook(SettingsLayer*, u64 control) noexcept {
    return control != control_name ? SettingsLayerEditor{}
                                   : SettingsLayerEditor{&owner->model, &owner->binding, false};
}
constexpr SettingsLayerHooks kHooks{editor_hook, edited, activate, choose,
                                    [](SettingsLayer*) noexcept { application_guild_lifecycle_close(); },
                                    [](SettingsLayer*) noexcept { return repaint(); }, nullptr,
                                    [](SettingsLayer*) noexcept { return editable(); }};

bool ensure_owner() noexcept {
    if (owner) return true;
    owner = settings_modal_allocate<Owner>(kHooks);
    if (!owner) return false;
    message_composer_initialize(&owner->model, {owner->name, kNameBytes});
    return true;
}
bool can_open() noexcept {
    return application_account_available() && g_app.renderer_ready && !g_app.text_form && !application_channel_overview_active() &&
           ensure_owner();
}
// Callers check can_open() and fill their mode's fields first.
bool open_modal(Mode mode, Utf8View title, u64 focus) noexcept {
    settings_modal_yield();
    auto& p = *owner;
    const u32 title_bytes = minimum<u32>(title.bytes, sizeof(p.title));
    if (title.data != p.title) copy_bytes(p.title, title.data, title_bytes);
    // A previous modal's create request may still be outstanding; its
    // response is matched by ID and dropped.
    p.lifetime = ++lifetime_serial;
    p.mode = mode;
    p.account_scope = application_account_scope();
    p.profile_id = g_app.account.status.profile_id;
    p.failed = false;
    reset_value(&p.status);
    if (!settings_dialog_begin(p, kPage, {p.title, title_bytes})) return false;
    ui_settings_scene_bind_palette(&p.scene, {owner, resolve_color, ++p.palette_revision});
    if (settings_dialog_show(p, kPage, focus, true, project) && repaint()) return true;
    application_guild_lifecycle_close(false);
    return false;
}

bool leave_valid(TextFormOwnerKey key) noexcept {
    return background_scope() && key.scope == g_background.account_scope && g_background.leave_dialog &&
           key.item == g_background.leave_guild;
}
bool leave_save(TextFormOwnerKey key, Utf8View) noexcept {
    if (!leave_valid(key)) return true;
    auto& b = g_background;
    if (b.leave_owner || b.leave_done) return true;
    if (b.leave_queued || b.leave_request) return false;
    b.leave_queued = true;
    b.leave_status = utf8_literal("Leaving\xE2\x80\xA6");
    ++b.leave_revision;
    pump_message_history();
    return false;
}
ApplicationTextFormProgress leave_progress(TextFormOwnerKey) noexcept {
    auto& b = g_background;
    ApplicationTextFormProgress progress{};
    progress.status = b.leave_status;
    progress.revision = b.leave_revision;
    progress.editable = false;
    progress.accept = b.leave_owner ? utf8_literal("Got it") : utf8_literal("Leave server");
    progress.can_accept = b.leave_owner || (!b.leave_queued && !b.leave_request);
    progress.can_cancel = !b.leave_owner;
    progress.complete = b.leave_done || !chat_state_store_find_guild(state(), b.leave_guild);
    return progress;
}
void leave_closed(TextFormOwnerKey) noexcept {
    g_background.leave_dialog = false;
    // An unsent leave is dropped with its dialog; one in flight finishes.
    g_background.leave_queued = false;
}

Utf8View failure(const RestClientResponse& response) noexcept {
    if (!response.transport_ok()) return utf8_literal("Couldn't reach Discord. Try again.");
    if (response.status_code == 429) return utf8_literal("Slow down. Try again in a moment.");
    if (response.status_code == 403) return utf8_literal("You are not allowed to do this.");
    return {};
}
}

bool application_guild_lifecycle_open_folder(u64 folder_id) noexcept {
    ApplicationGuildFolder folder{};
    if (!folder_id || !application_guild_folders_folder(folder_id, &folder) || !can_open()) return false;
    owner->folder_id = folder_id;
    owner->color_index = 0;
    for (u32 i = 0; folder.has_color && i < kGuildRoleColorCount; ++i)
        if (kGuildRoleColors[i] == folder.color) owner->color_index = i + 1;
    if (!open_modal(Mode::folder, utf8_literal("Folder settings"), control_name)) return false;
    // A longer name set elsewhere stays editable; new text keeps the limit.
    const u32 existing = utf8_validate({folder.name, folder.name_bytes}).codepoints;
    load_editor({folder.name, folder.name_bytes}, maximum(kFolderNameCodepoints, existing));
    return repaint();
}

bool application_guild_lifecycle_open_privacy(u64 guild_id) noexcept {
    const auto* guild = application_account_available() ? chat_state_store_find_guild(state(), guild_id) : nullptr;
    if (!guild || guild->unavailable || !can_open()) return false;
    owner->guild_id = guild_id;
    owner->guild_generation = guild->generation;
    owner->settings_revision = 0;
    return open_modal(Mode::privacy, utf8_literal("Privacy settings"), control_privacy_dms) && repaint();
}

bool application_guild_lifecycle_leave(u64 guild_id) noexcept {
    if (!application_account_available() || !background_scope() || g_app.text_form) return false;
    const auto& s = state();
    const auto* guild = chat_state_store_find_guild(s, guild_id);
    if (!guild || guild->unavailable) return false;
    auto& b = g_background;
    if (b.leave_request) return false;
    b.leave_guild = guild_id;
    b.leave_owner = guild_context_owner(s, guild_id);
    b.leave_done = b.leave_queued = false;
    reset_value(&b.leave_status);
    ++b.leave_revision;
    const Utf8View name = chat_state_store_guild_name(s, *guild);
    Bank title{b.leave_title, sizeof(b.leave_title), 0};
    Bank context{b.leave_context, sizeof(b.leave_context), 0};
    if (b.leave_owner) {
        title.add("You own this server");
        context.add("Transfer ownership of ");
        context.add(name);
        context.add(" to someone else in Server settings, or delete the server, before you leave.");
    } else {
        title.add("Leave \xE2\x80\x98");
        title.add(name);
        title.add("\xE2\x80\x99");
        context.add("Leave ");
        context.add(name);
        context.add("? To come back you need a new invite.");
    }
    b.leave_title_bytes = static_cast<u16>(title.used);
    b.leave_context_bytes = static_cast<u16>(context.used);
    ApplicationTextFormRequest request{{b.leave_title, b.leave_title_bytes},
                                       {b.leave_context, b.leave_context_bytes},
                                       {},
                                       b.leave_owner ? utf8_literal("Got it") : utf8_literal("Leave server"),
                                       {},
                                       {b.account_scope, 0x4C45415645, guild_id},
                                       leave_valid,
                                       leave_save,
                                       0,
                                       true};
    request.progress = leave_progress;
    request.closed = leave_closed;
    request.danger = !b.leave_owner;
    b.leave_dialog = true;
    if (!application_text_form_open(request)) {
        b.leave_dialog = false;
        return false;
    }
    return true;
}

bool application_guild_lifecycle_reorder_channels(u64 guild_id, ConstSlice<GuildAdminPosition> positions) noexcept {
    if (!application_account_available() || !background_scope() || !guild_id) return false;
    auto& b = g_background;
    if (b.reorder_queued || b.reorder_request) return false;
    copy_bytes(b.positions, positions.data, positions.count * static_cast<u32>(sizeof(GuildAdminPosition)));
    b.position_count = positions.count;
    b.reorder_guild = guild_id;
    b.reorder_queued = true;
    b.reorder_retry = 0;
    pump_message_history();
    return true;
}

#if defined(MAICORD_TOUCH_SHELL)
bool application_guild_lifecycle_adopt_tag(u64 guild_id) noexcept {
    if (!application_account_available() || !background_scope() || !guild_id) return false;
    auto& b = g_background;
    if (b.adopt_queued || b.adopt_request) return false;
    b.adopt_guild = guild_id;
    b.adopt_queued = true;
    b.adopt_retry = 0;
    pump_message_history();
    return true;
}

bool application_guild_lifecycle_adopting(u64 guild_id) noexcept {
    const auto& b = g_background;
    return guild_id && b.adopt_guild == guild_id && (b.adopt_queued || b.adopt_request);
}
#endif

void application_guild_lifecycle_frame() noexcept {}

bool application_guild_lifecycle_active() noexcept { return owner && owner->scene.active; }

void application_guild_lifecycle_close(bool restore_focus) noexcept {
    if (!owner || !owner->scene.active) return;
    settings_modal_suspend(*owner);
    settings_modal_close(*owner, restore_focus && application_account_available());
}

void application_guild_lifecycle_release() noexcept {
    application_guild_lifecycle_close(false);
    auto& b = g_background;
    application_cancel_request(account_module_guild_admin, b.leave_request);
    application_cancel_request(account_module_guild_admin, b.reorder_request);
#if defined(MAICORD_TOUCH_SHELL)
    application_cancel_request(account_module_guild_admin, b.adopt_request);
#endif
    reset_background();
    if (!owner) return;
    message_composer_release(&owner->model);
    settings_modal_free(owner);
}

bool application_guild_lifecycle_synchronize() noexcept {
    if (!owner || !owner->scene.active) return true;
    auto& p = *owner;
    if (!scope_current()) {
        application_guild_lifecycle_close(false);
        return true;
    }
    bool changed = false;
    // Privacy follows the synced settings: optimistic edits, PATCH results
    // and USER_SETTINGS_PROTO_UPDATE from other sessions.
    if (p.mode == Mode::privacy && p.settings_revision != application_user_settings_revision())
        changed = true;
    if (changed) return repaint();
    return settings_modal_refresh(p);
}

u64 application_guild_lifecycle_next_wake() noexcept {
    u64 wake = 0;
    const auto earliest = [&](u64 at) noexcept {
        const u64 due = at ? at : 1;
        wake = wake ? minimum(wake, due) : due;
    };
    if (g_background.leave_queued && !g_background.leave_request) earliest(g_background.leave_retry);
    if (g_background.reorder_queued && !g_background.reorder_request) earliest(g_background.reorder_retry);
#if defined(MAICORD_TOUCH_SHELL)
    if (g_background.adopt_queued && !g_background.adopt_request) earliest(g_background.adopt_retry);
#endif
    return wake;
}

// Sends a background admin request. A busy submit leaves it queued to retry shortly; any other
// outcome dequeues it, and a sent one takes the details lane.
static RestClientSubmitResult send_background(const GuildAdminRequest& request, u64 now, bool& queued, u64& retry,
                                              u64& request_id) noexcept {
    const u64 id = application_next_request_id();
    const auto submitted = account_module_guild_admin(g_app.account.instance, &request, id);
    if (submit_busy(submitted, retry, now, 50)) return submitted;
    queued = false;
    if (submitted.ok()) {
        request_id = id;
        claim_lane(id);
    }
    return submitted;
}

bool application_guild_lifecycle_submit(u64 now) noexcept {
    if (!g_app.account_ui || !lane_free() || !g_app.account.instance) return false;
    auto& b = g_background;
    if (b.leave_queued && !b.leave_request && (!b.leave_retry || b.leave_retry <= now) && background_scope()) {
        GuildAdminRequest request{};
        request.operation = GuildAdminOperation::guild_leave;
        request.guild_id = b.leave_guild;
        const auto sent = send_background(request, now, b.leave_queued, b.leave_retry, b.leave_request);
        if (!sent.ok() && sent.error != RestClientSubmitError::busy) {
            b.leave_status = utf8_literal("Couldn't leave this server. Try again.");
            ++b.leave_revision;
        }
        return sent.ok();
    }
    if (b.reorder_queued && !b.reorder_request && (!b.reorder_retry || b.reorder_retry <= now)) {
        GuildAdminRequest request{};
        request.operation = GuildAdminOperation::channel_reorder;
        request.guild_id = b.reorder_guild;
        request.positions = {b.positions, b.position_count};
        const auto sent = send_background(request, now, b.reorder_queued, b.reorder_retry, b.reorder_request);
        if (!sent.ok() && sent.error != RestClientSubmitError::busy)
            log_u64(LogLevel::warning, "guild_lifecycle", "reorder_submit_error", static_cast<u64>(sent.error));
        return sent.ok();
    }
#if defined(MAICORD_TOUCH_SHELL)
    if (b.adopt_queued && !b.adopt_request && (!b.adopt_retry || b.adopt_retry <= now) && background_scope()) {
        GuildAdminRequest request{};
        request.operation = GuildAdminOperation::identity_adopt;
        request.guild_id = b.adopt_guild;
        const auto sent = send_background(request, now, b.adopt_queued, b.adopt_retry, b.adopt_request);
        if (!sent.ok() && sent.error != RestClientSubmitError::busy)
            log_u64(LogLevel::warning, "guild_lifecycle", "adopt_submit_error", static_cast<u64>(sent.error));
        return sent.ok();
    }
#endif
    return false;
}

bool application_guild_lifecycle_owns_response(u64 request_id) noexcept {
    return request_id && (g_background.leave_request == request_id || g_background.reorder_request == request_id
#if defined(MAICORD_TOUCH_SHELL)
                          || g_background.adopt_request == request_id
#endif
    );
}

bool application_guild_lifecycle_response(const RestClientResponse& response, Utf8View body) noexcept {
    (void)body;
    if (!application_guild_lifecycle_owns_response(response.request_id)) return false;
    const bool ok = response.succeeded();
    auto& b = g_background;
    if (response.request_id == b.leave_request) {
        b.leave_request = 0;
        if (ok) {
            // GUILD_DELETE removes the server; the dialog closes on success.
            b.leave_done = true;
            reset_value(&b.leave_status);
        } else {
            const auto text = failure(response);
            b.leave_status = text.bytes ? text : utf8_literal("Couldn't leave this server. Try again.");
        }
        ++b.leave_revision;
        application_request_frame();
        return true;
    }
    if (response.request_id == b.reorder_request) {
        b.reorder_request = 0;
        // CHANNEL_UPDATE events move the rows; a refusal leaves them in place.
        if (!ok) log_u64(LogLevel::warning, "guild_lifecycle", "reorder_status", response.status_code);
        return true;
    }
#if defined(MAICORD_TOUCH_SHELL)
    if (response.request_id == b.adopt_request) {
        // The account's USER_UPDATE shows the tag it wears; a refusal leaves the Adopt Tag button.
        b.adopt_request = 0;
        if (!ok) log_u64(LogLevel::warning, "guild_lifecycle", "adopt_status", response.status_code);
        application_request_frame();
        return true;
    }
#endif
    return true;
}

u64 application_guild_lifecycle_caret_wake() noexcept {
    return application_guild_lifecycle_active() ? settings_layer_next_wake(owner->layer) : 0;
}

SettingsLayer* application_guild_lifecycle_settings_layer() noexcept {
    return owner ? &owner->layer : nullptr;
}

}
