// The Message Logger: one bounded JSON Lines file, duplicate creates dropped, content capped to one line, and the
// file rotated to messages.previous.jsonl before it passes kMessageLogFileMaximumBytes.
#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/core/data_path.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"
#include "maicord/os/file.hpp"
#include "../../support/test_check.hpp"

namespace maicord {
namespace {

void message_log_records() noexcept {
    message_log_close();
    const u64 before = message_log_status().records;
    wchar_t path[512];
    check(data_path(path, 512, L"message-log\\messages.jsonl", false).ok(),
          "message log: the data path of messages.jsonl resolves");
    MessageLogRecord r{};
    r.operation = message_log_create;
    r.id = 9001;
    r.channel_id = 500;
    r.author_id = 7;
    r.timestamp_ms = 1700000000000ull;
    r.content = utf8_literal("hello \"world\"\nline");
    r.author_name = utf8_literal("Ana");
    message_log_observe(nullptr, r);
    message_log_observe(nullptr, r); // A replayed create is dropped by the recent-ID ring.
    const auto created = message_log_status();
    check(created.records == before + 1 && created.open && created.dropped == 0 && created.bytes > 0,
          "message log: a create is written once, through the escaped JSON writer");

    r.operation = message_log_edit;
    r.edited_timestamp_ms = 1700000005000ull;
    r.content = utf8_literal("fixed");
    r.author_name = {};
    message_log_observe(nullptr, r);
    r.operation = static_cast<u8>(message_log_delete | kMessageLogBulkFlag);
    r.content = {};
    r.author_id = 0;
    message_log_observe(nullptr, r);
    const auto edited = message_log_status();
    check(edited.records == before + 3 && edited.bytes > created.bytes && edited.dropped == 0,
          "message log: an edit and a bulk delete follow the create");

    r = {};
    message_log_observe(nullptr, r);
    check(message_log_status().records == before + 3, "message log: records without a message or channel ID are ignored");

    // A content larger than the line budget is cut, marks the record truncated, and still writes one line.
    static char big[6000];
    for (u32 i = 0; i < sizeof(big); ++i) big[i] = 'x';
    r = {};
    r.operation = message_log_create;
    r.id = 9002;
    r.channel_id = 500;
    r.content = {big, sizeof(big)};
    message_log_observe(nullptr, r);
    const auto capped = message_log_status();
    check(capped.records == before + 4 && capped.dropped == edited.dropped &&
              capped.bytes - edited.bytes <= kMessageLogLineMaximumBytes + 64,
          "message log: oversized content is truncated to one bounded line");

    // Fill past the 4 MiB cap: the file rotates once (or more) and never grows past the cap.
    const u64 rotations_before = capped.rotations;
    const u64 bytes_before = capped.bytes;
    const u32 lines = static_cast<u32>(kMessageLogFileMaximumBytes / 4000) + 4;
    static char line[4000];
    for (u32 i = 0; i < sizeof(line); ++i) line[i] = 'y';
    for (u32 i = 0; i < lines; ++i) {
        r = {};
        r.operation = message_log_create;
        r.id = 100000 + i;
        r.channel_id = 501;
        r.content = {line, sizeof(line)};
        message_log_observe(nullptr, r);
    }
    const auto full = message_log_status();
    wchar_t previous[512];
    FileKind previous_kind{};
    check(full.records == capped.records + lines && full.dropped == capped.dropped &&
              full.rotations > rotations_before && full.bytes <= kMessageLogFileMaximumBytes &&
              full.bytes < bytes_before + kMessageLogFileMaximumBytes &&
              data_path(previous, 512, L"message-log\\messages.previous.jsonl", false).ok() &&
              file_path_kind(previous, &previous_kind) && previous_kind == FileKind::regular,
          "message log: storage is capped at 4 MiB per file and rotates to messages.previous.jsonl");
    message_log_close();
    check(!message_log_status().open, "message log: close releases the file");
}

} // namespace
} // namespace maicord

MAICORD_TEST_ENTRY(maicord_message_log_tests_entry) {
    maicord::message_log_records();
    maicord::test_exit(maicord::g_failures, "message_log");
}
