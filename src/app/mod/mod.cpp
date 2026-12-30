// MaiCord Mobile's hub (include/maicord/app/mod/mod.hpp): the RAM-only message log on the Android client, the
// switch file, Clear RAM, Restart app and clean tracking links. The keep store (src/app/plugins/keep.cpp) is the
// host's own RAM-only store of tombstones and earlier edits; this file is the part of src/app/plugins/pipeline_host.cpp
// that feeds it from the Gateway and puts its tombstones back on screen, for a phone that loads no plugins.
#include "maicord/app/mod/mod.hpp"
#if defined(__ANDROID__)

#include "../account/account_ui_runtime.hpp"
#include "../settings/catalog.hpp"
#include "../settings/settings.hpp"
#include "../shell/shutdown_metrics.hpp"
#include "../shell/state.hpp"
#include "../shell/toast.hpp"
#include "maicord/app/chat/messages/timeline.hpp"
#include "maicord/app/gateway/client_dispatch.hpp"
#include "maicord/app/plugins/keep.hpp"
#include "maicord/core/android/jni.hpp"
#include "maicord/core/android/jni_scope.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/heap.hpp"
#include "maicord/core/log.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/time.hpp"
#include "maicord/core/utf.hpp"
#include "maicord/core/virtual_memory.hpp"
#include "maicord/model/chat/message_composer.hpp"
#include "maicord/model/chat/message_store.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/os/file.hpp"
#include "maicord/sys/linux/calls.hpp"

