#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"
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
constexpr FileOpen kLogRead{FileAccess::read, FileCreate::existing,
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
// On-demand lookup scratch (touched only while a lookup runs).
char g_scan_chunk[8192];
char g_scan_line[kMessageLogLineMaximumBytes];
char g_scan_content[kMessageLogLineMaximumBytes];
char g_lookup_newest[kMessageLogLineMaximumBytes];
char g_lookup_oldest[kMessageLogLineMaximumBytes];
u32 g_scan_content_bytes;
u32 g_lookup_newest_bytes;
u32 g_lookup_oldest_bytes;
u64 g_lookup_id;
u8 g_lookup_newest_op;
bool g_lookup_found, g_lookup_edit_seen;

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
    template <usize N>
    bool append_literal(const char (&text)[N]) noexcept {
        return append(text, static_cast<u32>(N - 1));
    }
    bool append_u64(u64 value) noexcept {
        char digits[20];
        const u32 n = decimal_write(digits, value);
        if (n > kMessageLogLineMaximumBytes - count) return false;
        copy_bytes(g_line + count, digits, n);
        count += n;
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


// Decodes one JSON string at *at (the opening quote) into out[0..cap), advancing past its closing quote.
bool scan_string(const char* s, u32 n, u32* at, char* out, u32 cap, u32* written) noexcept {
    if (*at >= n || s[*at] != '"') return false;
    ++*at;
    u32 w = 0;
    while (*at < n) {
        const char c = s[(*at)++];
        if (c == '"') {
            if (written) *written = w;
            return true;
        }
        char decoded = c;
        if (c == '\\') {
            if (*at >= n) return false;
            const char e = s[(*at)++];
            decoded = e;
            if (e == 'n') decoded = '\n';
            else if (e == 'r') decoded = '\r';
            else if (e == 't') decoded = '\t';
            else if (e == 'b') decoded = '\b';
            else if (e == 'f') decoded = '\f';
            else if (e == 'u') {
                if (*at + 4 > n) return false;
                u32 value = 0;
                for (u32 i = 0; i < 4; ++i) {
                    const char h = s[*at + i];
                    value <<= 4;
                    value |= h >= '0' && h <= '9' ? static_cast<u32>(h - '0')
                             : h >= 'a' && h <= 'f' ? static_cast<u32>(h - 'a' + 10)
                             : h >= 'A' && h <= 'F' ? static_cast<u32>(h - 'A' + 10)
                                                    : 0u;
                }
                *at += 4;
                decoded = static_cast<char>(value & 0xFF);
            }
        }
        if (out && w < cap) out[w++] = decoded;
    }
    return false;
}

bool key_is(const char* key, u32 len, const char* want) noexcept {
    u32 i = 0;
    for (; i < len && want[i]; ++i)
        if (key[i] != want[i]) return false;
    return i == len && !want[i];
}

// Parses one JSON Lines record written by message_log_observe. Content lands in g_scan_content.
bool scan_log_line(const char* s, u32 n, u8* op, u64* id) noexcept {
    u32 at = 0;
    while (at < n && (s[at] == ' ' || s[at] == '\r')) ++at;
    if (at >= n || s[at] != '{') return false;
    ++at;
    *op = 0;
    *id = 0;
    g_scan_content_bytes = 0;
    while (at < n) {
        while (at < n && (s[at] == ' ' || s[at] == ',')) ++at;
        if (at >= n) return false;
        if (s[at] == '}') return true;
        char key[16];
        u32 key_len = 0;
        if (!scan_string(s, n, &at, key, sizeof(key), &key_len)) return false;
        if (at >= n || s[at] != ':') return false;
        ++at;
        if (at >= n) return false;
        if (s[at] == '"') {
            u32 len = 0;
            if (key_is(key, key_len, "op")) {
                char value[8];
                if (!scan_string(s, n, &at, value, sizeof(value), &len)) return false;
                *op = key_is(value, len, "create") ? message_log_create
                      : key_is(value, len, "edit") ? message_log_edit
                      : key_is(value, len, "delete") ? message_log_delete
                                                     : 0;
            } else if (key_is(key, key_len, "content")) {
                if (!scan_string(s, n, &at, g_scan_content, sizeof(g_scan_content), &g_scan_content_bytes))
                    return false;
            } else if (!scan_string(s, n, &at, nullptr, 0, nullptr)) {
                return false;
            }
        } else if (s[at] == 't' || s[at] == 'f') {
            while (at < n && s[at] != ',' && s[at] != '}') ++at;
        } else {
            u64 value = 0;
            const u32 start = at;
            while (at < n && s[at] >= '0' && s[at] <= '9') value = value * 10 + static_cast<u64>(s[at++] - '0');
            if (at == start) return false;
            if (key_is(key, key_len, "id")) *id = value;
        }
    }
    return false;
}

void scan_log_file(const wchar_t* path) noexcept {
    const FileHandle file = file_open(path, kLogRead);
    if (file == INVALID_HANDLE_VALUE) return;
    u32 line_len = 0;
    bool overlong = false;
    for (;;) {
        u32 got = 0;
        if (!file_read(file, g_scan_chunk, sizeof(g_scan_chunk), &got) || !got) break;
        for (u32 i = 0; i < got; ++i) {
            const char c = g_scan_chunk[i];
            if (c == '\n') {
                u8 op = 0;
                u64 id = 0;
                if (!overlong && line_len && scan_log_line(g_scan_line, line_len, &op, &id) && id == g_lookup_id &&
                    op) {
                    // Files are scanned oldest first (previous, then current) and lines top to bottom: the last
                    // matching record is the newest, the first content the original text.
                    g_lookup_found = true;
                    g_lookup_newest_op = op;
                    if (op == message_log_edit) g_lookup_edit_seen = true;
                    if (op != message_log_delete && g_scan_content_bytes) {
                        const u32 bytes = minimum<u32>(g_scan_content_bytes, sizeof(g_lookup_newest) - 1);
                        if (!g_lookup_oldest_bytes) {
                            copy_bytes(g_lookup_oldest, g_scan_content, bytes);
                            g_lookup_oldest_bytes = bytes;
                        }
                        copy_bytes(g_lookup_newest, g_scan_content, bytes);
                        g_lookup_newest_bytes = bytes;
                    }
                }
                line_len = 0;
                overlong = false;
            } else if (line_len < sizeof(g_scan_line) - 1) {
                g_scan_line[line_len++] = c;
            } else {
                overlong = true;
            }
        }
    }
    file_close(file);
}

Utf8View operation_name(u8 operation) noexcept {
    switch (operation & static_cast<u8>(~kMessageLogBulkFlag)) {
    case message_log_create: return utf8_literal("create");
    case message_log_edit: return utf8_literal("edit");
    case message_log_delete: return utf8_literal("delete");
    default: return {};
    }
}

} // namespace

void message_log_observe(void* context, const MessageLogRecord& record) noexcept {
    static_cast<void>(context);
    const u8 operation = static_cast<u8>(record.operation & static_cast<u8>(~kMessageLogBulkFlag));
    const Utf8View name = operation_name(operation);
    if (!name.data || !record.id || !record.channel_id) return;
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
    bool ok = out.append_literal("{\"op\":\"") && out.append(name.data, name.bytes) && out.append('"');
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
    ReleaseSRWLockExclusive(&g_lock);
    if (source && text && capacity > 1) {
        u32 copy = minimum<u32>(bytes, capacity - 1);
        // Keep a whole UTF-8 character at the cut.
        while (copy && copy < bytes && (static_cast<unsigned char>(source[copy]) & 0xC0) == 0x80) --copy;
        copy_bytes(text, source, copy);
        text[copy] = 0;
        result.bytes = copy;
    }
    *out = result;
    return result.found;
}

} // namespace maicord
