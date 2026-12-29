// L7 disk history page cache: leaving a channel packs its coherent window to one bounded disk file and returning
// restores it without a REST refetch. Only the visible timeline stays in RAM; the temporary capture/decode pools are
// released before returning (freed after a channel switch, and the whole file is removed by Clear RAM). The cache
// honors its byte and entry caps with LRU eviction and keeps the disk page for repeated switches back until evicted.
#include "maicord/app/chat/messages/history_page_cache.hpp"
#include "maicord/app/chat/messages/history_sync.hpp"
#include "maicord/app/chat/messages/view_runtime.hpp"
#include "maicord/core/arena.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/heap.hpp"
#include "maicord/os/file.hpp"
#include "../../../support/test_check.hpp"

namespace maicord {
namespace {

constexpr u32 kCachedPageRows = 25;
constexpr u32 kCachedPageContentBytes = 14 * 1024;
constexpr u32 kHugeContentBytes = 400 * 1024;
char g_cached_page_content[kCachedPageContentBytes];
char g_huge_content[kHugeContentBytes];
GatewayMessageEvent g_cached_page_rows[kCachedPageRows];

void fill_page(u64 channel_id, u64 base_id) noexcept {
    for (u32 i = 0; i < kCachedPageRows; ++i) {
        auto& m = g_cached_page_rows[i];
        reset_value(&m);
        m.id = base_id + (kCachedPageRows - 1 - i);
        m.channel_id = channel_id;
        m.author_id = 11;
        m.timestamp_ms = 1'760'000'000'000ull + m.id;
        m.content = {g_cached_page_content, kCachedPageContentBytes};
        m.author_name = utf8_literal("ab");
        m.fields = gateway_message_field_id | gateway_message_field_channel_id |
                   gateway_message_field_author_id | gateway_message_field_content |
                   gateway_message_field_timestamp;
    }
}

bool apply_page(MessageViewRuntime& view, u64 channel_id, u64 base_id, u64* newest_id) noexcept {
    fill_page(channel_id, base_id);
    if (newest_id) *newest_id = base_id + kCachedPageRows - 1;
    const auto result = message_timeline_apply_history_page(
        &view.timeline, {g_cached_page_rows, kCachedPageRows}, MessageHistoryDirection::older,
        MessageContentAvailability::available);
    return result.ok() && result.inserted == kCachedPageRows && view.store.count == kCachedPageRows;
}

bool keep_channel_41(u64 channel_id) noexcept { return channel_id == 41; }

bool cache_file_kind(FileKind* kind) noexcept {
    wchar_t path[512];
    return data_path(path, 512, L"history-cache\\pages.bin", false).ok() && file_path_kind(path, kind);
}

bool corrupt_cache_byte(u64 offset) noexcept {
    wchar_t path[512];
    if (!data_path(path, 512, L"history-cache\\pages.bin", false).ok()) return false;
    const FileHandle file = file_open(path, {FileAccess::read_write, FileCreate::open_always,
                                             kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential});
    if (file == INVALID_HANDLE_VALUE || !file) return false;
    u8 byte = 0;
    u32 count = 0;
    bool ok = file_read_at(file, offset, &byte, 1, &count) && count == 1;
    byte ^= 0xFF;
    ok = ok && file_seek(file, offset) && file_write(file, &byte, 1, &count) && count == 1;
    return file_close(file) && ok;
}

bool append_cache_junk() noexcept {
    wchar_t path[512];
    if (!data_path(path, 512, L"history-cache\\pages.bin", false).ok()) return false;
    const FileHandle file = file_open(path, {FileAccess::read_write, FileCreate::open_always,
                                             kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential});
    if (file == INVALID_HANDLE_VALUE || !file) return false;
    u64 size = 0;
    u8 junk[5]{};
    u32 written = 0;
    const bool ok = file_size(file, &size) && file_seek(file, size) &&
                    file_write(file, junk, sizeof(junk), &written) && written == sizeof(junk);
    return file_close(file) && ok;
}

bool write_oversized_cache() noexcept {
    wchar_t path[512];
    if (!data_path(path, 512, L"history-cache\\pages.bin", true).ok()) return false;
    u8* bytes = static_cast<u8*>(heap_allocate(kHistoryPageCacheMaximumBytes + 1));
    if (!bytes) return false;
    clear_bytes(bytes, kHistoryPageCacheMaximumBytes + 1);
    const bool written = file_write_new(path, bytes, static_cast<u32>(kHistoryPageCacheMaximumBytes + 1));
    heap_free(bytes);
    return written;
}

bool cache_restores_page(MessageViewRuntime& view, u64 channel_id, u64 newest_id, bool* content_ok) noexcept {
    message_timeline_reset(&view.timeline);
    const MessageSnapshotRestoreResult restored =
        history_page_cache_restore(channel_id, newest_id, 50, &view.timeline);
    const MessageRecord* first = view.store.count == kCachedPageRows
                                     ? message_store_ordered_record(view.store, 0)
                                     : nullptr;
    const MessageHandle handle = view.store.count == kCachedPageRows
                                     ? message_store_ordered_handle(view.store, 0)
                                     : MessageHandle{};
    const Utf8View content = first ? message_store_content(view.store, handle) : Utf8View{};
    // Every restored row must carry the same author, channel and all 14 KiB of content as the captured page.
    bool rows_match = first && view.store.count == kCachedPageRows;
    u64 previous_id = 0;
    for (u32 index = 0; rows_match && index < kCachedPageRows; ++index) {
        const MessageHandle row_handle = message_store_ordered_handle(view.store, index);
        const MessageRecord* row = message_store_ordered_record(view.store, index);
        const Utf8View row_content = row ? message_store_content(view.store, row_handle) : Utf8View{};
        rows_match = row && row->channel_id == channel_id && row->author_id == 11 && row->id > previous_id &&
                     row_content.bytes == kCachedPageContentBytes && row_content.data &&
                     bytes_equal(row_content.data, g_cached_page_content, kCachedPageContentBytes);
        if (row) previous_id = row->id;
    }
    *content_ok = rows_match && content.bytes == kCachedPageContentBytes && content.data &&
                  bytes_equal(content.data, g_cached_page_content, kCachedPageContentBytes);
    return restored.status == MessageSnapshotRestoreStatus::restored && restored.count == kCachedPageRows &&
           view.store.count == kCachedPageRows && view.timeline.list->count == kCachedPageRows && rows_match;
}

void test_history_page_cache() noexcept {
    for (u32 i = 0; i < kCachedPageContentBytes; ++i) g_cached_page_content[i] = static_cast<char>('a' + (i % 26));
    history_page_cache_reset();
    MessageViewRuntime view{};
    check(message_view_runtime_initialize(&view, 100, 50, false).ok(), "history cache fixture");
    if (!view.timeline.store) {
        history_page_cache_reset();
        return;
    }
    const ArenaAccount baseline = arena_account(ArenaTag::messages);

    // Capture the leaving channel's page, then simulate the switch away and back. The temporary snapshot pool is
    // released before capture returns, so no history page remains in RAM outside the visible timeline.
    history_page_cache_reset();
    u64 newest = 0;
    check(apply_page(view, 10, 1000, &newest), "history cache page applies");
    const ArenaAccount before_capture = arena_account(ArenaTag::messages);
    const bool captured = history_page_cache_capture(10, view.timeline, {10, 990, false, true, false});
    const ArenaAccount after_capture = arena_account(ArenaTag::messages);
    HistoryPageCacheStats stats = history_page_cache_stats();
    check(captured && stats.entries == 1 && stats.rows == kCachedPageRows && stats.disk_bytes > 0 &&
              stats.disk_bytes <= kHistoryPageCacheMaximumBytes && stats.ram_bytes == 0 &&
              after_capture.committed <= before_capture.committed,
          "history cache writes a page to disk and frees its RAM snapshot pool");
    message_timeline_reset(&view.timeline);
    check(view.store.count == 0 && view.timeline.list->count == 0, "history cache channel switch clears the timeline");
    bool content_ok = false;
    check(cache_restores_page(view, 10, newest, &content_ok) && content_ok,
          "history cache restores the page from disk without refetching");
    stats = history_page_cache_stats();
    check(stats.entries == 1 && stats.restores == 1 && stats.ram_bytes == 0,
          "history cache leaves only the visible page in RAM after restore");
    // Leaving the restored channel returns the committed message RAM to its initialized baseline.
    message_timeline_reset(&view.timeline);
    const ArenaAccount after_switch = arena_account(ArenaTag::messages);
    check(after_switch.committed == baseline.committed && after_switch.arenas == baseline.arenas,
          "history cache returns RAM to baseline after channel switch");
    // Clear RAM removes the disk cache completely and drops the index; the next select takes the cold path.
    history_page_cache_reset();
    stats = history_page_cache_stats();
    FileKind kind{};
    check(stats.entries == 0 && stats.rows == 0 && stats.disk_bytes == 0 && !history_page_cache_contains(10) &&
              !cache_file_kind(&kind),
          "history cache Clear RAM frees the disk file and index");
    message_timeline_reset(&view.timeline);
    check(history_page_cache_restore(10, newest, 50, &view.timeline).status == MessageSnapshotRestoreStatus::missing &&
              view.store.count == 0,
          "history cache is empty after Clear RAM");

    // LRU: touching channel 1 with a restore makes channel 2 the oldest, so storing channel 12 evicts channel 2.
    history_page_cache_reset();
    for (u64 channel = 1; channel <= 11; ++channel) {
        u64 channel_newest = 0;
        const bool applied = apply_page(view, channel, channel * 10'000, &channel_newest);
        const bool stored = applied && history_page_cache_capture(channel, view.timeline,
                                                                  {channel, channel * 10'000 - 10, false, true, false});
        message_timeline_reset(&view.timeline);
        check(stored, "history cache fills an entry for LRU");
    }
    stats = history_page_cache_stats();
    check(stats.entries == 11 && stats.disk_bytes <= kHistoryPageCacheMaximumBytes,
          "history cache holds eleven full pages within the cap");
    bool touched_content_ok = false;
    const u64 touched_newest = 10'000 + kCachedPageRows - 1;
    check(history_page_cache_restore(1, touched_newest, 50, &view.timeline).status ==
                  MessageSnapshotRestoreStatus::restored &&
              view.store.count == kCachedPageRows,
          "history cache touches the LRU entry by restoring it");
    message_timeline_reset(&view.timeline);
    u64 twelfth_newest = 0;
    check(apply_page(view, 12, 120'000, &twelfth_newest) &&
              history_page_cache_capture(12, view.timeline, {12, 119'990, false, true, false}),
          "history cache stores the twelfth page");
    message_timeline_reset(&view.timeline);
    stats = history_page_cache_stats();
    check(stats.entries == 11 && stats.evictions == 1 && stats.disk_bytes <= kHistoryPageCacheMaximumBytes &&
              history_page_cache_contains(1) && !history_page_cache_contains(2) && history_page_cache_contains(12),
          "history cache evicts the least recently used page when the byte cap is reached");
    check(cache_restores_page(view, 1, touched_newest, &touched_content_ok) && touched_content_ok,
          "history cache keeps the recently used page restorable");
    message_timeline_reset(&view.timeline);

    // Stress the cap with many large pages: every store stays at or below the byte and entry caps, evicting LRU.
    history_page_cache_reset();
    u64 peak_disk = 0;
    u32 peak_entries = 0;
    bool within_cap = true;
    for (u64 channel = 100; channel < 131; ++channel) {
        u64 channel_newest = 0;
        const bool applied = apply_page(view, channel, channel * 10'000, &channel_newest);
        const bool stored = applied && history_page_cache_capture(channel, view.timeline,
                                                                  {channel, channel * 10'000 - 10, false, true, false});
        message_timeline_reset(&view.timeline);
        const HistoryPageCacheStats current = history_page_cache_stats();
        peak_disk = current.disk_bytes > peak_disk ? current.disk_bytes : peak_disk;
        peak_entries = current.entries > peak_entries ? current.entries : peak_entries;
        within_cap = within_cap && stored && current.disk_bytes <= kHistoryPageCacheMaximumBytes &&
                     current.entries <= kHistoryPageCacheMaximumEntries && current.ram_bytes == 0;
    }
    stats = history_page_cache_stats();
    FileKind cache_kind{};
    const bool file_ok = cache_file_kind(&cache_kind) && cache_kind == FileKind::regular;
    test_write_metric("L7 disk cache pages: ", stats.entries);
    test_write_metric("L7 disk cache rows: ", stats.rows);
    test_write_metric("L7 disk cache bytes: ", stats.disk_bytes);
    test_write_metric("L7 disk cache RAM bytes: ", stats.ram_bytes);
    test_write_metric("L7 disk cache peak bytes: ", peak_disk);
    test_write_metric("L7 disk cache evictions: ", stats.evictions);
    check(within_cap && file_ok && stats.entries <= kHistoryPageCacheMaximumEntries && stats.disk_bytes > 0 &&
              stats.disk_bytes <= kHistoryPageCacheMaximumBytes && stats.ram_bytes == 0 &&
              stats.evictions >= 20 && stats.rows == static_cast<u64>(stats.entries) * kCachedPageRows &&
              history_page_cache_contains(130) && !history_page_cache_contains(100),
          "history cache never exceeds its byte or entry cap under sustained pressure");

    // A single huge message makes the page exceed the per-page budget: the capture is refused and the earlier entry
    // for that channel stays intact instead of writing a truncated or oversized record.
    history_page_cache_reset();
    u64 huge_base_newest = 0;
    const bool huge_base = apply_page(view, 30, 300'000, &huge_base_newest) &&
                           history_page_cache_capture(30, view.timeline, {30, 299'990, false, true, false});
    message_timeline_reset(&view.timeline);
    GatewayMessageEvent huge{};
    huge.id = 400'000;
    huge.channel_id = 30;
    huge.author_id = 11;
    huge.timestamp_ms = 1'760'000'400'000ull;
    huge.content = {g_huge_content, kHugeContentBytes};
    huge.author_name = utf8_literal("ab");
    huge.fields = gateway_message_field_id | gateway_message_field_channel_id | gateway_message_field_author_id |
                  gateway_message_field_content | gateway_message_field_timestamp;
    const auto huge_applied = message_timeline_apply_history_page(&view.timeline, {&huge, 1},
                                                                  MessageHistoryDirection::older,
                                                                  MessageContentAvailability::available);
    const bool huge_captured = history_page_cache_capture(30, view.timeline, {30, 0, false, true, false});
    stats = history_page_cache_stats();
    check(huge_base && huge_applied.ok() && !huge_captured && stats.entries == 1 &&
              stats.disk_bytes <= kHistoryPageCacheMaximumBytes &&
              cache_restores_page(view, 30, huge_base_newest, &content_ok) && content_ok,
          "history cache refuses a page over its page budget and keeps the earlier entry");
    message_timeline_reset(&view.timeline);

    // Malformed cache tail: trailing bytes left by a partial write make the next append rewrite the known slots
    // instead of wedging captures until reset.
    history_page_cache_reset();
    u64 trailing_first_newest = 0, trailing_second_newest = 0;
    const bool trailing_first =
        apply_page(view, 21, 210'000, &trailing_first_newest) &&
        history_page_cache_capture(21, view.timeline, {21, 209'990, false, true, false}) && append_cache_junk();
    message_timeline_reset(&view.timeline);
    const bool trailing_second =
        apply_page(view, 22, 220'000, &trailing_second_newest) &&
        history_page_cache_capture(22, view.timeline, {22, 219'990, false, true, false});
    message_timeline_reset(&view.timeline);
    stats = history_page_cache_stats();
    bool trailing_content_ok = false;
    check(trailing_first && trailing_second && stats.entries == 2 &&
              stats.disk_bytes <= kHistoryPageCacheMaximumBytes && history_page_cache_contains(21) &&
              history_page_cache_contains(22) &&
              cache_restores_page(view, 21, trailing_first_newest, &trailing_content_ok) && trailing_content_ok,
          "history cache recovers from trailing bytes by compacting the known slots");
    message_timeline_reset(&view.timeline);

    // Malformed cache data: a flipped byte fails the checksum and removes the bad record instead of restoring it.
    history_page_cache_reset();
    u64 corrupt_newest = 0;
    check(apply_page(view, 20, 200'000, &corrupt_newest) &&
              history_page_cache_capture(20, view.timeline, {20, 199'990, false, true, false}),
          "history cache writes a page to corrupt for the checksum case");
    message_timeline_reset(&view.timeline);
    const bool flipped = corrupt_cache_byte(8);
    check(flipped && history_page_cache_restore(20, corrupt_newest, 50, &view.timeline).status !=
                          MessageSnapshotRestoreStatus::restored &&
              view.store.count == 0 && !history_page_cache_contains(20) &&
              history_page_cache_stats().rejected_records >= 1,
          "history cache rejects a corrupted record and drops it");
    message_timeline_reset(&view.timeline);
    // A cache file over the byte cap is rejected and removed before any record is trusted.
    history_page_cache_reset();
    const bool oversized_written = write_oversized_cache();
    const HistoryPageCacheStats oversized = history_page_cache_stats();
    FileKind oversized_kind{};
    check(oversized_written && oversized.entries == 0 && oversized.disk_bytes == 0 &&
              oversized.rejected_records >= 1 && !cache_file_kind(&oversized_kind),
          "history cache removes a file over its byte cap");

    // A channel close prunes only the closed channel; a live gateway event drops one stale channel; the file is
    // removed when no entries remain.
    history_page_cache_reset();
    for (u64 channel = 40; channel <= 41; ++channel) {
        u64 closed_newest = 0;
        check(apply_page(view, channel, channel * 10'000, &closed_newest) &&
                  history_page_cache_capture(channel, view.timeline, {channel, channel * 10'000 - 10, false, true, false}),
              "history cache stores pages for channel close pruning");
        message_timeline_reset(&view.timeline);
    }
    history_page_cache_prune(keep_channel_41);
    check(history_page_cache_contains(41) && !history_page_cache_contains(40) &&
              history_page_cache_stats().entries == 1,
          "history cache prunes a closed channel and keeps the readable one");
    history_page_cache_drop(41);
    FileKind dropped_kind{};
    check(history_page_cache_stats().entries == 0 && !history_page_cache_contains(41) &&
              !cache_file_kind(&dropped_kind),
          "history cache drop removes the last record and its file");
    history_page_cache_reset();
    message_view_runtime_release(&view);
}

} // namespace
} // namespace maicord

MAICORD_TEST_ENTRY(maicord_history_page_cache_entry) {
    maicord::test_history_page_cache();
    maicord::test_exit(maicord::g_failures, "history_page_cache");
}
