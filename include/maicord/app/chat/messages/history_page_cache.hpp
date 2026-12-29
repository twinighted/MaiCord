#pragma once

#include "maicord/app/chat/messages/snapshot_cache.hpp"

namespace maicord {

// Disk-backed history page cache. A coherent per-channel page is written to one bounded file when a channel is left
// (or a prefetched page arrives) and read back on return, so switching back needs no REST refetch. Only metadata for the
// entries lives in RAM; the visible timeline stays the only page of history in memory.
inline constexpr u64 kHistoryPageCacheMaximumBytes = 4ull * 1024 * 1024;
inline constexpr u32 kHistoryPageCacheMaximumEntries = 24;
inline constexpr u32 kHistoryPageCacheSnapshotBudgetBytes = 768 * 1024;
inline constexpr u32 kHistoryPageCacheMaximumPageBytes = kHistoryPageCacheSnapshotBudgetBytes / 2;

struct HistoryPageCacheStats {
    u32 entries; // cached history pages on disk
    u32 max_entries;
    u64 rows; // messages across the cached pages
    u64 disk_bytes;
    u64 disk_capacity_bytes;
    u64 ram_bytes; // retained history-page pool bytes (zero: the RAM window is the live timeline)
    u32 evictions;
    u32 stores;
    u32 restores;
    u32 misses;
    u32 rejected_records;
};

// Drops the index and removes the file (Clear RAM, Deep Sleep, log out, account release).
void history_page_cache_reset() noexcept;
// Packs a leaving channel's coherent window to disk. Replaces any page already cached for the channel.
bool history_page_cache_capture(u64 channel_id, const MessageTimeline& timeline,
                                const MessageSnapshotCaptureInput& input) noexcept;
// Packs one decoded newest-first history page (a prefetched page) to disk as a speculative entry.
bool history_page_cache_capture_page(u64 channel_id, ConstSlice<GatewayMessageEvent> messages,
                                     const ChatStateStore* state,
                                     MessageContentAvailability empty_content_availability,
                                     u32 default_item_units, bool exhausted) noexcept;
bool history_page_cache_contains(u64 channel_id) noexcept;
// Restores the channel's cached page into an empty timeline. Reads and releases its temporary decode pool before
// returning; the disk entry stays for the next switch back until LRU or Clear RAM evicts it.
MessageSnapshotRestoreResult history_page_cache_restore(u64 channel_id, u64 channel_last_message_id, u32 gap_limit,
                                                        MessageTimeline* timeline) noexcept;
// Drops one cached channel (a live gateway event made the page stale) and compacts the file.
void history_page_cache_drop(u64 channel_id) noexcept;
// Drops every cached page whose channel the predicate rejects.
void history_page_cache_prune(bool (*keep)(u64 channel_id)) noexcept;
HistoryPageCacheStats history_page_cache_stats() noexcept;

} // namespace maicord
