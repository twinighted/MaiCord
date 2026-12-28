#pragma once
#include "maicord/core/base.hpp"
#include "maicord/core/utf.hpp"

namespace maicord {

// Message Logger: a bounded local record of received messages, edits and deletions as JSON Lines.
// One file under %LOCALAPPDATA%\MaiCord\message-log\messages.jsonl rotates to messages.previous.jsonl, so the log
// never holds more than two files of kMessageLogFileMaximumBytes each (8 MiB total) on any disk. Memory is fixed:
// one shared line buffer, a tiny ring of recent message IDs for de-duplication, no heap allocation.
enum MessageLogOperation : u8 { message_log_create = 1, message_log_edit = 2, message_log_delete = 3 };
// A bulk delete marks each member record with this bit.
inline constexpr u8 kMessageLogBulkFlag = 0x80;
inline constexpr u64 kMessageLogFileMaximumBytes = 4ull * 1024 * 1024;
inline constexpr u32 kMessageLogLineMaximumBytes = 8192;
inline constexpr u32 kMessageLogRecentIds = 256;

struct MessageLogRecord {
    u8 operation; // MessageLogOperation, optionally with kMessageLogBulkFlag
    u64 id, channel_id, author_id, timestamp_ms, edited_timestamp_ms;
    // Borrowed only for the call; UTF-8. Content is cut at a character boundary to fit one line.
    Utf8View content;
    Utf8View author_name;
};

struct MessageLogStatus {
    u64 records;
    u64 dropped;
    u64 bytes;
    u32 rotations;
    bool open;
};

// The sink for MessageEventPump::message_log_observe; context is ignored. Never allocates or throws; a failed or
// full disk stops the log for this session instead of blocking the gateway drain.
void message_log_observe(void* context, const MessageLogRecord& record) noexcept;
MessageLogStatus message_log_status() noexcept;
// Closes the file and forgets a previous failure (the next record opens it again). Counters are kept.
void message_log_close() noexcept;
// Closes the log and deletes both files (Clear RAM and Deep Sleep). Every counter and the recent-id ring go back
// to zero.
void message_log_wipe() noexcept;

// On-demand read of one message's saved text from disk (no heap): for a deleted message, the newest saved text
// before the delete; for an edited message, the original text (when it differs from the latest). Regular messages,
// and messages the client never received, report found == false or bytes == 0. `text` receives UTF-8 cut at a
// character boundary inside `capacity`.
struct MessageLogLookup {
    bool found;
    bool deleted;
    bool edited;
    u32 bytes;
};
bool message_log_lookup(u64 id, char* text, u32 capacity, MessageLogLookup* out) noexcept;

} // namespace maicord
