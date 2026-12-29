// The Message Logger: one bounded binary file, duplicate creates dropped, content capped to one record, and the
// file rotated to messages.previous.bin before it passes kMessageLogFileMaximumBytes; both files together stay
// within kMessageLogTotalMaximumBytes (4 MiB).
#include "maicord/app/chat/messages/message_log.hpp"
#include "maicord/core/byte_order.hpp"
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
    check(data_path(path, 512, L"message-log\\messages.bin", false).ok(),
          "message log: the data path of messages.bin resolves");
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
          "message log: a create is written once as one binary record");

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
              capped.bytes - edited.bytes <= kMessageLogRecordMaximumBytes + 64,
          "message log: oversized content fits one bounded record");

    // Fill past the per-file cap: the file rotates once (or more) and the pair stays inside the 4 MiB total cap.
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
    const bool previous_path =
        data_path(previous, 512, L"message-log\\messages.previous.bin", false).ok() &&
        file_path_kind(previous, &previous_kind) && previous_kind == FileKind::regular;
    FileHandle previous_file = previous_path ? file_open(
        previous, {FileAccess::read, FileCreate::existing,
                   kFileShareRead | kFileShareWrite | kFileShareDelete, 0}) : nullptr;
    u64 previous_bytes = 0;
    const bool previous_size = previous_file && previous_file != INVALID_HANDLE_VALUE &&
                               file_size(previous_file, &previous_bytes) && file_close(previous_file);
    check(full.records == capped.records + lines && full.dropped == capped.dropped &&
              full.rotations > rotations_before && full.bytes <= kMessageLogFileMaximumBytes &&
              full.bytes < bytes_before + kMessageLogFileMaximumBytes && previous_path && previous_size &&
              previous_bytes <= kMessageLogFileMaximumBytes &&
              full.bytes + previous_bytes <= kMessageLogTotalMaximumBytes,
          "message log: storage stays capped at 4 MiB total and rotates to messages.previous.bin");
    // On-demand lookup reads saved text from disk: a delete keeps the last text, an edit keeps the original text.
    MessageLogLookup lookup{};
    char text[256];
    check(message_log_lookup(9001, text, sizeof(text), &lookup) && lookup.found && lookup.deleted && !lookup.edited &&
              utf8_equal(Utf8View{text, lookup.bytes}, utf8_literal("fixed")),
          "message log: lookup of a deleted message returns its last saved text");
    r = {};
    r.operation = message_log_create;
    r.id = 9003;
    r.channel_id = 500;
    r.content = utf8_literal("before");
    message_log_observe(nullptr, r);
    r.operation = message_log_edit;
    r.edited_timestamp_ms = 1700000009000ull;
    r.content = utf8_literal("after");
    message_log_observe(nullptr, r);
    check(message_log_lookup(9003, text, sizeof(text), &lookup) && lookup.found && lookup.edited && !lookup.deleted &&
              utf8_equal(Utf8View{text, lookup.bytes}, utf8_literal("before")),
          "message log: lookup of an edited message returns the original text");
    const bool plain = message_log_lookup(100000, text, sizeof(text), &lookup);
    check(plain && lookup.found, "message log: lookup finds a regular message");
    check(!lookup.deleted && !lookup.edited && lookup.bytes == 0,
          "message log: lookup of an unedited message returns no saved text");
    message_log_wipe();
    wchar_t current[512];
    FileKind kind{};
    check(message_log_status().records == 0 && !message_log_status().open &&
              !message_log_lookup(9001, text, sizeof(text), &lookup) &&
              data_path(current, 512, L"message-log\\messages.bin", false).ok() &&
              !file_path_kind(current, &kind) && !file_path_kind(previous, &kind),
          "message log: wipe deletes both files and resets the counters");
    // Exact binary record layout: little-endian header fields, zero reserved bytes and raw content bytes.
    r = {};
    r.operation = message_log_create;
    r.id = 18446744073709551615ull;
    r.channel_id = 1;
    r.content = utf8_literal("x");
    message_log_observe(nullptr, r);
    FileHandle exact_file = file_open(
        current, {FileAccess::read, FileCreate::existing, kFileShareRead | kFileShareWrite | kFileShareDelete, 0});
    u8 exact_bytes[128]{};
    u32 exact_read = 0;
    const bool exact_ok = exact_file && exact_file != INVALID_HANDLE_VALUE &&
                          file_read(exact_file, exact_bytes, sizeof(exact_bytes), &exact_read) && file_close(exact_file);
    bool exact_layout = exact_ok && exact_read == 57 && byte_load_le32(exact_bytes + 0) == 1 &&
                        exact_bytes[4] == message_log_create && exact_bytes[5] == 0 && exact_bytes[6] == 0 &&
                        exact_bytes[7] == 0 && byte_load_le64(exact_bytes + 8) == 18446744073709551615ull &&
                        byte_load_le64(exact_bytes + 16) == 1 && byte_load_le64(exact_bytes + 24) == 0 &&
                        byte_load_le64(exact_bytes + 32) == 0 && byte_load_le64(exact_bytes + 40) == 0 &&
                        byte_load_le32(exact_bytes + 48) == 1 && byte_load_le32(exact_bytes + 52) == 0 &&
                        exact_bytes[56] == 'x';
    check(exact_layout && message_log_status().records == 1 && message_log_status().bytes == exact_read,
          "message log: a binary record has the exact little-endian header and raw content bytes");
    // Content beyond the fixed record budget is cut at a UTF-8 boundary and the truncated bit is set.
    static char huge[9000];
    for (u32 i = 0; i < sizeof(huge); ++i) huge[i] = 'z';
    huge[8979] = '\xE2';
    huge[8980] = '\x82';
    huge[8981] = '\xAC';
    r = {};
    r.operation = message_log_create;
    r.id = 18446744073709551614ull;
    r.channel_id = 1;
    r.content = {huge, sizeof(huge)};
    message_log_observe(nullptr, r);
    FileHandle huge_file = file_open(
        current, {FileAccess::read, FileCreate::existing, kFileShareRead | kFileShareWrite | kFileShareDelete, 0});
    u8 huge_header[56]{};
    u32 huge_read = 0;
    const bool huge_ok = huge_file && huge_file != INVALID_HANDLE_VALUE && file_seek(huge_file, 57) &&
                         file_read(huge_file, huge_header, sizeof(huge_header), &huge_read) && huge_read == 56 &&
                         file_close(huge_file);
    const u32 huge_payload = byte_load_le32(huge_header + 0);
    const u32 huge_content = byte_load_le32(huge_header + 48);
    check(huge_ok && huge_payload == kMessageLogRecordMaximumBytes - 56 &&
              huge_content == huge_payload && (huge_header[4] & 0x40u) != 0,
          "message log: oversized content is truncated to one bounded record and marked truncated");
    message_log_wipe();
    message_log_close();
    check(!message_log_status().open, "message log: close releases the file");
}

} // namespace
} // namespace maicord

MAICORD_TEST_ENTRY(maicord_message_log_tests_entry) {
    maicord::message_log_records();
    maicord::test_exit(maicord::g_failures, "message_log");
}
