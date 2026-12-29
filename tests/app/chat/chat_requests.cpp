// The chat requests of src/app/chat: each reaches the transport with the official client's exact target, method,
// route and body, and the answers decode. One entry each.
#include "maicord/app/chat/account_private_channel.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/win32_kernel.hpp"
#include "maicord/app/chat/account_preload_messages.hpp"
#include "maicord/model/chat/private_preview.hpp"
#include "maicord/app/chat/account_saved_messages.hpp"
#include "../../support/rest_submit_hook.hpp"
#include "../../support/test_check.hpp"

namespace maicord {
namespace private_channel_account_test {
RestCapture capture;
bool target(Utf8View expected) noexcept {
    return utf8_equal({reinterpret_cast<const char*>(capture.target), capture.target_bytes}, expected);
}
bool body(Utf8View expected) noexcept {
    return utf8_equal({reinterpret_cast<const char*>(capture.body), capture.body_bytes}, expected);
}
bool route(RestMethod method, u64 major_key) noexcept {
    return capture.route.method == method && capture.route.major_key == major_key &&
           capture.route.major == (major_key ? RestMajorParameter::channel : RestMajorParameter::none);
}
PrivateChannelActionRequest action(PrivateChannelActionKind kind, u64 channel = 10, u64 user = 0) noexcept {
    PrivateChannelActionRequest request{};
    request.kind = kind;
    request.channel_id = channel;
    request.user_id = user;
    return request;
}
void transport() noexcept {
    RestClient details{};
    auto create = action(PrivateChannelActionKind::create, 0);
    create.recipients[0] = 2;
    create.recipients[1] = 3;
    create.recipient_count = 2;
    // Opening a private channel: POST /users/@me/channels {recipients:[ids]}.
    check(account_private_channel_submit(&details, &create, 101).ok() && capture.safe && capture.client == &details &&
              capture.request_id == 101 && capture.json && target(utf8_literal("/api/v9/users/@me/channels")) &&
              body(utf8_literal(R"({"recipients":["2","3"]})")) && route(RestMethod::post, 0),
          "private channel: group create posts the recipient list in the shared DM bucket");
    create.recipients[0] = 7;
    create.recipient_count = 1;
    check(account_private_channel_submit(&details, &create, 102).ok() && body(utf8_literal(R"({"recipients":["7"]})")),
          "private channel: a single recipient creates or returns the one-to-one DM");
    auto add = action(PrivateChannelActionKind::add_recipient, 10, 4);
    check(account_private_channel_submit(&details, &add, 103).ok() && capture.safe && !capture.json &&
              !capture.body_bytes && target(utf8_literal("/api/v9/channels/10/recipients/4")) &&
              route(RestMethod::put, 10),
          "private channel: add people is a bodyless PUT on the channel recipient");
    auto remove = action(PrivateChannelActionKind::remove_recipient, 10, 4);
    check(account_private_channel_submit(&details, &remove, 104).ok() && !capture.body_bytes &&
              target(utf8_literal("/api/v9/channels/10/recipients/4")) &&
              route(RestMethod::delete_method, 10),
          "private channel: remove from group is a DELETE on the same recipient");
    auto rename = action(PrivateChannelActionKind::rename);
    const auto name = utf8_literal("Weekend \"plans\" 🎉");
    copy_bytes(rename.name, name.data, name.bytes);
    rename.name_bytes = static_cast<u16>(name.bytes);
    check(account_private_channel_submit(&details, &rename, 105).ok() && capture.json &&
              target(utf8_literal("/api/v9/channels/10")) &&
              body(utf8_literal(R"({"name":"Weekend \"plans\" 🎉"})")) && route(RestMethod::patch, 10),
          "private channel: rename PATCHes an escaped name");
    rename.name_bytes = 0;
    check(account_private_channel_submit(&details, &rename, 106).ok() && body(utf8_literal(R"({"name":""})")),
          "private channel: an empty name clears the custom group name");
    auto leave = action(PrivateChannelActionKind::leave);
    check(account_private_channel_submit(&details, &leave, 107).ok() &&
              target(utf8_literal("/api/v9/channels/10?silent=false")) && !capture.body_bytes &&
              route(RestMethod::delete_method, 10),
          "private channel: leave announces the departure by default");
    leave.silent = true;
    check(account_private_channel_submit(&details, &leave, 108).ok() &&
              target(utf8_literal("/api/v9/channels/10?silent=true")),
          "private channel: silent leave sets the silent query");
    auto ring = action(PrivateChannelActionKind::ring);
    check(account_private_channel_submit(&details, &ring, 109).ok() && capture.json &&
              target(utf8_literal("/api/v9/channels/10/call/ring")) && body(utf8_literal(R"({"recipients":null})")),
          "private channel: ring without recipients rings everyone");
    auto stop = action(PrivateChannelActionKind::stop_ringing);
    check(account_private_channel_submit(&details, &stop, 110).ok() &&
              target(utf8_literal("/api/v9/channels/10/call/stop-ringing")) && body(utf8_literal("{}")),
          "private channel: decline stops ringing with an empty body");
    stop.recipients[0] = 4;
    stop.recipient_count = 1;
    check(account_private_channel_submit(&details, &stop, 111).ok() && body(utf8_literal(R"({"recipients":["4"]})")),
          "private channel: stop ringing can target listed members");

    char long_name[kPrivateChannelNameMaximumCodepoints + 1];
    for (auto& c : long_name) c = 'a';
    const bool longest = private_channel_name_valid({long_name, sizeof(long_name) - 1});
    const bool over = !private_channel_name_valid({long_name, sizeof(long_name)});
    long_name[0] = static_cast<char>(0xff);
    check(longest && over && !private_channel_name_valid({long_name, 1}),
          "private channel: names over the limit or not UTF-8 are refused");
}
} // namespace private_channel_account_test
} // namespace maicord
extern "C" __declspec(noreturn) void WINAPI maicord_account_private_channel_test_entry() noexcept {
    maicord::rest_install_capture(maicord::private_channel_account_test::capture);
    maicord::private_channel_account_test::transport();
    maicord::test_process_exit(maicord::g_failures ? 1 : 0);
}

