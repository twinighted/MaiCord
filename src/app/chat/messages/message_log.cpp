#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/core/byte_order.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"
#include "maicord/core/win32_kernel.hpp"
#include "maicord/os/file.hpp"

namespace maicord {
namespace {

inline constexpr u32 kLogPathCapacity = 512;
const wchar_t* const kLogPathRelative = L"message-log\\messages.bin";
const wchar_t* const kLogPreviousPathRelative = L"message-log\\messages.previous.bin";
const wchar_t* const kLegacyLogPathRelative = L"message-log\\messages.jsonl";
const wchar_t* const kLegacyPreviousPathRelative = L"message-log\\messages.previous.jsonl";
constexpr FileOpen kLogOpen{FileAccess::write, FileCreate::open_always,
                            kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};
constexpr FileOpen kLogCreate{FileAccess::write, FileCreate::create_always,
                              kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};
constexpr FileOpen kLogRead{FileAccess::read, FileCreate::existing,
                            kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};

// One record: a fixed little-endian header (56 bytes) and the content then author name bytes. The operation byte
// keeps the low operation bits, kMessageLogBulkFlag and kBinaryTruncatedFlag. Payload lengths are checked against
// the fixed buffer before any byte is trusted, so a torn tail ends a scan instead of reading past it.
inline constexpr u32 kRecordHeaderBytes = 56;
inline constexpr u32 kRecordMaximumPayloadBytes = kMessageLogRecordMaximumBytes - kRecordHeaderBytes;
inline constexpr u8 kBinaryTruncatedFlag = 0x40;
inline constexpr u32 kAuthorNameMaximumBytes = 256;
inline constexpr u32 kHeaderLengthOffset = 0;
inline constexpr u32 kHeaderOperationOffset = 4;
inline constexpr u32 kHeaderIdOffset = 8;
inline constexpr u32 kHeaderChannelOffset = 16;
inline constexpr u32 kHeaderAuthorOffset = 24;
inline constexpr u32 kHeaderTimestampOffset = 32;
inline constexpr u32 kHeaderEditedOffset = 40;
inline constexpr u32 kHeaderContentBytesOffset = 48;
inline constexpr u32 kHeaderNameBytesOffset = 52;
static_assert(kRecordHeaderBytes == 56);

SRWLOCK g_lock = SRWLOCK_INIT;
struct State {
    FileHandle file;
    u64 bytes, records, dropped;
    u32 rotations;
    u32 recent_next;
    bool failed;
};
// Zero-initialised: file == nullptr is closed (both platforms' "no handle").
State g_state;
wchar_t g_path[kLogPathCapacity];
wchar_t g_previous[kLogPathCapacity];
u64 g_recent[kMessageLogRecentIds];
u8 g_record[kMessageLogRecordMaximumBytes];
static_assert(kMessageLogRecordMaximumBytes >= kRecordHeaderBytes);
// On-demand lookup scratch (touched only while a lookup runs).
u8 g_scan_record[kMessageLogRecordMaximumBytes];
char g_lookup_newest[kMessageLogRecordMaximumBytes];
char g_lookup_oldest[kMessageLogRecordMaximumBytes];
u32 g_lookup_newest_bytes;
u32 g_lookup_oldest_bytes;
u64 g_lookup_id;
u8 g_lookup_newest_op;
bool g_lookup_found, g_lookup_edit_seen;

bool ensure_open() noexcept {
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) return true;
    if (g_state.failed) return false;
    if (!data_path(g_path, kLogPathCapacity, kLogPathRelative, true).ok()) {
        g_state.failed = true;
        return false;
    }
    g_state.file = file_open(g_path, kLogOpen);
    if (g_state.file == INVALID_HANDLE_VALUE) {
        g_state.file = nullptr;
        g_state.failed = true;
        return false;
    }
    g_state.bytes = 0;
    file_size(g_state.file, &g_state.bytes);
    // A file from an older, larger cap cannot keep the total log over budget: drop it and its previous rotation.
    if (g_state.bytes > kMessageLogFileMaximumBytes) {
        file_close(g_state.file);
        g_state.file = nullptr;
        g_state.bytes = 0;
        wchar_t old_previous[kLogPathCapacity];
        if (data_path(old_previous, kLogPathCapacity, kLogPreviousPathRelative, false).ok()) file_remove(old_previous);
        g_state.file = file_open(g_path, kLogCreate);
    }
    if (g_state.file == INVALID_HANDLE_VALUE || !g_state.file) {
        g_state.file = nullptr;
        g_state.failed = true;
        return false;
    }
    if (!file_seek(g_state.file, g_state.bytes)) {
        file_close(g_state.file);
        g_state.file = nullptr;
        g_state.failed = true;
        return false;
    }
    // The JSONL log is obsolete; remove it with its rotation so no disk use stays outside the 4 MiB budget.
    wchar_t legacy[kLogPathCapacity];
    if (data_path(legacy, kLogPathCapacity, kLegacyLogPathRelative, false).ok()) file_remove(legacy);
    if (data_path(legacy, kLogPathCapacity, kLegacyPreviousPathRelative, false).ok()) file_remove(legacy);
    return true;
}

void drop_file() noexcept {
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) file_close(g_state.file);
    g_state.file = nullptr;
    g_state.bytes = 0;
    g_state.failed = true;
}

