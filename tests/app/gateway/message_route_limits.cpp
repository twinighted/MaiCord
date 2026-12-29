// Gateway messages whose parts the decoder cannot keep (regression tests): the message still routes and appears in the
// timeline, or the route refuses it whole.
#include "maicord/app/gateway/client_dispatch.hpp"
#include "maicord/app/gateway/client_event.hpp"
#include "maicord/model/chat/chat_state.hpp"
#include "maicord/model/user/activity.hpp"
#include "maicord/model/chat/message_rich_store.hpp"
#include "maicord/core/arena.hpp"
#include "../../support/test_check.hpp"
#include "../../support/gateway_message_scratch.hpp"
#include "../../support/message_timeline_fixture.hpp"

namespace maicord::message_route_limits_test {
struct Fixture {
    u64 bulk_ids[kGatewayBulkDeleteMaximumIds];
    u32 structurals[2048];
    char packed[16384];
} fixture{};
bool route(Utf8View json, GatewayClientEvent* event, ConstSlice<u8>* payload) noexcept {
    GatewayEnvelope envelope{};
    return gateway_decode_envelope(json, {fixture.structurals, 2048}, 32, &envelope).ok() &&
           gateway_client_route_dispatch(
               envelope, {fixture.structurals, 2048}, 32, {fixture.packed, sizeof(fixture.packed)},
               {fixture.bulk_ids, kGatewayBulkDeleteMaximumIds}, 42, event, payload, gateway_test_message_scratch())
               .ok();
}
// A message from which a thread was started carries the thread object. A thread name longer than the decoder keeps
// (here 50 three-byte characters, 150 bytes) is dropped with a truncation mark, and the message has no other rich
// data: the timeline with a rich store must still show the message.
void thread_name_message() noexcept {
    static struct : MessageTimelineStorage<4, 1024>, MessageRichStorage<4, 1024> {} f;
    char wire[1024]{};
    u32 used = 0;
    const auto add = [&](const char* part) noexcept {
        while (*part && used + 1 < sizeof(wire)) wire[used++] = *part++;
    };
    add(R"({"op":0,"t":"MESSAGE_CREATE","s":20,"d":{"id":"600","channel_id":"7","author":{"id":"41","username":"a"},)"
        R"("content":"start","timestamp":"2026-10-04T12:00:00Z","flags":32,"thread":{"id":"600","type":11,)"
        R"("guild_id":"9","parent_id":"7","name":")");
    for (u32 i = 0; i < 50; ++i) add("\xE7\xB7\x9A");
    add(R"(","thread_metadata":{"archived":false}}}})");
    GatewayClientEvent event{};
    ConstSlice<u8> payload{};
    u64 ids[1]{};
    const bool ready =
        f.open_store() && f.open_rich() && f.open_timeline(0, 100, 100, true) &&
        message_timeline_bind_rich_store(&f.timeline, &f.rich);
    check(ready && route({wire, used}, &event, &payload) &&
              message_timeline_apply(&f.timeline, event, payload, {ids, 1}).ok() && message_store_find(f.store, 600).ok(),
          "thread name: a message whose thread name the decoder drops still appears in the timeline");
    // A unicode reaction whose name the decoder cannot keep (129 bytes) is refused at the route, not packed without
    // an emoji for the reader to reject.
    used = 0;
    add(R"({"op":0,"t":"MESSAGE_CREATE","s":21,"d":{"id":"601","channel_id":"7","author":{"id":"41","username":"a"},)"
        R"("content":"r","timestamp":"2026-10-04T12:00:00Z","reactions":[{"count":1,"emoji":{"id":null,"name":")");
    for (u32 i = 0; i < 129; ++i) add("a");
    add(R"("}}]}})");
    check(!route({wire, used}, &event, &payload), "reaction: an unkept unicode emoji name refuses the message at the route");
    // A mention with no username or global name is packed with an empty name, as a snapshot mention is.
    used = 0;
    add(R"({"op":0,"t":"MESSAGE_CREATE","s":22,"d":{"id":"602","channel_id":"7","author":{"id":"41","username":"a"},)"
        R"("content":"m","timestamp":"2026-10-04T12:00:00Z","mentions":[{"id":"43"}]}})");
    u64 mention_id = 0;
    Utf8View mention_name{};
    check(route({wire, used}, &event, &payload) && message_timeline_apply(&f.timeline, event, payload, {ids, 1}).ok() &&
              message_store_find(f.store, 602).ok() &&
              gateway_client_event_message_mention_user_at(event, payload, 0, &mention_id, &mention_name) &&
              mention_id == 43 && !mention_name.bytes,
          "mention: a nameless mention routes and its message appears in the timeline");
    // A live message with a poll (the update a cached channel applies, the create the open one applies) decodes with
    // the poll's answer arrays; without them the read fails and the cached channel was dropped.
    used = 0;
    add(R"({"op":0,"t":"MESSAGE_CREATE","s":23,"d":{"id":"603","channel_id":"7","author":{"id":"41","username":"a"},)"
        R"("content":"","timestamp":"2026-10-04T12:00:00Z","poll":{"question":{"text":"Where?"},)"
        R"("answers":[{"answer_id":1,"poll_media":{"text":"Home"}}],"expiry":"2026-10-05T12:00:00Z",)"
        R"("allow_multiselect":false,"layout_type":1}}})");
    check(route({wire, used}, &event, &payload) && message_timeline_apply(&f.timeline, event, payload, {ids, 1}).ok() &&
              message_store_find(f.store, 603).ok(),
          "poll: a live message with a poll appears in the timeline");
}
// SESSIONS_REPLACE carries the current user's own presence: Discord sends no PRESENCE_UPDATE for it. The "all"
// session's activities become the self_activities record; without that session the sessions' activities merge.
void self_sessions() noexcept {
    GatewayClientEvent event{};
    ConstSlice<u8> payload{};
    UserActivityStore store{};
    UserActivitySet set{};
    const auto all = route(utf8_literal(
        R"({"op":0,"t":"SESSIONS_REPLACE","s":30,"d":[)"
        R"({"session_id":"all","status":"online","activities":[{"type":2,"name":"Spotify",)"
        R"("id":"spotify:1","details":"Self Song","state":"Self Artist; Other Artist",)"
        R"("sync_id":"4uLU6hMCjMI75M1A2tKUQC","party":{"id":"spotify:42"},)"
        R"("assets":{"large_image":"spotify:ab67616d0000b273"},"flags":48}],)"
        R"("hidden_activities":[],"active":true,"client_info":{}},)"
        R"({"session_id":"other","status":"online","activities":[{"type":0,"name":"A Game"}],)"
        R"("active":false,"client_info":{}}]})"),
        &event, &payload);
    check(all && event.dispatch_kind == GatewayClientDispatchKind::self_activities && user_activities_check(payload),
          "sessions: SESSIONS_REPLACE routes the current user's sessions as a self_activities record");
    check(user_activity_apply(&store, 42, payload, 0, false) && user_activity_find(store, 42, &set) && set.count == 1 &&
              user_activity_is_spotify(set.items[0]) &&
              utf8_equal(user_activity_text(set.items[0], UserActivityField::state),
                         utf8_literal("Self Artist; Other Artist")),
          "sessions: the all session supplies the current user's Spotify activity and artists");
    // Without an all session the sessions' activities merge, without repeats and up to the cap.
    const auto merged = route(utf8_literal(
        R"({"op":0,"t":"SESSIONS_REPLACE","s":31,"d":[)"
        R"({"session_id":"desktop","status":"online","activities":[)"
        R"({"type":2,"name":"Spotify","details":"Self Song","state":"Self Artist; Other Artist",)"
        R"("sync_id":"4uLU6hMCjMI75M1A2tKUQC","party":{"id":"spotify:42"},"flags":48}],"active":true},)"
        R"({"session_id":"mobile","status":"online","activities":[)"
        R"({"type":2,"name":"Spotify","details":"Self Song","state":"Self Artist; Other Artist",)"
        R"("sync_id":"4uLU6hMCjMI75M1A2tKUQC","party":{"id":"spotify:42"},"flags":48},)"
        R"({"type":0,"name":"Handheld Game"}],"active":true}]})"),
        &event, &payload);
    check(merged && event.dispatch_kind == GatewayClientDispatchKind::self_activities &&
              user_activity_apply(&store, 42, payload, 0, false) && user_activity_find(store, 42, &set) &&
              set.count == 2 && user_activity_is_spotify(set.items[0]) &&
              utf8_equal(user_activity_text(set.items[1], UserActivityField::name), utf8_literal("Handheld Game")),
          "sessions: sessions without an all session merge their activities once each");
    // An all session without activities clears the own set; data that is not a session array changes nothing.
    const auto cleared = route(utf8_literal(
        R"({"op":0,"t":"SESSIONS_REPLACE","s":32,"d":[{"session_id":"all","status":"online",)"
        R"("activities":[],"active":true}]})"), &event, &payload);
    const bool empty = cleared && event.dispatch_kind == GatewayClientDispatchKind::self_activities &&
                       payload.count == 2 && user_activities_check(payload) &&
                       user_activity_apply(&store, 42, payload, 0, false) &&
                       !user_activity_find(store, 42, &set);
    const auto unknown = route(utf8_literal(R"({"op":0,"t":"SESSIONS_REPLACE","s":33,"d":{}})"),
                               &event, &payload);
    check(empty && unknown && event.dispatch_kind == GatewayClientDispatchKind::unknown && !payload.count,
          "sessions: an empty all session clears the own activities and malformed data is ignored");
    user_activity_release(&store);
}

