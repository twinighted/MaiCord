#include "maicord/app/chat/messages/history_page_cache.hpp"

#include "maicord/core/byte_order.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/core/heap.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/os/file.hpp"

namespace maicord {
namespace {

inline constexpr u32 kPathCapacity = 512;
const wchar_t* const kCachePathRelative = L"history-cache\\pages.bin";
const wchar_t* const kCacheTemporaryRelative = L"history-cache\\pages.tmp";
inline constexpr u32 kRecordHeaderBytes = 96;
inline constexpr u32 kRecordChecksumOffset = 72;
inline constexpr u32 kRecordChecksummedBytes = 72;
inline constexpr u32 kRecordMagic = 0x5048434Du; // "MCHP"
inline constexpr u32 kRecordVersion = 1;
inline constexpr u32 kRecordFlagFollowBottom = 1u << 0;
inline constexpr u32 kRecordFlagLiveEdge = 1u << 1;
inline constexpr u32 kRecordFlagOlderExhausted = 1u << 2;
inline constexpr u32 kRecordFlagSpeculative = 1u << 3;
inline constexpr u32 kRecordFlagsKnown = kRecordFlagFollowBottom | kRecordFlagLiveEdge | kRecordFlagOlderExhausted |
                                          kRecordFlagSpeculative;
constexpr FileOpen kReadOpen{FileAccess::read, FileCreate::existing,
                             kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};
constexpr FileOpen kAppendOpen{FileAccess::read_write, FileCreate::open_always,
                               kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};
constexpr FileOpen kCreateOpen{FileAccess::write, FileCreate::create_always,
                               kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};

struct Slot {
    MessageSnapshotBlobInfo info;
    u64 offset;
    u64 bytes; // header + packed rows
    u64 tick;
    bool occupied;
};

struct State {
    Slot slots[kHistoryPageCacheMaximumEntries];
    u64 tick;
    u64 file_bytes;
    u32 evictions;
    u32 stores;
    u32 restores;
    u32 misses;
    u32 rejected_records;
    bool loaded;
    bool has_holes;
};

SRWLOCK g_lock = SRWLOCK_INIT;
State g_state;

bool cache_paths(wchar_t* main_path, wchar_t* temporary_path, bool create) noexcept {
    return data_path(main_path, kPathCapacity, kCachePathRelative, create).ok() &&
           (!temporary_path || data_path(temporary_path, kPathCapacity, kCacheTemporaryRelative, create).ok());
}

bool write_all(FileHandle file, const void* data, u32 bytes) noexcept {
    const auto* input = static_cast<const u8*>(data);
    u32 done = 0;
    while (done < bytes) {
        u32 written = 0;
        if (!file_write(file, input + done, bytes - done, &written) || !written) return false;
        done += written;
    }
    return true;
}

bool read_exact_at(FileHandle file, u64 offset, void* data, u32 bytes) noexcept {
    auto* output = static_cast<u8*>(data);
    u32 done = 0;
    while (done < bytes) {
        u32 read = 0;
        if (!file_read_at(file, offset + done, output + done, bytes - done, &read) || !read) return false;
        done += read;
    }
    return true;
}

u64 record_checksum(const u8* header, const u8* rows, u32 rows_bytes) noexcept {
    u64 hash = hash64_bytes_inline(kHash64Seed, header, kRecordChecksummedBytes);
    return hash64_bytes_inline(hash, rows, rows_bytes);
}

u32 flags_of(const MessageSnapshotBlobInfo& info) noexcept {
    return (info.follow_bottom ? kRecordFlagFollowBottom : 0u) | (info.live_edge ? kRecordFlagLiveEdge : 0u) |
           (info.older_exhausted ? kRecordFlagOlderExhausted : 0u) | (info.speculative ? kRecordFlagSpeculative : 0u);
}

void encode_header(u8* header, const MessageSnapshotBlobInfo& info, const u8* rows, u32 rows_bytes) noexcept {
    clear_bytes(header, kRecordHeaderBytes);
    byte_store_le32(header + 0, kRecordMagic);
    byte_store_le32(header + 4, kRecordVersion);
    byte_store_le64(header + 8, info.channel_id);
    byte_store_le64(header + 16, info.newest_id);
    byte_store_le64(header + 24, info.anchor_id);
    byte_store_le64(header + 32, info.older_cursor);
    byte_store_le32(header + 40, rows_bytes);
    byte_store_le32(header + 44, info.count);
    byte_store_le32(header + 48, info.creates);
    byte_store_le32(header + 52, info.anchor_units);
    byte_store_le32(header + 56, flags_of(info));
    byte_store_le64(header + kRecordChecksumOffset, record_checksum(header, rows, rows_bytes));
}

bool decode_header(const u8* header, MessageSnapshotBlobInfo* info, u32* rows_bytes, u64* checksum) noexcept {
    if (byte_load_le32(header + 0) != kRecordMagic || byte_load_le32(header + 4) != kRecordVersion) return false;
    *rows_bytes = byte_load_le32(header + 40);
    if (*rows_bytes < sizeof(MessageSnapshotRow) || *rows_bytes > kHistoryPageCacheMaximumPageBytes ||
        (*rows_bytes & 7u))
        return false;
    const u32 flags = byte_load_le32(header + 56);
    if (flags & ~kRecordFlagsKnown) return false;
    *checksum = byte_load_le64(header + kRecordChecksumOffset);
    reset_value<MessageSnapshotBlobInfo>(info);
    info->channel_id = byte_load_le64(header + 8);
    info->newest_id = byte_load_le64(header + 16);
    info->anchor_id = byte_load_le64(header + 24);
    info->older_cursor = byte_load_le64(header + 32);
    info->count = byte_load_le32(header + 44);
    info->creates = byte_load_le32(header + 48);
    info->anchor_units = byte_load_le32(header + 52);
    info->follow_bottom = (flags & kRecordFlagFollowBottom) != 0;
    info->live_edge = (flags & kRecordFlagLiveEdge) != 0;
    info->older_exhausted = (flags & kRecordFlagOlderExhausted) != 0;
    info->speculative = (flags & kRecordFlagSpeculative) != 0;
    return info->channel_id != 0 && info->count != 0;
}

bool valid_rows(ConstSlice<u8> rows, u32 count) noexcept {
    if (!rows.data || !rows.count || (rows.count & 7u) || rows.count > kHistoryPageCacheMaximumPageBytes || !count)
        return false;
    const u32 header = static_cast<u32>(sizeof(MessageSnapshotRow));
    u32 cursor = 0;
    u64 previous = 0;
    for (u32 index = 0; index < count; ++index) {
        if (rows.count - cursor < header) return false;
        MessageSnapshotRow row{};
        copy_bytes(&row, rows.data + cursor, sizeof(row));
        if (row.bytes < header || (row.bytes & 7u) || row.bytes > rows.count - cursor ||
            row.content_bytes > row.bytes - header || row.rich_bytes > row.bytes - header - row.content_bytes ||
            (index && row.id <= previous))
            return false;
        previous = row.id;
        cursor += row.bytes;
    }
    return cursor == rows.count;
}

Slot* find_slot(u64 channel_id) noexcept {
    for (auto& slot : g_state.slots)
        if (slot.occupied && slot.info.channel_id == channel_id) return &slot;
    return nullptr;
}

Slot* free_slot() noexcept {
    for (auto& slot : g_state.slots)
        if (!slot.occupied) return &slot;
    return nullptr;
}

void add_slot(const Slot& value) noexcept {
    for (auto& slot : g_state.slots) {
        if (slot.occupied && slot.info.channel_id == value.info.channel_id) {
            slot.occupied = false;
            g_state.has_holes = true;
        }
    }
    Slot* destination = free_slot();
    if (!destination) {
        for (auto& slot : g_state.slots) {
            if (!slot.occupied) continue;
            if (!destination || slot.tick < destination->tick) destination = &slot;
        }
        if (destination) {
            destination->occupied = false;
            ++g_state.evictions;
            g_state.has_holes = true;
        }
    }
    if (destination) *destination = value;
}

bool copy_record(FileHandle source, FileHandle destination, const Slot& slot) noexcept {
    if (slot.bytes > kHistoryPageCacheMaximumPageBytes + kRecordHeaderBytes) return false;
    const u32 bytes = static_cast<u32>(slot.bytes);
    u8* buffer = static_cast<u8*>(heap_allocate(bytes));
    if (!buffer) return false;
    const bool read_ok = read_exact_at(source, slot.offset, buffer, bytes);
    const bool write_ok = read_ok && write_all(destination, buffer, bytes);
    heap_free(buffer);
    return read_ok && write_ok;
}

// Copies surviving records (sorted by recency) and one new record into the temporary file, then replaces the cache
// file. Survivors' offsets are updated only when the replacement succeeds.
bool compact_file(Slot* survivors, u32 survivor_count, const MessageSnapshotBlobInfo* add, const u8* add_rows,
                  u32 add_rows_bytes, u64* add_offset, u64* final_bytes) noexcept {
    wchar_t main_path[kPathCapacity]{}, temporary_path[kPathCapacity]{};
    if (!cache_paths(main_path, temporary_path, true)) return false;
    FileHandle source = INVALID_HANDLE_VALUE;
    if (survivor_count) {
        source = file_open(main_path, kReadOpen);
        if (source == INVALID_HANDLE_VALUE || !source) return false;
    }
    const FileHandle destination = file_open(temporary_path, kCreateOpen);
    if (destination == INVALID_HANDLE_VALUE || !destination) {
        if (source != INVALID_HANDLE_VALUE && source) file_close(source);
        return false;
    }
    u64 offset = 0;
    u64 new_offsets[kHistoryPageCacheMaximumEntries]{};
    bool ok = true;
    for (u32 index = 0; ok && index < survivor_count; ++index) {
        ok = copy_record(source, destination, survivors[index]);
        new_offsets[index] = offset;
        offset += survivors[index].bytes;
    }
    if (ok && add) {
        u8 header[kRecordHeaderBytes];
        encode_header(header, *add, add_rows, add_rows_bytes);
        ok = write_all(destination, header, kRecordHeaderBytes) && write_all(destination, add_rows, add_rows_bytes);
        if (add_offset) *add_offset = offset;
        offset += kRecordHeaderBytes + add_rows_bytes;
    }
    if (source != INVALID_HANDLE_VALUE && source) file_close(source);
    const bool closed = file_close(destination);
    ok = ok && closed;
    if (ok) ok = file_replace(temporary_path, main_path, false);
    if (!ok) {
        file_remove(temporary_path);
        return false;
    }
    for (u32 index = 0; index < survivor_count; ++index) survivors[index].offset = new_offsets[index];
    if (final_bytes) *final_bytes = offset;
    return true;
}

void compact_slots_if_needed() noexcept {
    Slot survivors[kHistoryPageCacheMaximumEntries]{};
    u32 count = 0;
    u64 sum = 0;
    for (const auto& slot : g_state.slots) {
        if (!slot.occupied) continue;
        survivors[count++] = slot;
        sum += slot.bytes;
    }
    if (!count) {
        wchar_t main_path[kPathCapacity]{}, temporary_path[kPathCapacity]{};
        if (cache_paths(main_path, temporary_path, false)) {
            file_remove(main_path);
            file_remove(temporary_path);
        }
        g_state.file_bytes = 0;
        g_state.has_holes = false;
        for (auto& slot : g_state.slots) reset_value<Slot>(&slot);
        return;
    }
    if (!g_state.has_holes && g_state.file_bytes == sum) return;
    // Oldest first, so a later process load recovers the same LRU order from the file layout.
    for (u32 index = 1; index < count; ++index) {
        Slot value = survivors[index];
        u32 at = index;
        while (at && survivors[at - 1].tick > value.tick) {
            survivors[at] = survivors[at - 1];
            --at;
        }
        survivors[at] = value;
    }
    u64 final_bytes = 0;
    if (!compact_file(survivors, count, nullptr, nullptr, 0, nullptr, &final_bytes)) {
        g_state.has_holes = true;
        return;
    }
    for (auto& slot : g_state.slots) reset_value<Slot>(&slot);
    for (u32 index = 0; index < count; ++index) g_state.slots[index] = survivors[index];
    g_state.file_bytes = final_bytes;
    g_state.has_holes = false;
}

void ensure_loaded() noexcept {
    if (g_state.loaded) return;
    g_state.loaded = true;
    wchar_t main_path[kPathCapacity]{};
    if (!data_path(main_path, kPathCapacity, kCachePathRelative, false).ok()) return;
    FileStat stat{};
    if (!file_path_stat(main_path, &stat) || stat.kind != FileKind::regular) return;
    if (stat.bytes > kHistoryPageCacheMaximumBytes) {
        file_remove(main_path);
        ++g_state.rejected_records;
        return;
    }
    const FileHandle file = file_open(main_path, kReadOpen);
    if (file == INVALID_HANDLE_VALUE || !file) return;
    u64 size = 0;
    if (!file_size(file, &size) || size > kHistoryPageCacheMaximumBytes) {
        file_close(file);
        file_remove(main_path);
        ++g_state.rejected_records;
        return;
    }
    u64 offset = 0;
    while (offset + kRecordHeaderBytes <= size) {
        u8 header[kRecordHeaderBytes];
        if (!read_exact_at(file, offset, header, kRecordHeaderBytes)) {
            g_state.has_holes = true;
            break;
        }
        MessageSnapshotBlobInfo info{};
        u32 rows_bytes = 0;
        u64 checksum = 0;
        if (!decode_header(header, &info, &rows_bytes, &checksum)) {
            ++g_state.rejected_records;
            g_state.has_holes = true;
            break;
        }
        const u64 total = kRecordHeaderBytes + rows_bytes;
        if (total > size - offset) {
            ++g_state.rejected_records;
            g_state.has_holes = true;
            break;
        }
        u8* rows = static_cast<u8*>(heap_allocate(rows_bytes));
        if (!rows) {
            g_state.has_holes = true;
            break;
        }
        u32 got = 0;
        bool ok = file_read_at(file, offset + kRecordHeaderBytes, rows, rows_bytes, &got) && got == rows_bytes &&
                  record_checksum(header, rows, rows_bytes) == checksum &&
                  valid_rows({rows, rows_bytes}, info.count);
        heap_free(rows);
        if (!ok) {
            ++g_state.rejected_records;
            g_state.has_holes = true;
            break;
        }
        Slot value{};
        value.info = info;
        value.offset = offset;
        value.bytes = total;
        value.tick = ++g_state.tick;
        value.occupied = true;
        add_slot(value);
        offset += total;
    }
    if (offset < size) g_state.has_holes = true;
    file_close(file);
    g_state.file_bytes = size;
}

bool store_blob(const MessageSnapshotBlobInfo& info, const u8* rows, u32 rows_bytes) noexcept {
    if (!info.channel_id || !rows || !valid_rows({rows, rows_bytes}, info.count)) return false;
    const u64 total = kRecordHeaderBytes + rows_bytes;
    if (total > kHistoryPageCacheMaximumBytes) return false;
    ensure_loaded();
    Slot survivors[kHistoryPageCacheMaximumEntries]{};
    u32 survivor_count = 0;
    u64 survivor_bytes = 0;
    bool replaced = false;
    for (const auto& slot : g_state.slots) {
        if (!slot.occupied) continue;
        if (slot.info.channel_id == info.channel_id) {
            replaced = true;
            continue;
        }
        survivors[survivor_count++] = slot;
        survivor_bytes += slot.bytes;
    }
    while (survivor_count + 1 > kHistoryPageCacheMaximumEntries ||
           survivor_bytes + total > kHistoryPageCacheMaximumBytes) {
        u32 victim = survivor_count;
        for (u32 index = 0; index < survivor_count; ++index)
            if (victim == survivor_count || survivors[index].tick < survivors[victim].tick) victim = index;
        if (victim == survivor_count) return false;
        survivor_bytes -= survivors[victim].bytes;
        for (u32 index = victim + 1; index < survivor_count; ++index) survivors[index - 1] = survivors[index];
        --survivor_count;
        ++g_state.evictions;
    }
    wchar_t main_path[kPathCapacity]{}, temporary_path[kPathCapacity]{};
    if (!cache_paths(main_path, temporary_path, true)) return false;
    bool contiguous = !g_state.has_holes;
    u64 occupied_bytes = 0;
    for (const auto& slot : g_state.slots)
        if (slot.occupied) occupied_bytes += slot.bytes;
    if (contiguous && occupied_bytes != g_state.file_bytes) contiguous = false;
    if (!replaced && contiguous && g_state.file_bytes + total <= kHistoryPageCacheMaximumBytes) {
        const FileHandle file = file_open(main_path, kAppendOpen);
        if (file == INVALID_HANDLE_VALUE || !file) return false;
        u8 header[kRecordHeaderBytes];
        encode_header(header, info, rows, rows_bytes);
        u64 existing = 0;
        const bool sized = file_size(file, &existing) && existing == g_state.file_bytes;
        if (sized) {
            const bool written = file_seek(file, g_state.file_bytes) &&
                                 write_all(file, header, kRecordHeaderBytes) && write_all(file, rows, rows_bytes);
            const bool closed = file_close(file);
            if (!written || !closed) {
                // A partial append leaves trailing bytes; rewrite from the live slots on the next store.
                g_state.has_holes = true;
                return false;
            }
            Slot value{};
            value.info = info;
            value.offset = g_state.file_bytes;
            value.bytes = total;
            value.tick = ++g_state.tick;
            value.occupied = true;
            add_slot(value);
            g_state.file_bytes += total;
            ++g_state.stores;
            return true;
        }
        // The file changed or its size could not be read: discard the tail and compact the known slots plus this one.
        const bool closed = file_close(file);
        g_state.has_holes = true;
        if (!closed) return false;
    }
    // Compact the file whenever it replaces an entry, has holes, or is full.
    for (u32 index = 1; index < survivor_count; ++index) {
        Slot value = survivors[index];
        u32 at = index;
        while (at && survivors[at - 1].tick > value.tick) {
            survivors[at] = survivors[at - 1];
            --at;
        }
        survivors[at] = value;
    }
    u64 add_offset = 0, final_bytes = 0;
    if (!compact_file(survivors, survivor_count, &info, rows, rows_bytes, &add_offset, &final_bytes)) return false;
    for (auto& slot : g_state.slots) reset_value<Slot>(&slot);
    for (u32 index = 0; index < survivor_count; ++index) g_state.slots[index] = survivors[index];
    Slot value{};
    value.info = info;
    value.offset = add_offset;
    value.bytes = total;
    value.tick = ++g_state.tick;
    value.occupied = true;
    add_slot(value);
    g_state.file_bytes = final_bytes;
    g_state.has_holes = false;
    ++g_state.stores;
    return true;
}

bool capture_into_cache(MessageSnapshotCache* cache, u64 channel_id, bool* captured) noexcept {
    *captured = false;
    u8* rows = static_cast<u8*>(heap_allocate(kHistoryPageCacheMaximumPageBytes));
    if (!rows) {
        message_snapshot_cache_release(cache);
        return false;
    }
    u32 rows_bytes = 0;
    MessageSnapshotBlobInfo info{};
    // The exported row block is copied out before the temporary RAM pool is released: no history page stays in RAM.
    bool ok = message_snapshot_cache_export(*cache, channel_id, rows, kHistoryPageCacheMaximumPageBytes, &rows_bytes,
                                            &info);
    message_snapshot_cache_release(cache);
    if (!ok) {
        heap_free(rows);
        return false;
    }
    AcquireSRWLockExclusive(&g_lock);
    *captured = store_blob(info, rows, rows_bytes);
    ReleaseSRWLockExclusive(&g_lock);
    heap_free(rows);
    return *captured;
}

MessageSnapshotRestoreResult drop_after_restore(MessageSnapshotRestoreResult result) noexcept {
    ++g_state.misses;
    compact_slots_if_needed();
    return result;
}

} // namespace

void history_page_cache_reset() noexcept {
    AcquireSRWLockExclusive(&g_lock);
    wchar_t main_path[kPathCapacity]{}, temporary_path[kPathCapacity]{};
    if (cache_paths(main_path, temporary_path, false)) {
        file_remove(main_path);
        file_remove(temporary_path);
    }
    reset_value<State>(&g_state);
    // The files are gone; the next access re-checks disk (a staged file must obey the cap) and then stays loaded.
    g_state.loaded = false;
    ReleaseSRWLockExclusive(&g_lock);
}

bool history_page_cache_capture(u64 channel_id, const MessageTimeline& timeline,
                                const MessageSnapshotCaptureInput& input) noexcept {
    if (!channel_id || input.channel_id != channel_id) return false;
    MessageSnapshotCache cache{};
    message_snapshot_cache_initialize(&cache, kHistoryPageCacheSnapshotBudgetBytes);
    if (!message_snapshot_cache_capture(&cache, timeline, input)) {
        message_snapshot_cache_release(&cache);
        return false;
    }
    bool captured = false;
    capture_into_cache(&cache, channel_id, &captured);
    if (!captured) return false;
    // Re-check under the lock: capture_into_cache stores under the lock, but another event could have dropped it.
    AcquireSRWLockExclusive(&g_lock);
    const bool present = find_slot(channel_id) != nullptr;
    ReleaseSRWLockExclusive(&g_lock);
    return present;
}

bool history_page_cache_capture_page(u64 channel_id, ConstSlice<GatewayMessageEvent> messages,
                                     const ChatStateStore* state,
                                     MessageContentAvailability empty_content_availability,
                                     u32 default_item_units, bool exhausted) noexcept {
    if (!channel_id) return false;
    MessageSnapshotCache cache{};
    message_snapshot_cache_initialize(&cache, kHistoryPageCacheSnapshotBudgetBytes);
    if (!message_snapshot_cache_capture_page(&cache, channel_id, messages, state, empty_content_availability,
                                             default_item_units, exhausted)) {
        message_snapshot_cache_release(&cache);
        return false;
    }
    bool captured = false;
    capture_into_cache(&cache, channel_id, &captured);
    return captured;
}

bool history_page_cache_contains(u64 channel_id) noexcept {
    if (!channel_id) return false;
    AcquireSRWLockExclusive(&g_lock);
    ensure_loaded();
    const bool found = find_slot(channel_id) != nullptr;
    ReleaseSRWLockExclusive(&g_lock);
    return found;
}

MessageSnapshotRestoreResult history_page_cache_restore(u64 channel_id, u64 channel_last_message_id, u32 gap_limit,
                                                        MessageTimeline* timeline) noexcept {
    MessageSnapshotRestoreResult result{};
    result.status = MessageSnapshotRestoreStatus::missing;
    if (!channel_id || !timeline) return result;
    AcquireSRWLockExclusive(&g_lock);
    ensure_loaded();
    Slot* slot = find_slot(channel_id);
    if (!slot) {
        ++g_state.misses;
        ReleaseSRWLockExclusive(&g_lock);
        return result;
    }
    const MessageSnapshotBlobInfo info = slot->info;
    const u32 rows_bytes = static_cast<u32>(slot->bytes - kRecordHeaderBytes);
    const u64 offset = slot->offset;
    wchar_t main_path[kPathCapacity]{};
    if (!cache_paths(main_path, nullptr, false)) {
        slot->occupied = false;
        g_state.has_holes = true;
        result = drop_after_restore(result);
        ReleaseSRWLockExclusive(&g_lock);
        return result;
    }
    u8* rows = static_cast<u8*>(heap_allocate(rows_bytes));
    bool valid = rows != nullptr && rows_bytes <= kHistoryPageCacheMaximumPageBytes;
    u64 checksum = 0;
    if (valid) {
        const FileHandle file = file_open(main_path, kReadOpen);
        if (file == INVALID_HANDLE_VALUE || !file) {
            valid = false;
        } else {
            u8 header[kRecordHeaderBytes];
            MessageSnapshotBlobInfo read_info{};
            u32 read_rows_bytes = 0;
            valid = read_exact_at(file, offset, header, kRecordHeaderBytes) &&
                    decode_header(header, &read_info, &read_rows_bytes, &checksum) &&
                    read_rows_bytes == rows_bytes && read_info.channel_id == info.channel_id &&
                    read_info.count == info.count &&
                    read_exact_at(file, offset + kRecordHeaderBytes, rows, rows_bytes) &&
                    record_checksum(header, rows, rows_bytes) == checksum &&
                    valid_rows({rows, rows_bytes}, info.count);
            file_close(file);
        }
    }
    if (!valid) {
        if (rows) heap_free(rows);
        ++g_state.rejected_records;
        if (Slot* stale = find_slot(channel_id)) {
            stale->occupied = false;
            g_state.has_holes = true;
        }
        result = drop_after_restore(result);
        ReleaseSRWLockExclusive(&g_lock);
        return result;
    }
    MessageSnapshotCache decode{};
    message_snapshot_cache_initialize(&decode, kHistoryPageCacheSnapshotBudgetBytes);
    const bool imported = message_snapshot_cache_import(&decode, info, {rows, rows_bytes});
    heap_free(rows);
    if (!imported) {
        message_snapshot_cache_release(&decode);
        if (Slot* stale = find_slot(channel_id)) {
            stale->occupied = false;
            g_state.has_holes = true;
        }
        result.status = MessageSnapshotRestoreStatus::failed;
        result = drop_after_restore(result);
        ReleaseSRWLockExclusive(&g_lock);
        return result;
    }
    result = message_snapshot_cache_restore(&decode, channel_id, channel_last_message_id, gap_limit, timeline);
    message_snapshot_cache_release(&decode);
    if (result.status == MessageSnapshotRestoreStatus::restored) {
        if (Slot* current = find_slot(channel_id)) current->tick = ++g_state.tick;
        ++g_state.restores;
    } else {
        if (Slot* stale = find_slot(channel_id)) {
            stale->occupied = false;
            g_state.has_holes = true;
        }
        result = drop_after_restore(result);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}

void history_page_cache_drop(u64 channel_id) noexcept {
    if (!channel_id) return;
    AcquireSRWLockExclusive(&g_lock);
    ensure_loaded();
    bool found = false;
    for (auto& slot : g_state.slots) {
        if (slot.occupied && slot.info.channel_id == channel_id) {
            slot.occupied = false;
            found = true;
        }
    }
    if (found) {
        g_state.has_holes = true;
        compact_slots_if_needed();
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void history_page_cache_prune(bool (*keep)(u64)) noexcept {
    AcquireSRWLockExclusive(&g_lock);
    ensure_loaded();
    bool changed = false;
    for (auto& slot : g_state.slots) {
        if (slot.occupied && !keep(slot.info.channel_id)) {
            slot.occupied = false;
            changed = true;
        }
    }
    if (changed) {
        g_state.has_holes = true;
        compact_slots_if_needed();
    }
    ReleaseSRWLockExclusive(&g_lock);
}

HistoryPageCacheStats history_page_cache_stats() noexcept {
    AcquireSRWLockExclusive(&g_lock);
    ensure_loaded();
    HistoryPageCacheStats stats{};
    for (const auto& slot : g_state.slots) {
        if (!slot.occupied) continue;
        ++stats.entries;
        stats.rows += slot.info.count;
    }
    stats.max_entries = kHistoryPageCacheMaximumEntries;
    stats.disk_bytes = g_state.file_bytes;
    stats.disk_capacity_bytes = kHistoryPageCacheMaximumBytes;
    stats.ram_bytes = 0;
    stats.evictions = g_state.evictions;
    stats.stores = g_state.stores;
    stats.restores = g_state.restores;
    stats.misses = g_state.misses;
    stats.rejected_records = g_state.rejected_records;
    ReleaseSRWLockExclusive(&g_lock);
    return stats;
}

} // namespace maicord