// Closes the full file, moves it to messages.previous.bin (replacing the older one) and starts an empty file.
bool rotate() noexcept {
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) file_close(g_state.file);
    g_state.file = nullptr;
    g_state.bytes = 0;
    if (!data_path(g_previous, kLogPathCapacity, kLogPreviousPathRelative, true).ok() ||
        !file_replace(g_path, g_previous, false)) {
        g_state.failed = true;
        return false;
    }
    g_state.file = file_open(g_path, kLogCreate);
    if (g_state.file == INVALID_HANDLE_VALUE) {
        g_state.file = nullptr;
        g_state.failed = true;
        return false;
    }
    ++g_state.rotations;
    return true;
}

bool seen_recent(u64 id) noexcept {
    for (u32 i = 0; i < kMessageLogRecentIds; ++i)
        if (g_recent[i] == id) return true;
    return false;
}

void remember_recent(u64 id) noexcept {
    g_recent[g_state.recent_next % kMessageLogRecentIds] = id;
    ++g_state.recent_next;
}

u32 utf8_cut(const char* data, u32 bytes, u32 limit) noexcept {
    if (!data) return 0;
    if (limit > bytes) limit = bytes;
    // Keep a whole UTF-8 character at the cut.
    while (limit && limit < bytes && (static_cast<unsigned char>(data[limit]) & 0xC0) == 0x80) --limit;
    return limit;
}

u32 encode_record(const MessageLogRecord& record, u8 operation) noexcept {
    u32 name_bytes = record.author_name.data ? record.author_name.bytes : 0;
    if (name_bytes > kAuthorNameMaximumBytes) name_bytes = kAuthorNameMaximumBytes;
    name_bytes = utf8_cut(record.author_name.data, name_bytes, name_bytes);
    u32 content_bytes = record.content.data ? record.content.bytes : 0;
    const u32 room = kRecordMaximumPayloadBytes > name_bytes ? kRecordMaximumPayloadBytes - name_bytes : 0;
    const u32 content_limit = utf8_cut(record.content.data, content_bytes, room);
    const bool truncated = content_limit < content_bytes || name_bytes < (record.author_name.data ? record.author_name.bytes : 0);
    content_bytes = content_limit;
    u32 payload_bytes = content_bytes + name_bytes;
    u8* const out = g_record;
    clear_bytes(out, kRecordHeaderBytes);
    byte_store_le32(out + kHeaderLengthOffset, payload_bytes);
    out[kHeaderOperationOffset] = static_cast<u8>(operation | (truncated ? kBinaryTruncatedFlag : 0));
    byte_store_le64(out + kHeaderIdOffset, record.id);
    byte_store_le64(out + kHeaderChannelOffset, record.channel_id);
    byte_store_le64(out + kHeaderAuthorOffset, record.author_id);
    byte_store_le64(out + kHeaderTimestampOffset, record.timestamp_ms);
    byte_store_le64(out + kHeaderEditedOffset, record.edited_timestamp_ms);
    byte_store_le32(out + kHeaderContentBytesOffset, content_bytes);
    byte_store_le32(out + kHeaderNameBytesOffset, name_bytes);
    if (content_bytes) copy_bytes(out + kRecordHeaderBytes, record.content.data, content_bytes);
    if (name_bytes)
        copy_bytes(out + kRecordHeaderBytes + content_bytes, record.author_name.data, name_bytes);
    return kRecordHeaderBytes + payload_bytes;
}