// L3/L4: the routed, packed event decodes to the same fields and timeline content as direct typed decode,
// the packed payload is compact typed data instead of the JSON frame, and routing/applying short text and names
// commits no heap arena pages once the fixed stores exist.
void typed_route_matches_direct_and_allocates_nothing() noexcept {
    const Utf8View wire = utf8_literal(
        R"({"op":0,"t":"MESSAGE_CREATE","s":7,"d":{"id":"700","channel_id":"7",)"
        R"("author":{"id":"41","username":"ab","global_name":"Al"},"member":{"nick":"Ally","roles":[]},)"
        R"("content":"hi","timestamp":"2026-10-04T12:00:00Z","flags":0,)"
        R"("mentions":[{"id":"43","username":"bo"}],"nonce":"123"}})");
    static GatewayMessageDecodeScratch direct_scratch;
    static u32 structurals[1024];
    static char direct_content[1024];
    static u64 mention_roles[kGatewayMessageMentionRoleMaximumIds];
    static u64 member_roles[kGatewayMessageMemberRoleMaximumIds];
    GatewayEnvelope direct_envelope{};
    GatewayMessageEvent direct{};
    const bool env_ok = gateway_decode_envelope(wire, {structurals, 1024}, 32, &direct_envelope).ok();
    GatewayEventDecodeResult msg_result{};
    if (env_ok)
        msg_result = gateway_decode_message_create(direct_envelope.data, {structurals, 1024}, 32,
                                                   {direct_content, sizeof(direct_content)},
                                                   {mention_roles, kGatewayMessageMentionRoleMaximumIds},
                                                   {member_roles, kGatewayMessageMemberRoleMaximumIds},
                                                   {direct_scratch.mention_users, kGatewayMessageMentionUserMaximum},
                                                   direct_scratch.rich.view(), 42, &direct);
    GatewayClientEvent routed{};
    ConstSlice<u8> payload{};
    const bool route_ready = route(wire, &routed, &payload);
    GatewayMessageEvent unpacked{};
    const bool unpacked_ready =
        route_ready && gateway_client_event_as_message(routed, payload, gateway_test_message_scratch()->rich.view(),
                                                       &unpacked);
    u64 pushed_mention_id = 0;
    Utf8View pushed_mention_name{};
    const bool mention_getter = unpacked_ready &&
        gateway_client_event_message_mention_user_at(routed, payload, 0, &pushed_mention_id, &pushed_mention_name) &&
        !gateway_client_event_message_mention_user_at(routed, payload, 1, &pushed_mention_id, &pushed_mention_name);
    const bool same = env_ok && msg_result.ok() && mention_getter && direct.id == unpacked.id && direct.channel_id == unpacked.channel_id &&
                      direct.author_id == unpacked.author_id && direct.timestamp_ms == unpacked.timestamp_ms &&
                      direct.nonce == unpacked.nonce && direct.flags == unpacked.flags &&
                      utf8_equal(direct.content, unpacked.content) &&
                      utf8_equal(direct.author_name, unpacked.author_name) &&
                      utf8_equal(direct.member_nick, unpacked.member_nick) &&
                      direct.mention_users.count == 1 && direct.mention_users.data[0].id == 43 &&
                      utf8_equal(direct.mention_users.data[0].name, utf8_literal("bo")) &&
                      pushed_mention_id == 43 && utf8_equal(pushed_mention_name, utf8_literal("bo")) &&
                      payload.count > 0 && payload.count < wire.bytes;
    check(same, "gateway typed route packs short text and names and matches direct decode output");
    struct Pair : MessageTimelineStorage<8, 4096>, MessageRichStorage<8, 4096> {};
    static Pair direct_timeline{}, routed_timeline{};
    const bool timelines_ready = direct_timeline.open_store() && direct_timeline.open_rich() &&
                                 direct_timeline.open_timeline(0, 100, 100, true) &&
                                 message_timeline_bind_rich_store(&direct_timeline.timeline, &direct_timeline.rich) &&
                                 routed_timeline.open_store() && routed_timeline.open_rich() &&
                                 routed_timeline.open_timeline(0, 100, 100, true) &&
                                 message_timeline_bind_rich_store(&routed_timeline.timeline, &routed_timeline.rich);
    u64 ids[8]{};
    const bool applied_direct = timelines_ready && message_timeline_apply_created(&direct_timeline.timeline, direct).ok();
    const bool applied_routed = applied_direct &&
                                message_timeline_apply(&routed_timeline.timeline, routed, payload, {ids, 8}).ok();
    const MessageRecord* direct_record = applied_routed ? message_store_find_record(direct_timeline.store, 700) : nullptr;
    const MessageRecord* routed_record = applied_routed ? message_store_find_record(routed_timeline.store, 700) : nullptr;
    const bool same_output = direct_record && routed_record && direct_record->id == routed_record->id &&
                             direct_record->channel_id == routed_record->channel_id &&
                             direct_record->author_id == routed_record->author_id &&
                             direct_record->timestamp_ms == routed_record->timestamp_ms &&
                             utf8_equal(message_store_content(direct_timeline.store, message_store_find(direct_timeline.store, 700).handle),
                                        message_store_content(routed_timeline.store, message_store_find(routed_timeline.store, 700).handle));
    check(same_output, "gateway typed route and direct decode apply to the same stored message output");
    const ArenaAccount before = arena_account(ArenaTag::messages);
    bool hot_route = true, hot_open = true, hot_apply = true;
    GatewayClientEvent repeated{};
    ConstSlice<u8> repeated_payload{};
    for (u32 i = 0; i < 64 && hot_route; ++i) {
        hot_route = route(wire, &repeated, &repeated_payload);
    }
    static MessageTimelineStorage<8, 4096> plain{};
    GatewayMessageEvent short_message{};
    short_message.id = 900;
    short_message.channel_id = 7;
    short_message.author_id = 41;
    short_message.timestamp_ms = 1'760'000'000'000ull;
    short_message.content = utf8_literal("ok");
    short_message.author_name = utf8_literal("ab");
    short_message.fields = gateway_message_field_id | gateway_message_field_channel_id |
                           gateway_message_field_author_id | gateway_message_field_content |
                           gateway_message_field_timestamp;
    hot_open = plain.open_store() && plain.open_timeline(0, 100, 100, true);
    if (hot_open) {
        for (u32 i = 0; i < 64 && hot_apply; ++i) {
            short_message.id = 900 + i;
            hot_apply = message_timeline_apply_created(&plain.timeline, short_message).ok();
        }
    }
    const ArenaAccount after = arena_account(ArenaTag::messages);
    check(hot_route && hot_open && hot_apply && after.committed == before.committed,
          "gateway short message route and apply commit no message-arena heap pages per message");
}

void run() noexcept {
    typed_route_matches_direct_and_allocates_nothing();
    thread_name_message();
    self_sessions();
}
} // namespace maicord::message_route_limits_test
extern "C" __declspec(noreturn) void WINAPI maicord_message_route_limits_entry() noexcept {
    maicord::message_route_limits_test::run();
    maicord::test_process_exit(maicord::g_failures ? 1 : 0);
}