namespace maicord {
namespace private_preview_test {
RestCapture capture;
bool shows(const PrivatePreviewStore& store, u64 channel, u64 message, PrivatePreviewKind kind, Utf8View text,
           u32 count = 0) noexcept {
    const PrivatePreview* preview = private_preview_store_find(store, channel);
    return preview && preview->message_id == message && preview->kind == kind && preview->count == count &&
           utf8_equal({preview->text, preview->text_bytes}, text);
}

void request() noexcept {
    RestClient details{};
    PreloadMessagesRequest preload{};
    preload.channel_ids[0] = 1440000000000000001ull;
    preload.channel_ids[1] = 22;
    preload.count = 2;
    // Userdoccers, Preload Messages: POST /channels/preload-messages {"channel_ids":[...]}.
    const auto& route = capture.route;
    check(account_preload_messages_submit(&details, &preload, 301).ok() && capture.safe && capture.client == &details &&
              capture.request_id == 301 && capture.json &&
              utf8_equal({reinterpret_cast<const char*>(capture.target), capture.target_bytes},
                         utf8_literal("/api/v9/channels/preload-messages")) &&
              utf8_equal({reinterpret_cast<const char*>(capture.body), capture.body_bytes},
                         utf8_literal(R"({"channel_ids":["1440000000000000001","22"]})")) &&
              route.method == RestMethod::post && route.major == RestMajorParameter::none && !route.major_key &&
              rest_route_valid(route),
          "preload: one JSON POST of the channels' IDs as strings, in the shared bucket");
    for (u32 i = 0; i < kPreloadMessagesMaximumChannels; ++i)
        preload.channel_ids[i] = 0xFFFFFFFFFFFFFFFFull - i;
    preload.count = kPreloadMessagesMaximumChannels;
    const u32 submissions = capture.submissions;
    check(account_preload_messages_submit(&details, &preload, 302).ok() && capture.submissions == submissions + 1 &&
              capture.body_bytes == kPreloadMessagesBodyBytes,
          "preload: 100 channels of the longest IDs fit the body");
    preload.count = kPreloadMessagesMaximumChannels + 1;
    PreloadMessagesRequest zero{};
    zero.count = 1;
    PreloadMessagesRequest none{};
    check(!account_preload_messages_submit(&details, &preload, 303).ok() &&
              !account_preload_messages_submit(&details, &zero, 304).ok() &&
              !account_preload_messages_submit(&details, &none, 305).ok() &&
              capture.submissions == submissions + 1,
          "preload: more than 100 channels, a zero ID or none send nothing");
}

struct Seen {
    u32 count;
    PrivatePreviewStore store;
};
bool seen(void* context, const PrivatePreviewInput& message) noexcept {
    auto& s = *static_cast<Seen*>(context);
    ++s.count;
    private_preview_store_note(&s.store, message);
    return true;
}

void answer() noexcept {
    static u32 structurals[4096];
    static char text[8192];
    // Userdoccers' message object: type, flags (IS_VOICE_MESSAGE 1 << 13), mentions, attachments' content_type,
    // embeds' type, title and url, sticker_items, poll.question.text, message_snapshots and call.
    const auto body = utf8_literal(
        R"([{"id":"500","channel_id":"20","type":0,"author":{"id":"7","username":"kit"},)"
        R"("content":"line\none \"quoted\" \u00e9",)"
        R"("attachments":[],"embeds":[],"referenced_message":{"id":"1","content":"not this"}},)"
        R"({"id":"600","channel_id":"30","type":0,"author":{"id":"8"},"content":"",)"
        R"("attachments":[{"id":"9","filename":"cat.png","content_type":"image/png"},)"
        R"({"id":"10","filename":"dog.gif","content_type":"image/gif"}],"sticker_items":[]},)"
        R"({"id":"700","channel_id":"40","author":{"id":"8"},"content":"","sticker_items":[{"id":"3","name":"Wave"}]},)"
        R"({"id":"800","channel_id":"50","author":{"id":"8"},"content":"",)"
        R"("embeds":[{"type":"rich","title":"Release notes","url":"https://example.com"}]},)"
        R"({"id":"810","channel_id":"51","type":3,"author":{"id":"8"},"content":"",)"
        R"("call":{"participants":["8","99"],"ended_timestamp":"2025-01-01T00:00:00.000000+00:00"}},)"
        R"({"id":"811","channel_id":"52","type":3,"author":{"id":"8"},"content":"",)"
        R"("call":{"participants":["8"],"ended_timestamp":"2025-01-01T00:00:00.000000+00:00"}},)"
        R"({"id":"812","channel_id":"53","type":3,"author":{"id":"8"},"content":"",)"
        R"("call":{"participants":["8"],"ended_timestamp":null}},)"
        R"({"id":"820","channel_id":"54","type":1,"author":{"id":"8"},"content":"",)"
        R"("mentions":[{"id":"12","username":"pal"}]},)"
        R"({"id":"830","channel_id":"55","type":0,"flags":8192,"author":{"id":"8"},"content":"",)"
        R"("attachments":[{"id":"11","filename":"voice-message.ogg","content_type":"audio/ogg"}]},)"
        R"({"id":"840","channel_id":"56","type":0,"author":{"id":"8"},"content":"",)"
        R"("poll":{"question":{"text":"Lunch?"},"answers":[]}},)"
        R"({"id":"850","channel_id":"57","type":0,"author":{"id":"8"},"content":"",)"
        R"("message_snapshots":[{"message":{"content":"elsewhere"}}]},)"
        R"({"id":"900","author":{"id":"8"},"content":"no channel"},"not a message"])");
    Seen s{};
    check(preload_messages_decode(body, {structurals, 4096}, {text, sizeof(text)}, 99, seen, &s) && s.count == 11 &&
              shows(s.store, 20, 500, PrivatePreviewKind::text, utf8_literal("line one \"quoted\" \xC3\xA9")) &&
              private_preview_store_find(s.store, 20)->author_id == 7 &&
              shows(s.store, 30, 600, PrivatePreviewKind::images, {}, 2) &&
              shows(s.store, 40, 700, PrivatePreviewKind::sticker, utf8_literal("Wave")) &&
              shows(s.store, 50, 800, PrivatePreviewKind::text, utf8_literal("Release notes")) &&
              !private_preview_store_find(s.store, 0),
          "preload: each message's channel, author, unescaped content, attachments by medium, sticker and embed "
          "title; a message without a channel and a non-object are left out");
    check(shows(s.store, 51, 810, PrivatePreviewKind::call_ended, {}) &&
              shows(s.store, 52, 811, PrivatePreviewKind::call_missed, {}) &&
              shows(s.store, 53, 812, PrivatePreviewKind::call_ongoing, {}) &&
              shows(s.store, 54, 820, PrivatePreviewKind::member_added, {}) &&
              private_preview_store_find(s.store, 54)->member_id == 12 &&
              shows(s.store, 55, 830, PrivatePreviewKind::voice, {}) &&
              shows(s.store, 56, 840, PrivatePreviewKind::poll, utf8_literal("Lunch?")) &&
              shows(s.store, 57, 850, PrivatePreviewKind::forward, {}),
          "preload: a call this account joined, missed or still going on; a member added; a voice message; a poll; "
          "a forward");
    private_preview_store_release(&s.store);
    Seen none{};
    check(!preload_messages_decode(utf8_literal(R"({"messages":[]})"), {structurals, 4096}, {text, sizeof(text)}, 99,
                                   seen, &none) &&
              !preload_messages_decode(utf8_literal("[{"), {structurals, 4096}, {text, sizeof(text)}, 99, seen,
                                       &none) &&
              preload_messages_decode(utf8_literal("[]"), {structurals, 4096}, {text, sizeof(text)}, 99, seen,
                                      &none) &&
              !none.count,
          "preload: an object or broken JSON fails, an empty array shows nothing");
    Seen small{};
    check(preload_messages_decode(body, {structurals, 4096}, {text, 8}, 99, seen, &small) && small.count == 9 &&
              !private_preview_store_find(small.store, 20) && !private_preview_store_find(small.store, 50),
          "preload: a message whose text does not fit is left out");
    private_preview_store_release(&small.store);
}
} // namespace private_preview_test
} // namespace maicord

extern "C" __declspec(noreturn) void WINAPI maicord_private_preview_test_entry() noexcept {
    using namespace maicord::private_preview_test;
    maicord::rest_install_capture(capture);
    request();
    answer();
    maicord::test_process_exit(maicord::g_failures ? 1 : 0);
}