bool read_exact(FileHandle file, void* buffer, u32 bytes) noexcept {
    auto* const out = static_cast<u8*>(buffer);
    u32 done = 0;
    while (done < bytes) {
        u32 got = 0;
        if (!file_read(file, out + done, bytes - done, &got) || !got) return false;
        done += got;
    }
    return true;
}

bool valid_operation(u8 operation) noexcept {
    switch (operation & static_cast<u8>(~kMessageLogBulkFlag)) {
    case message_log_create:
    case message_log_edit:
    case message_log_delete: return true;
    default: return false;
    }
}

void scan_log_file(const wchar_t* path) noexcept {
    const FileHandle file = file_open(path, kLogRead);
    if (file == INVALID_HANDLE_VALUE) return;
    for (;;) {
        u8* const header = g_scan_record;
        if (!read_exact(file, header, kRecordHeaderBytes)) break;
        const u32 payload_bytes = byte_load_le32(header + kHeaderLengthOffset);
        const u32 content_bytes = byte_load_le32(header + kHeaderContentBytesOffset);
        const u32 name_bytes = byte_load_le32(header + kHeaderNameBytesOffset);
        if (payload_bytes > kRecordMaximumPayloadBytes || content_bytes > payload_bytes ||
            name_bytes != payload_bytes - content_bytes) {
            break;
        }
        if (payload_bytes && !read_exact(file, header + kRecordHeaderBytes, payload_bytes)) break;
        const u8 operation = header[kHeaderOperationOffset] & static_cast<u8>(~kBinaryTruncatedFlag);
        const u64 id = byte_load_le64(header + kHeaderIdOffset);
        if (id != g_lookup_id || !valid_operation(operation)) continue;
        // Files are scanned oldest first (previous, then current) and records top to bottom: the last matching
        // record is the newest, the first content the original text.
        g_lookup_found = true;
        g_lookup_newest_op = static_cast<u8>(operation & static_cast<u8>(~kMessageLogBulkFlag));
        if (g_lookup_newest_op == message_log_edit) g_lookup_edit_seen = true;
        if (g_lookup_newest_op != message_log_delete && content_bytes) {
            const char* const content = reinterpret_cast<const char*>(header + kRecordHeaderBytes);
            const u32 bytes = minimum<u32>(content_bytes, sizeof(g_lookup_newest) - 1);
            if (!g_lookup_oldest_bytes) {
                copy_bytes(g_lookup_oldest, content, bytes);
                g_lookup_oldest_bytes = bytes;
            }
            copy_bytes(g_lookup_newest, content, bytes);
            g_lookup_newest_bytes = bytes;
        }
    }
    file_close(file);
}

} // namespace