namespace maicord::app_detail {
namespace {

struct ModFlags {
    bool keep_deleted; // deleted messages stay in chat, muted, in RAM only
    bool keep_edits;   // earlier texts of edited messages stay in the keep store, in RAM only
    bool clean_links;  // tracking parameters leave links in the composer before a send or an edit
};

// Everything the hub remembers: the switches and what the last poll saw (so an unchanged timeline costs a few
// integer comparisons and no work). Zero-initialised: no dynamic initializer.
struct ModState {
    ModFlags flags;
    bool loaded;
    u64 profile;
    // The timeline and keep store the tombstones were restored for (the stock pipeline's Seen).
    u64 seen_channel;
    u32 seen_generation, seen_pages, seen_created, seen_deleted, seen_kept;
    char link_buffer[kMessageComposerMaximumBytes];
};

ModState& state() noexcept {
    static ModState s;
    return s;
}

// ---- mod.bin: the switches, in the app's files directory -------------------------------------------------------------

constexpr wchar_t kSwitchFile[] = L"mod.bin";
constexpr u32 kSwitchMagic = 0x31444F4Du; // "MOD1"
constexpr u8 kKeepDeletedBit = 1, kKeepEditsBit = 2, kCleanLinksBit = 4;

struct SwitchRecord {
    u32 magic;
    u32 checksum;
    u8 flags;
    u8 reserved[3];
};
static_assert(sizeof(SwitchRecord) == 12);

u32 switch_checksum(const u8* bytes, u32 count) noexcept {
    u32 hash = 2166136261u;
    for (u32 i = 0; i < count; ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

void load_switches(ModState& s) noexcept {
    s.loaded = true;
    wchar_t path[512];
    if (!state_path(path, 512, kSwitchFile).ok()) return;
    const FileHandle file = file_open(path, {FileAccess::read, FileCreate::existing, kFileShareRead, kFileSequential});
    if (file == INVALID_HANDLE_VALUE) return;
    SwitchRecord record{};
    u32 read = 0;
    const bool whole = file_read(file, &record, sizeof(record), &read);
    file_close(file);
    const u32 stored = record.checksum;
    record.checksum = 0; // the checksum covers the record with its own field zero (save_switches hashes it so)
    if (!whole || read != sizeof(record) || record.magic != kSwitchMagic || record.reserved[0] || record.reserved[1] ||
        record.reserved[2] || (record.flags & ~(kKeepDeletedBit | kKeepEditsBit | kCleanLinksBit)) ||
        stored != switch_checksum(reinterpret_cast<const u8*>(&record), sizeof(record)))
        return;
    s.flags.keep_deleted = (record.flags & kKeepDeletedBit) != 0;
    s.flags.keep_edits = (record.flags & kKeepEditsBit) != 0;
    s.flags.clean_links = (record.flags & kCleanLinksBit) != 0;
}

void save_switches(const ModState& s) noexcept {
    SwitchRecord record{};
    record.magic = kSwitchMagic;
    record.flags = static_cast<u8>((s.flags.keep_deleted ? kKeepDeletedBit : 0) | (s.flags.keep_edits ? kKeepEditsBit : 0) |
                                   (s.flags.clean_links ? kCleanLinksBit : 0));
    record.checksum = switch_checksum(reinterpret_cast<const u8*>(&record), sizeof(record));
    wchar_t path[512];
    if (!state_path(path, 512, kSwitchFile, true).ok() || !file_write_new(path, &record, sizeof(record)))
        log_write(LogLevel::warning, "mod", "switches_not_saved");
}

// ---- the RAM-only message log ----------------------------------------------------------------------------------------

void install_retains() noexcept {
    g_message_retain_query = keep_is_deleted;
    g_app.message_view.timeline.retains = true;
}

void uninstall_retains() noexcept {
    if (g_message_retain_query == keep_is_deleted) g_message_retain_query = nullptr;
    g_app.message_view.timeline.retains = false;
}

// The tombstone rows of the timeline, removed (the keep store is gone or the account changed).
void drop_tombstone_rows() noexcept {
    auto& timeline = g_app.message_view.timeline;
    if (!timeline.store || !timeline.list) return;
    for (u32 i = timeline.store->count; i; --i) {
        const auto* record = message_store_ordered_record(*timeline.store, i - 1);
        if (record && record->delivery == MessageDeliveryState::retained) message_timeline_remove_local(&timeline, record->id);
    }
}

// Puts the open channel's kept tombstones back on the timeline when the window they belong to is resident again (the
// timeline was rebuilt, gained a page or a message, or the open channel or the kept set changed).
bool restore_tombstones() noexcept {
    if (!g_app.account_ui || !keep_stats().messages) return false;
    const u64 channel_id = g_app.account_ui->active_channel_id;
    auto& timeline = g_app.message_view.timeline;
    if (!channel_id || !timeline.store || !timeline.list) return false;
    KeepMessage kept[kKeepPerChannelMax];
    const u32 count = keep_tombstones(channel_id, kept, kKeepPerChannelMax);
    bool changed = false;
    for (u32 i = 0; i < count && i < kKeepPerChannelMax; ++i) {
        if (message_store_find(*timeline.store, kept[i].message_id).ok()) continue;
        MessageInput input{};
        input.id = kept[i].message_id;
        input.channel_id = channel_id;
        input.author_id = kept[i].author_id;
        input.timestamp_ms = kept[i].timestamp_ms;
        input.edited_timestamp_ms = kept[i].edited_ms;
        input.content = kept[i].content;
        input.delivery = MessageDeliveryState::retained;
        changed = message_timeline_insert_retained(&timeline, input).mutation.inserted || changed;
    }
    return changed;
}

// A resident message of the open channel with its text, or null.
const MessageRecord* resident(u64 channel_id, u64 message_id, Utf8View* content) noexcept {
    const auto& store = g_app.message_view.store;
    const auto found = message_store_find(store, message_id);
    const auto* record = found.ok() ? message_store_resolve(store, found.handle) : nullptr;
    if (!record || (channel_id && record->channel_id != channel_id)) return nullptr;
    if (content)
        *content = record->content_availability == MessageContentAvailability::available
                       ? message_store_content(store, found.handle)
                       : Utf8View{};
    return record;
}

Utf8View author_name(const MessageRecord& record) noexcept {
    const auto* ui = g_app.account_ui;
    const auto* user = ui && record.author_id ? user_store_find(ui->user_store, record.author_id) : nullptr;
    return user ? user_store_name(ui->user_store, *user) : Utf8View{};
}

void deleted_message(u64 channel_id, u64 message_id) noexcept {
    if (!state().flags.keep_deleted) return;
    Utf8View content{};
    const MessageRecord* record = resident(channel_id, message_id, &content);
    if (!record || record->delivery != MessageDeliveryState::authoritative || !content.bytes) return;
    const KeepMessage message{record->channel_id, record->id, record->author_id, record->timestamp_ms,
                              record->edited_timestamp_ms, content, author_name(*record)};
    keep_deleted(message);
}

// Before the pump applies MESSAGE_UPDATE: the resident copy is still the text before the edit.
void edited_message(const GatewayClientEvent& event, ConstSlice<u8> payload) noexcept {
    if (!state().flags.keep_edits) return;
    GatewayMessageEvent message{};
    if (!gateway_client_event_as_message(event, payload, &message)) return;
    Utf8View before_content{};
    const MessageRecord* record = resident(message.channel_id, message.id, &before_content);
    if (!record || record->delivery != MessageDeliveryState::authoritative || !before_content.bytes ||
        !(message.fields & gateway_message_field_content) || !message.content.bytes ||
        utf8_equal(before_content, message.content))
        return;
    const KeepMessage before{record->channel_id, record->id, record->author_id, record->timestamp_ms,
                             record->edited_timestamp_ms, before_content, author_name(*record)};
    keep_edited(before, message.content,
                message.edited_timestamp_ms ? message.edited_timestamp_ms : clock_unix_milliseconds());
}

// ---- memory, restart and clean links ---------------------------------------------------------------------------------

// The process's resident set, from /proc/self/statm (the second number is resident pages), for Clear RAM's report.
u64 resident_bytes() noexcept {
    const FileHandle file =
        file_open(L"/proc/self/statm", {FileAccess::read, FileCreate::existing, kFileShareRead | kFileShareWrite,
                                        kFileSequential});
    if (file == INVALID_HANDLE_VALUE) return 0;
    char text[128];
    u32 read = 0;
    const bool whole = file_read(file, text, sizeof(text) - 1, &read);
    file_close(file);
    if (!whole) return 0;
    text[read] = 0;
    u32 at = 0;
    while (at < read && text[at] != ' ') ++at;
    while (at < read && text[at] == ' ') ++at;
    u64 pages = 0;
    while (at < read && text[at] >= '0' && text[at] <= '9') pages = pages * 10 + static_cast<u32>(text[at++] - '0');
    return pages * static_cast<u64>(pages_page_size());
}

u32 append_text(char* out, u32 at, const char* text) noexcept {
    for (; *text; ++text) out[at++] = *text;
    return at;
}

void show_clear_ram_toast(u32 kept, u64 freed) noexcept {
    static char text[128];
    u32 at = 0;
    const u64 tenths_mb = (freed / 1048576) * 10 + ((freed % 1048576) * 10 / 1048576);
    if (tenths_mb > 0) {
        at = append_text(text, at, "Clear RAM: freed ");
        at += decimal_write(text + at, static_cast<u32>(tenths_mb / 10));
        text[at++] = '.';
        text[at++] = static_cast<char>('0' + tenths_mb % 10);
        at = append_text(text, at, " MB");
        if (kept) {
            at = append_text(text, at, ", ");
            at += decimal_write(text + at, kept);
            at = append_text(text, at, kept == 1 ? " kept message erased" : " kept messages erased");
        }
    } else if (kept) {
        at = append_text(text, at, "RAM trimmed: ");
        at += decimal_write(text + at, kept);
        at = append_text(text, at, kept == 1 ? " kept message erased" : " kept messages erased");
    } else {
        at = append_text(text, at, "RAM trimmed");
    }
    application_toast_show(UiToastKind::success, {text, at});
}

bool clear_ram() noexcept {
    ModState& s = state();
    const u32 kept = keep_stats().messages;
    const u64 before = resident_bytes();
    keep_clear();
    drop_tombstone_rows();
    heap_trim();
    const u64 after = resident_bytes();
    const u64 freed = before > after ? before - after : 0;
    s.seen_kept = 0xFFFFFFFFu;
    s.seen_channel = 0;
    show_clear_ram_toast(kept, freed);
    application_request_frame();
    return true;
}

// Launches a new activity for this app in a cleared task and ends the process (MainActivity.restart): the next
// activity starts a fresh client from the saved preferences and switches.
bool restart_app() noexcept {
    JniScope jni;
    if (!jni.ok()) return false;
    const jclass type = jni_app_class(jni, "io.github.maj113.MaiCord.MainActivity");
    if (!type) return false;
    const jmethodID restart = jni.env->GetStaticMethodID(type, "restart", "(Landroid/content/Context;)V");
    if (!restart) {
        jni_exception_clear(jni.env);
        return false;
    }
    application_preferences_flush(200);
    application_persist_drafts_on_exit();
    jni.env->CallStaticVoidMethod(type, restart, jni_context());
    if (jni_exception_clear(jni.env)) return false;
    // MainActivity.restart ends the process itself; exit if the runtime let the call return.
    sys_exit_group(0);
}

// ---- clean tracking links --------------------------------------------------------------------------------------------

char ascii_lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c | 0x20) : c;
}

bool name_is(const char* name, u32 length, const char* expected) noexcept {
    u32 i = 0;
    for (; i < length && expected[i]; ++i)
        if (ascii_lower(name[i]) != expected[i]) return false;
    return i == length && !expected[i];
}

// Query parameters that only track the click: removed from a link before it is sent.
bool tracking_parameter(const char* name, u32 length) noexcept {
    if (length >= 4 && ascii_lower(name[0]) == 'u' && ascii_lower(name[1]) == 't' && ascii_lower(name[2]) == 'm' &&
        name[3] == '_')
        return true;
    static constexpr const char* kTrackers[] = {
        "fbclid", "gclid", "dclid", "msclkid", "twclid", "ttclid", "igshid", "si",     "mc_cid",
        "mc_eid", "yclid", "_hsenc", "_hsmi",  "vero_id", "wickedid", "li_fat_id"};
    for (const char* tracker : kTrackers)
        if (name_is(name, length, tracker)) return true;
    return false;
}

bool scheme_at(const char* input, u32 bytes, u32 at, u32* length) noexcept {
    const bool https = at + 8 <= bytes && ascii_lower(input[at]) == 'h' && ascii_lower(input[at + 1]) == 't' &&
                       ascii_lower(input[at + 2]) == 't' && ascii_lower(input[at + 3]) == 'p' && ascii_lower(input[at + 4]) == 's' &&
                       input[at + 5] == ':' && input[at + 6] == '/' && input[at + 7] == '/';
    const bool http = !https && at + 7 <= bytes && ascii_lower(input[at]) == 'h' && ascii_lower(input[at + 1]) == 't' &&
                      ascii_lower(input[at + 2]) == 't' && ascii_lower(input[at + 3]) == 'p' && input[at + 4] == ':' &&
                      input[at + 5] == '/' && input[at + 6] == '/';
    *length = https ? 8 : http ? 7 : 0;
    return *length != 0;
}

bool url_break(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '<' || c == '>' || c == '"' || c == '\'';
}

// `input` with the tracking parameters removed from every http(s) link, into `output` (at least `bytes` bytes). The
// result is never longer than the input.
u32 clean_links(const char* input, u32 bytes, char* output) noexcept {
    u32 out = 0, i = 0;
    while (i < bytes) {
        u32 scheme = 0;
        if (!scheme_at(input, bytes, i, &scheme)) {
            output[out++] = input[i++];
            continue;
        }
        u32 end = i + scheme;
        while (end < bytes && !url_break(input[end])) ++end;
        // Punctuation after a link is not part of it, so the query stays clean at the end of a sentence or bracket.
        u32 tail = end;
        while (tail > i + scheme) {
            const char c = input[tail - 1];
            if (c == ')' || c == ']' || c == '.' || c == ',' || c == ';' || c == '!' || c == '?') --tail;
            else break;
        }
        if (tail == i + scheme) {
            output[out++] = input[i++];
            continue;
        }
        u32 fragment = tail;
        for (u32 k = i + scheme; k < tail; ++k)
            if (input[k] == '#') {
                fragment = k;
                break;
            }
        u32 query = fragment;
        for (u32 k = i + scheme; k < fragment; ++k)
            if (input[k] == '?') {
                query = k;
                break;
            }
        for (u32 k = i; k < query; ++k) output[out++] = input[k];
        if (query < fragment) {
            // The '?' goes in first; it is taken back when every parameter was a tracker.
            const u32 mark = out;
            output[out++] = '?';
            bool kept = false;
            for (u32 k = query + 1; k < fragment;) {
                u32 next = k;
                while (next < fragment && input[next] != '&') ++next;
                u32 name_end = k;
                while (name_end < next && input[name_end] != '=') ++name_end;
                if (name_end > k && !tracking_parameter(input + k, name_end - k)) {
                    if (kept) output[out++] = '&';
                    for (u32 c = k; c < next; ++c) output[out++] = input[c];
                    kept = true;
                }
                k = next < fragment ? next + 1 : fragment;
            }
            if (!kept) out = mark;
        }
        for (u32 k = fragment; k < tail; ++k) output[out++] = input[k];
        i = tail;
    }
    return out;
}

} // namespace

void application_mod_initialize() noexcept {
    ModState& s = state();
    if (s.loaded) return;
    load_switches(s);
    s.profile = g_app.account.status.profile_id;
    if (s.flags.keep_deleted) install_retains();
}

void application_mod_shutdown() noexcept {
    uninstall_retains();
    drop_tombstone_rows();
    keep_clear();
}

void application_mod_gateway(const GatewayClientEvent& event, ConstSlice<u8> payload) noexcept {
    ModState& s = state();
    if (event.kind != GatewayClientEventKind::dispatch || (!s.flags.keep_deleted && !s.flags.keep_edits)) return;
    using K = GatewayClientDispatchKind;
    switch (event.dispatch_kind) {
    case K::message_update: edited_message(event, payload); break;
    case K::message_delete: {
        GatewayMessageDeleteEvent message{};
        if (gateway_client_event_as_message_delete(event, payload, &message)) deleted_message(message.channel_id, message.id);
        break;
    }
    case K::message_bulk_delete: {
        u64 ids[kGatewayBulkDeleteMaximumIds];
        GatewayMessageBulkDeleteEvent message{};
        if (!gateway_client_event_as_message_bulk_delete(event, payload, {ids, kGatewayBulkDeleteMaximumIds}, &message))
            break;
        for (u32 i = 0; i < message.id_count; ++i) deleted_message(message.channel_id, ids[i]);
        break;
    }
    default: break;
    }
}

void application_mod_poll() noexcept {
    ModState& s = state();
    if (!s.loaded) application_mod_initialize();
    const u64 profile = g_app.account.status.profile_id;
    if (s.profile != profile) {
        if (s.profile && keep_stats().messages) {
            drop_tombstone_rows();
            keep_clear();
        }
        s.profile = profile;
        s.seen_channel = 0;
    }
    // Starting an account resets the timeline's flags: put the retain query back on every change.
    if (s.flags.keep_deleted && (g_message_retain_query != keep_is_deleted || !g_app.message_view.timeline.retains))
        install_retains();
    if (!s.flags.keep_deleted) return;
    const u32 kept = keep_stats().messages;
    const auto& timeline = g_app.message_view.timeline;
    const u64 channel = g_app.account_ui ? g_app.account_ui->active_channel_id : 0;
    const u32 generation = timeline.reset_generation, pages = timeline.history_pages,
              created = timeline.store ? timeline.store->created : 0u, deleted = timeline.store ? timeline.store->deleted : 0u;
    if (channel != s.seen_channel || generation != s.seen_generation || pages != s.seen_pages || created != s.seen_created ||
        deleted != s.seen_deleted || kept != s.seen_kept) {
        s.seen_channel = channel;
        s.seen_generation = generation;
        s.seen_pages = pages;
        s.seen_created = created;
        s.seen_deleted = deleted;
        s.seen_kept = kept;
        if (restore_tombstones()) application_request_frame();
    }
}

bool application_mod_toggle(SettingBinding binding, bool checked) noexcept {
    ModState& s = state();
    if (!s.loaded) application_mod_initialize();
    switch (binding) {
    case SettingBinding::hub_keep_deleted: s.flags.keep_deleted = checked; break;
    case SettingBinding::hub_keep_edits: s.flags.keep_edits = checked; break;
    case SettingBinding::hub_clean_links: s.flags.clean_links = checked; break;
    default: return false;
    }
    save_switches(s);
    if (binding == SettingBinding::hub_keep_deleted && checked) {
        install_retains();
        s.seen_kept = 0xFFFFFFFFu;
        s.seen_channel = 0;
    } else if (!s.flags.keep_deleted && !s.flags.keep_edits) {
        // Both switches off: nothing stays in the store, and the pool pages go back to the system.
        uninstall_retains();
        drop_tombstone_rows();
        keep_clear();
        s.seen_kept = 0xFFFFFFFFu;
        s.seen_channel = 0;
    } else if (binding == SettingBinding::hub_keep_deleted) {
        // Deleted texts leave RAM; the store keeps the edit history alone.
        uninstall_retains();
        drop_tombstone_rows();
        keep_forget_deleted();
    } else if (binding == SettingBinding::hub_keep_edits && !checked) {
        keep_clear_edits();
    }
    return true;
}

bool application_mod_action(SettingBinding binding) noexcept {
    switch (binding) {
    case SettingBinding::hub_clear_ram: return clear_ram();
    case SettingBinding::hub_restart_app: return restart_app();
    default: return false;
    }
}

bool application_mod_flag(SettingBinding binding) noexcept {
    const ModState& s = state();
    switch (binding) {
    case SettingBinding::hub_keep_deleted: return s.flags.keep_deleted;
    case SettingBinding::hub_keep_edits: return s.flags.keep_edits;
    case SettingBinding::hub_clean_links: return s.flags.clean_links;
    default: return false;
    }
}

Utf8View application_mod_description(SettingBinding binding) noexcept {
    // Two banks of one buffer per row: the projection compares the borrowed old view with the new one by content, so
    // each revision must write a buffer the previous one does not point at; alternating banks does that.
    static char texts[2][2][160];
    static u32 bank = 0;
    bank ^= 1;
    if (binding != SettingBinding::hub_keep_deleted && binding != SettingBinding::hub_keep_edits) return {};
    const bool deleted = binding == SettingBinding::hub_keep_deleted;
    char* text = texts[bank][deleted ? 0 : 1];
    const KeepStats stats = keep_stats();
    const u32 kept = deleted ? stats.deleted : stats.edited;
    u32 at = append_text(text, 0, deleted ? "Kept in RAM only: " : "Earlier texts kept in RAM only for ");
    at += decimal_write(text + at, kept);
    if (deleted) at = append_text(text, at, kept == 1 ? " message in memory." : " messages in memory.");
    else at = append_text(text, at, kept == 1 ? " message." : " messages.");
    at = append_text(text, at, " Erased by Clear RAM and when the app closes.");
    return {text, at};
}

bool application_mod_clean_composer_links() noexcept {
    ModState& s = state();
    if (!s.flags.clean_links) return false;
    const Utf8View text = message_composer_text(g_app.message_composer);
    if (!text.bytes || text.bytes > kMessageComposerMaximumBytes) return false;
    const u32 cleaned = clean_links(text.data, text.bytes, s.link_buffer);
    if (cleaned == text.bytes && bytes_equal(s.link_buffer, text.data, cleaned)) return false;
    const auto replaced = message_composer_replace_range(&g_app.message_composer, 0, text.bytes, {s.link_buffer, cleaned});
    if (replaced == MessageComposerResult::capacity || replaced == MessageComposerResult::invalid_input ||
        replaced == MessageComposerResult::invalid_utf8) {
        log_u64(LogLevel::warning, "mod", "clean_links_replace_failed", static_cast<u64>(replaced));
        return false;
    }
    return replaced == MessageComposerResult::changed;
}

} // namespace maicord::app_detail
#endif
