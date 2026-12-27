#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/win32_kernel.hpp"
#include "maicord/os/file.hpp"

namespace maicord {
namespace {

inline constexpr u32 kLogPathCapacity = 512;
const wchar_t* const kLogPathRelative = L"message-log\\messages.jsonl";
const wchar_t* const kLogPreviousPathRelative = L"message-log\\messages.previous.jsonl";
constexpr FileOpen kLogOpen{FileAccess::write, FileCreate::open_always,
                            kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};
constexpr FileOpen kLogCreate{FileAccess::write, FileCreate::create_always,
                              kFileShareRead | kFileShareWrite | kFileShareDelete, kFileSequential};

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
char g_line[kMessageLogLineMaximumBytes];

struct Writer {
    u32 count;
    bool append(char c) noexcept {
        if (count >= kMessageLogLineMaximumBytes) return false;
        g_line[count++] = c;
        return true;
    }
    bool append(const char* text, u32 bytes) noexcept {
        if (bytes > kMessageLogLineMaximumBytes - count) return false;
        copy_bytes(g_line + count, text, bytes);
        count += bytes;
        return true;
    }
    bool append_literal(const char* text) noexcept {
        u32 bytes = 0;
        while (text[bytes]) ++bytes;
        return append(text, bytes);
    }
    bool append_u64(u64 value) noexcept {
        char digits[20];
        u32 n = 0;
        do {
            digits[n++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value);
        if (n > kMessageLogLineMaximumBytes - count) return false;
        while (n) g_line[count++] = digits[--n];
        return true;
    }
    // JSON string body (without the quotes); room for the closing quote is kept by the caller. Stops early and
    // reports truncation when the line is full or `limit` bytes were taken.
    bool append_escaped(ConstSlice<char> text, u32 limit, bool* truncated) noexcept {
        static constexpr char kHex[] = "0123456789abcdef";
        u32 offset = 0;
        while (offset < text.count && offset < limit) {
            const unsigned char c = static_cast<unsigned char>(text.data[offset]);
            const u32 need = c == '"' || c == '\\' ? 2u : c < 0x20 ? 6u : 1u;
            // Keep room for the closing quote and the trailing ,"truncated":true.
            if (count + need >= kMessageLogLineMaximumBytes - 32) {
                *truncated = true;
                break;
            }
            if (c == '"' || c == '\\') {
                g_line[count++] = '\\';
                g_line[count++] = static_cast<char>(c);
            } else if (c < 0x20) {
                g_line[count++] = '\\';
                g_line[count++] = 'u';
                g_line[count++] = '0';
                g_line[count++] = '0';
                g_line[count++] = kHex[c >> 4];
                g_line[count++] = kHex[c & 15];
            } else {
                g_line[count++] = static_cast<char>(c);
            }
            ++offset;
        }
        if (offset < text.count) *truncated = true;
        return true;
    }
};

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
    if (!file_seek(g_state.file, g_state.bytes)) {
        file_close(g_state.file);
        g_state.file = nullptr;
        g_state.failed = true;
        return false;
    }
    return true;
}

void drop_file() noexcept {
    if (g_state.file && g_state.file != INVALID_HANDLE_VALUE) file_close(g_state.file);
    g_state.file = nullptr;
    g_state.bytes = 0;
    g_state.failed = true;
}

// Closes the full file, moves it to messages.previous.jsonl (replacing the older one) and starts an empty file.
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

const char* operation_name(u8 operation) noexcept {
    switch (operation & static_cast<u8>(~kMessageLogBulkFlag)) {
    case message_log_create: return "create";
    case message_log_edit: return "edit";
    case message_log_delete: return "delete";
    default: return nullptr;
    }
}

} // namespace

void message_log_observe(void* context, const MessageLogRecord& record) noexcept {
    static_cast<void>(context);
    const u8 operation = static_cast<u8>(record.operation & static_cast<u8>(~kMessageLogBulkFlag));
    const char* name = operation_name(operation);
    if (!name || !record.id || !record.channel_id) return;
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

    Writer out{};
    bool truncated_content = false, truncated_name = false;
    bool ok = out.append_literal("{\"op\":\"") && out.append_literal(name) && out.append('"');
    if (record.operation & kMessageLogBulkFlag) ok = ok && out.append_literal(",\"bulk\":true");
    ok = ok && out.append_literal(",\"id\":") && out.append_u64(record.id) && out.append_literal(",\"channel\":") &&
         out.append_u64(record.channel_id);
    if (operation != message_log_delete) {
        ok = ok && out.append_literal(",\"author\":") && out.append_u64(record.author_id) && out.append_literal(",\"ts\":") &&
             out.append_u64(record.timestamp_ms) && out.append_literal(",\"edited\":") &&
             out.append_u64(record.edited_timestamp_ms);
        if (record.author_name.bytes && record.author_name.data) {
            ok = ok && out.append_literal(",\"author_name\":\"") &&
                 out.append_escaped(ConstSlice<char>{record.author_name.data, record.author_name.bytes}, 256,
                                    &truncated_name) &&
                 out.append('"');
        }
        ok = ok && out.append_literal(",\"content\":\"");
        if (ok && record.content.bytes && record.content.data) {
            const ConstSlice<char> content{record.content.data, record.content.bytes};
            // Keep a whole UTF-8 character at the cut: not past the last boundary inside the remaining room.
            u32 limit = content.count;
            if (ok) {
                const u32 room = out.count < kMessageLogLineMaximumBytes - 2 ? kMessageLogLineMaximumBytes - 2 - out.count : 0;
                if (limit > room) limit = room;
                while (limit && limit < content.count && (static_cast<unsigned char>(content.data[limit]) & 0xC0) == 0x80)
                    --limit;
            }
            // Keep two bytes for the closing quote so a truncated string still closes.
            if (limit > 0 && out.count + 1 < kMessageLogLineMaximumBytes) {
                const u32 save = out.count;
                ok = out.append_escaped(content, limit, &truncated_content) && out.append('"');
                if (!ok) out.count = save;
            } else {
                ok = ok && out.append('"');
            }
        } else {
            ok = ok && out.append('"');
        }
        if (truncated_content || truncated_name) ok = ok && out.append_literal(",\"truncated\":true");
    }
    ok = ok && out.append_literal("}\n");
    if (!ok) {
        ++g_state.dropped;
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    if (g_state.bytes + out.count > kMessageLogFileMaximumBytes && !rotate()) {
        ++g_state.dropped;
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    u32 written = 0;
    if (!file_write(g_state.file, g_line, out.count, &written) || written != out.count) {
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

} // namespace maicord