void message_log_observe(void* context, const MessageLogRecord& record) noexcept {
    static_cast<void>(context);
    const u8 operation = static_cast<u8>(record.operation & static_cast<u8>(~kMessageLogBulkFlag));
    if (!operation || !record.id || !record.channel_id) return;
    AcquireSRWLockExclusive(&g_lock);
    if (operation == message_log_create) {
        if (seen_recent(record.id)) {
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        if (!ensure_open()) {
            ++g_state.dropped;
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        remember_recent(record.id);
    } else if (!ensure_open()) {
        ++g_state.dropped;
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }

    // Edits and deletes keep the operation's bulk bit for duplicate-delete tracking; the truncated bit marks
    // content or author-name truncation at the fixed record budget.
    const u8 flags = static_cast<u8>((operation & static_cast<u8>(~kMessageLogBulkFlag)) |
                                     (record.operation & kMessageLogBulkFlag));
    const u32 bytes = encode_record(record, flags);
    if (g_state.bytes + bytes > kMessageLogFileMaximumBytes && !rotate()) {
        ++g_state.dropped;
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    u32 written = 0;
    if (!file_write(g_state.file, g_record, bytes, &written) || written != bytes) {
        ++g_state.dropped;
        drop_file();
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    g_state.bytes += written;
    ++g_state.records;
    ReleaseSRWLockExclusive(&g_lock);
}

MessageLogStatus message_log_status() noexcept {
    AcquireSRWLockExclusive(&g_lock);
    const MessageLogStatus status{g_state.records, g_state.dropped, g_state.bytes, g_state.rotations,
                                  g_state.file && g_state.file != INVALID_HANDLE_VALUE};
    ReleaseSRWLockExclusive(&g_lock);
    return status;
}

void message_log_close() noexcept {
    AcquireSRWLockExclusive(&g_lock);
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) file_close(g_state.file);
    g_state.file = nullptr;
    g_state.bytes = 0;
    g_state.failed = false;
    g_state.recent_next = 0;
    for (u32 i = 0; i < kMessageLogRecentIds; ++i) g_recent[i] = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

void message_log_wipe() noexcept {
    AcquireSRWLockExclusive(&g_lock);
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) file_close(g_state.file);
    g_state.file = nullptr;
    g_state.bytes = 0;
    g_state.records = 0;
    g_state.dropped = 0;
    g_state.rotations = 0;
    g_state.failed = false;
    g_state.recent_next = 0;
    for (u32 i = 0; i < kMessageLogRecentIds; ++i) g_recent[i] = 0;
    wchar_t path[kLogPathCapacity];
    if (data_path(path, kLogPathCapacity, kLogPathRelative, false).ok()) file_remove(path);
    if (data_path(path, kLogPathCapacity, kLogPreviousPathRelative, false).ok()) file_remove(path);
    if (data_path(path, kLogPathCapacity, kLegacyLogPathRelative, false).ok()) file_remove(path);
    if (data_path(path, kLogPathCapacity, kLegacyPreviousPathRelative, false).ok()) file_remove(path);
    ReleaseSRWLockExclusive(&g_lock);
}

bool message_log_lookup(u64 id, char* text, u32 capacity, MessageLogLookup* out) noexcept {
    if (out) *out = {};
    if (!id || !out) return false;
    if (text && capacity) text[0] = 0;
    AcquireSRWLockExclusive(&g_lock);
    g_lookup_id = id;
    g_lookup_found = g_lookup_edit_seen = false;
    g_lookup_newest_op = 0;
    g_lookup_newest_bytes = g_lookup_oldest_bytes = 0;
    wchar_t path[kLogPathCapacity];
    if (data_path(path, kLogPathCapacity, kLogPreviousPathRelative, false).ok()) scan_log_file(path);
    if (data_path(path, kLogPathCapacity, kLogPathRelative, false).ok()) scan_log_file(path);
    MessageLogLookup result{};
    const char* source = nullptr;
    u32 bytes = 0;
    if (g_lookup_found) {
        result.found = true;
        if (g_lookup_newest_op == message_log_delete) {
            result.deleted = true;
            source = g_lookup_newest;
            bytes = g_lookup_newest_bytes;
        } else if (g_lookup_edit_seen && g_lookup_oldest_bytes &&
                   (g_lookup_oldest_bytes != g_lookup_newest_bytes ||
                    !bytes_equal(g_lookup_oldest, g_lookup_newest, g_lookup_oldest_bytes))) {
            result.edited = true;
            source = g_lookup_oldest;
            bytes = g_lookup_oldest_bytes;
        }
    }
    if (source && text && capacity > 1) {
        u32 copy = minimum<u32>(bytes, capacity - 1);
        // Keep a whole UTF-8 character at the cut.
        while (copy && copy < bytes && (static_cast<unsigned char>(source[copy]) & 0xC0) == 0x80) --copy;
        copy_bytes(text, source, copy);
        text[copy] = 0;
        result.bytes = copy;
    }
    ReleaseSRWLockExclusive(&g_lock);
    *out = result;
    return result.found;
}

} // namespace maicord
