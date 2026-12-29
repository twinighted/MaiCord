// The presence bytes the client sends: opcode 3 bodies, the "Share my activity" settings protobuf, the message-request
// and DM safety-warning REST requests; the media proxy path a received activity may not build; and the activity scopes
// (a server that hides an activity once erased the friend presence's, and the profile card went missing).
#include "../../support/model_store_fixtures.hpp"
#include "maicord/app/account/game_status.hpp"
#include "maicord/app/chat/private_channel_actions.hpp"
#include "maicord/core/json_scan.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/model/user/activity.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/protocol/gateway/presence.hpp"
#include "maicord/protocol/user/self_status_settings.hpp"
#include "maicord/ui/widgets/presence.hpp"
#include "../../support/test_check.hpp"
#include "maicord/core/win32_kernel.hpp"

namespace maicord::presence_wave_test {
bool same_bytes(const u8* data, u32 bytes, Utf8View expected) noexcept {
    return utf8_equal({reinterpret_cast<const char*>(data), bytes}, expected);
}
u32 scratch[16384];

bool decode(Utf8View presence, UserActivitySet* set, bool* has) noexcept {
    const auto scan = json_scan_structurals_avx1(presence, {scratch, 16384});
    UserAppearance appearance{};
    appearance.user_id = 42;
    bool rich = false;
    const bool read = scan.ok() &&
                      activity_decode({presence, {scratch, scan.count}}, {presence, 0, JsonValueKind::object},
                                      &appearance, set, &rich) &&
                      rich;
    *has = (appearance.fields & appearance_activity) != 0;
    return read;
}
Utf8View text(const UserActivity& a, UserActivityField f) noexcept { return user_activity_text(a, f); }

// A received activity names its art: an mp: path that climbs out of the media proxy builds no URL. Seconds timestamps
// normalize, malformed rows are ignored, and long names are cut at a code point instead of failing the presence.
void unsafe_assets() noexcept {
    UserActivitySet set{};
    bool has = false;
    char url[384];
    MediaAttachmentFormat format{};
    char big[1200];
    u32 at = 0;
    const auto put = [&](Utf8View v) noexcept {
        copy_bytes(big + at, v.data, v.bytes);
        at += v.bytes;
    };
    put(utf8_literal(R"({"activities":[7,{"type":3,"name":")"));
    for (u32 i = 0; i < 100; ++i) put(utf8_literal("\xC3\xA9"));
    put(utf8_literal(R"(","timestamps":{"start":1700000000}},{"type":9,"name":"bad"},{"type":5,"name":"x","assets":{"large_image":"mp:../evil"}}]})"));
    check(decode({big, at}, &set, &has) && has && set.count == 2 && set.items[0].type == UserActivityType::watching &&
              text(set.items[0], UserActivityField::name).bytes == 128 &&
              utf8_validate(text(set.items[0], UserActivityField::name)).valid &&
              set.items[0].start_ms == 1700000000000ull &&
              !user_activity_image_url(set.items[1], true, {url, sizeof(url)}, &format),
          "activities: truncation, second timestamps, unknown types and unsafe proxy paths");
}

// The store keeps one activity set per user while presences arrive per scope
// (friends without a guild, each shared server with one). A server that hides
// the activity must not erase the friend presence's (the missing profile card).
void scopes() noexcept {
    UserActivitySet song{}, none{};
    bool has = false;
    decode(utf8_literal(R"({"activities":[{"type":2,"name":"Spotify","details":"Song","state":"Band",)"
                        R"("party":{"id":"spotify:9"}}]})"),
           &song, &has);
    none.user_id = 42;
    UserActivityStore store{};
    check(song.count == 1 && user_activity_apply_set(&store, song, 0, false) &&
              user_activity_apply_set(&store, none, 7, false) && user_activity_count(store, 42) == 1,
          "scopes: an empty server presence keeps the friend presence's activities");
    check(user_activity_apply_set(&store, none, 0, false) && !user_activity_count(store, 42),
          "scopes: the friend presence clears its own activities");
    const u32 before = store.revision;
    check(user_activity_apply_set(&store, song, 7, false) && user_activity_apply_set(&store, none, 8, false) &&
              user_activity_count(store, 42) == 1 && store.revision == before + 1 &&
              user_activity_apply_set(&store, none, 7, false) && !user_activity_count(store, 42),
          "scopes: a server's set is cleared by that server, not another");
    check(user_activity_apply_set(&store, song, 0, false) && user_activity_apply_set(&store, none, 7, true) &&
              !user_activity_count(store, 42),
          "scopes: going offline anywhere clears the activities");
    UserActivityType type{};
    check(user_activity_apply_set(&store, song, 0, false) && user_activity_first_type(store, 42, &type) &&
              type == UserActivityType::listening && !user_activity_first_type(store, 43, &type),
          "scopes: the first activity's type reads without decoding");
    user_activity_release(&store);

    // At the cap, server-scoped records go before older friend records.
    UserActivitySet churn = song;
    bool filled = true;
    churn.user_id = 1;
    filled = user_activity_apply_set(&store, churn, 0, false);
    for (u64 user = 2; filled && user <= kUserCacheMaximumUsers + 1; ++user) {
        churn.user_id = user;
        filled = user_activity_apply_set(&store, churn, 5, false);
    }
    check(filled && store.count == kUserCacheMaximumUsers && user_activity_count(store, 1) == 1 &&
              !user_activity_count(store, 2) && user_activity_count(store, kUserCacheMaximumUsers + 1) == 1,
          "scopes: eviction keeps friends and drops the oldest server record");
    user_activity_release(&store);
}

void opcode3() noexcept {
    u8 out[1024];
    const GatewayCustomStatusActivity custom{utf8_literal("Away"), {}, 0, 0};
    const GatewayGameActivity game{utf8_literal("Mossrun"), 500000000000000001ull, 1700000000000ull};
    auto w = gateway_write_presence_update({1234, GatewayUserStatus::idle, true, true}, &custom, &game, {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"idle","since":1234,"activities":[{"name":"Custom Status","type":4,"state":"Away"},{"name":"Mossrun","type":0,"application_id":"500000000000000001","timestamps":{"start":1700000000000}}],"afk":true}})")),
          "op 3: automatic idle with custom status and a shared game");
    const GatewayGameActivity bare{utf8_literal("Terraria"), 0, 0};
    w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &bare, {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Terraria","type":0}],"afk":false}})")),
          "op 3: a game without application or start");
    const GatewayGameActivity rich{utf8_literal("Lo-fi \"beats\""), 0, 1700000000000ull, 1700000300000ull,
                                   utf8_literal("Track 3"), utf8_literal("Album"), 2};
    w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, &custom, &rich, {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Custom Status","type":4,"state":"Away"},{"name":"Lo-fi \"beats\"","type":2,"details":"Track 3","state":"Album","timestamps":{"start":1700000000000,"end":1700000300000}}],"afk":false}})")),
          "op 3: a plugin's listening activity with details, state and both timestamps");
    const GatewayGameActivity ending{utf8_literal("Match"), 7, 0, 99, {}, {}, 5};
    const GatewayGameActivity streaming{utf8_literal("Stream"), 0, 0, 0, {}, {}, 1};
    w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &ending, {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Match","type":5,"application_id":"7","timestamps":{"end":99}}],"afk":false}})")) &&
              !gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &streaming,
                                             {out, 1024}).ok(),
          "op 3: competing with only an end timestamp; streaming and custom types are refused");
    const GatewayGameActivity empty{{}, 0, 0};
    check(!gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &empty, {out, 1024})
               .ok() &&
              !gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &bare, {out, 40})
                   .ok(),
          "op 3: empty game names and small buffers are rejected");
    // The linked Spotify playback: its own activity after the custom status and the shared game.
    const GatewaySpotifyActivity spotify{utf8_literal("Never Gonna Give \"You\" Up"), utf8_literal("Rick Astley"),
                                        utf8_literal("Whenever You Need Somebody"),
                                        utf8_literal("spotify:ab67616d0000b273e0b6f4d1a2b3c4d5e6f70819"),
                                        utf8_literal("4uLU6hMCjMI75M1A2tKUQC"), 42, 1700000000000ull, 1700000200000ull};
    w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, &custom, nullptr, &spotify,
                                      {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Custom Status","type":4,"state":"Away"},{"name":"Spotify","type":2,"details":"Never Gonna Give \"You\" Up","state":"Rick Astley","sync_id":"4uLU6hMCjMI75M1A2tKUQC","timestamps":{"start":1700000000000,"end":1700000200000},"assets":{"large_image":"spotify:ab67616d0000b273e0b6f4d1a2b3c4d5e6f70819","large_text":"Whenever You Need Somebody"},"party":{"id":"spotify:42"},"flags":48}],"afk":false}})")),
          "op 3: Spotify activity after the custom status with sync id, art, album, party and flags");
    const GatewaySpotifyActivity bare_song{utf8_literal("Song"), {}, {}, {}, utf8_literal("4uLU6hMCjMI75M1A2tKUQC"),
                                           42, 1, 2};
    w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &bare, &bare_song,
                                      {out, 1024});
    check(w.ok() && same_bytes(out, w.bytes,
                               utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Terraria","type":0},{"name":"Spotify","type":2,"details":"Song","sync_id":"4uLU6hMCjMI75M1A2tKUQC","timestamps":{"start":1,"end":2},"party":{"id":"spotify:42"},"flags":48}],"afk":false}})")),
          "op 3: a bare Spotify activity omits state and assets and follows the shared game");
    const GatewaySpotifyActivity bad_image{utf8_literal("Song"), {}, {}, utf8_literal("spotify:short"),
                                           utf8_literal("4uLU6hMCjMI75M1A2tKUQC"), 42, 1, 2};
    const GatewaySpotifyActivity bad_id{utf8_literal("Song"), {}, {}, {}, utf8_literal("short"), 42, 1, 2};
    const GatewaySpotifyActivity bad_times{utf8_literal("Song"), {}, {}, {},
                                           utf8_literal("4uLU6hMCjMI75M1A2tKUQC"), 42, 2, 2};
    const GatewaySpotifyActivity no_details{{}, {}, {}, {}, utf8_literal("4uLU6hMCjMI75M1A2tKUQC"), 42, 1, 2};
    const GatewayPresenceUpdate plain{0, GatewayUserStatus::online, false, false};
    check(!gateway_write_presence_update(plain, nullptr, nullptr, &bad_image, {out, 1024}).ok() &&
              !gateway_write_presence_update(plain, nullptr, nullptr, &bad_id, {out, 1024}).ok() &&
              !gateway_write_presence_update(plain, nullptr, nullptr, &bad_times, {out, 1024}).ok() &&
              !gateway_write_presence_update(plain, nullptr, nullptr, &no_details, {out, 1024}).ok(),
          "op 3: malformed Spotify activities are refused");
    GatewayLocalSpotify song_a{}, song_b{};
    check(gateway_local_spotify_valid(song_b) && gateway_local_spotify_equal(song_a, song_b) && !song_a.active,
          "op 3: an inactive local Spotify presence is valid and equal");
    song_a.active = true;
    song_a.started_ms = 10;
    song_a.ends_ms = 20;
    copy_bytes(song_a.details, "Song", 4);
    song_a.details_bytes = 4;
    copy_bytes(song_a.track_id, "4uLU6hMCjMI75M1A2tKUQC", 22);
    song_a.track_id_bytes = 22;
    song_b = song_a;
    check(gateway_local_spotify_valid(song_a) && gateway_local_spotify_equal(song_a, song_b) &&
              (song_b.ends_ms = 21, !gateway_local_spotify_equal(song_a, song_b)) &&
              (song_b = song_a, song_b.track_id[0] = '!', !gateway_local_spotify_valid(song_b)) &&
              (song_b = song_a, song_b.image_bytes = 10, !gateway_local_spotify_valid(song_b)),
          "op 3: local Spotify presence validation and change detection");
    GatewayLocalPresence a{}, b{};
    a.game = b.game = true;
    copy_bytes(a.game_name, "Mossrun", 7);
    copy_bytes(b.game_name, "Mossrun", 7);
    a.game_name_bytes = b.game_name_bytes = 7;
    b.game_started_ms = 9;
    GatewayLocalPresence invalid{};
    invalid.idle = true;
    check(gateway_local_presence_valid(a) && !gateway_local_presence_valid(invalid) &&
              !gateway_local_presence_equal(a, b) && (b.game_started_ms = 0, gateway_local_presence_equal(a, b)),
          "op 3: local presence validation and change detection");
    copy_bytes(b.game_state, "Lobby", 5);
    b.game_state_bytes = 5;
    const bool state_differs = !gateway_local_presence_equal(a, b);
    b.game_type = 1;
    const bool streaming_refused = !gateway_local_presence_valid(b);
    b.game_type = 3;
    b.game_started_ms = 10;
    b.game_ends_ms = 5;
    check(state_differs && streaming_refused && !gateway_local_presence_valid(b) &&
              (b.game_ends_ms = 20, gateway_local_presence_valid(b)),
          "op 3: rich activity fields take part in validation and change detection");

    // StatusSettings.show_current_game: absent is shared; the rewritten group keeps its siblings.
    const u8 group[] = {0x0a, 0x08, 0x0a, 0x06, 'o', 'n', 'l', 'i', 'n', 'e'};
    bool share = false;
    u8 written[64];
    check(self_status_settings_read_show_game({group, sizeof(group)}, &share) && share,
          "share: an absent show_current_game reads as shared");
    const auto patch = self_status_settings_write_show_game({group, sizeof(group)}, false, {written, sizeof(written)});
    const u8 expected[] = {0x0a, 0x08, 0x0a, 0x06, 'o', 'n', 'l', 'i', 'n', 'e', 0x1a, 0x00};
    bool shared_after = true;
    check(patch.ok() && patch.bytes == sizeof(expected) && bytes_equal(written, expected, sizeof(expected)) &&
              self_status_settings_read_show_game({written, patch.bytes}, &shared_after) && !shared_after,
          "share: turning sharing off writes an empty BoolValue and keeps the status");
    const u8 off[] = {0x1a, 0x00, 0x0a, 0x08, 0x0a, 0x06, 'o', 'n', 'l', 'i', 'n', 'e'};
    const auto on = self_status_settings_write_show_game({off, sizeof(off)}, true, {written, sizeof(written)});
    check(on.ok() && self_status_settings_read_show_game({written, on.bytes}, &share) && share,
          "share: turning sharing on replaces the old value");
}

void requests() noexcept {
    // Request bodies, targets and routes.
    u8 target[kPrivateChannelActionTargetBytes], body[kPrivateChannelActionBodyBytes];
    PrivateChannelActionRequest r{};
    r.kind = PrivateChannelActionKind::accept_request;
    r.channel_id = 50;
    auto w = private_channel_action_write(r, {target, sizeof(target)}, {body, sizeof(body)});
    check(w.ok && same_bytes(target, w.target_bytes, utf8_literal("/api/v9/channels/50/recipients/@me")) &&
              same_bytes(body, w.body_bytes, utf8_literal(R"({"consent_status":2})")) &&
              private_channel_action_route(r).method == RestMethod::put,
          "requests: accept is PUT recipients/@me with consent_status 2");
    r.kind = PrivateChannelActionKind::ignore_request;
    w = private_channel_action_write(r, {target, sizeof(target)}, {body, sizeof(body)});
    check(w.ok && !w.body_bytes && same_bytes(target, w.target_bytes, utf8_literal("/api/v9/channels/50/recipients/@me")) &&
              private_channel_action_route(r).method == RestMethod::delete_method,
          "requests: ignore is DELETE recipients/@me");
    r = {};
    r.kind = PrivateChannelActionKind::acknowledge_safety;
    r.channel_id = 50;
    r.recipients[0] = 900;
    r.recipient_count = 1;
    w = private_channel_action_write(r, {target, sizeof(target)}, {body, sizeof(body)});
    check(w.ok && same_bytes(target, w.target_bytes, utf8_literal("/api/v9/channels/50/safety-warnings/ack")) &&
              same_bytes(body, w.body_bytes, utf8_literal(R"({"warning_ids":["900"]})")) &&
              private_channel_action_route(r).method == RestMethod::post,
          "safety: dismiss posts the warning ids to safety-warnings/ack");
}
// Device indicators: which platforms count as active, and where the right-aligned glyphs sit in a member row.
void device_indicators() noexcept {
    auto status = [] (u8 desktop, u8 mobile, u8 web, u8 embedded) noexcept {
        return static_cast<u8>(desktop | (mobile << 2) | (web << 4) | (embedded << 6));
    };
    const u8 all = ui_presence_device_mask(status(1, 1, 1, 1));
    check(all == (kUiDeviceDesktop | kUiDeviceMobile | kUiDeviceWeb) &&
              ui_presence_device_mask(status(0, 0, 0, 1)) == 0 &&
              ui_presence_device_mask(status(0, 2, 0, 0)) == kUiDeviceMobile &&
              ui_presence_device_mask(status(1, 0, 3, 0)) == (kUiDeviceDesktop | kUiDeviceWeb) &&
              !ui_presence_mobile(UiPresence::online, status(1, 1, 0, 0)) &&
              ui_presence_mobile(UiPresence::online, status(0, 1, 0, 0)),
          "devices: desktop, mobile and web are reported; embedded consoles and offline platforms are not");
    const UiRect row{10, 20, 310, 52};
    const auto g = ui_device_indicator_geometry(row, all);
    check(g.count == 3 && g.web.right == 302.0f && g.mobile.right == 287.0f && g.desktop.right == 272.0f &&
              g.desktop.top == 30.0f && g.web.bottom == 42.0f &&
              ui_device_indicator_geometry(row, 0).count == 0 &&
              ui_device_indicator_geometry({0, 0, 8, 20}, all).count == 0,
          "devices: glyphs are 12 DIP, 3 DIP apart, 8 DIP from the row's right edge and centred vertically");
}
// Settings > Game status: the ten games, their Discord application ids and the presence activity they publish.
void game_status() noexcept {
    constexpr u64 ids[kGameStatusCount]{700136079562375258ull, 1158877933042143272ull, 363445589247131668ull,
                                        356942674672091136ull, 1402418491272986635ull, 1402418703554842694ull,
                                        542075586886107149ull, 1402418714716143646ull, 356875221078245376ull,
                                        1124351901702570034ull};
    bool table = true;
    for (u32 i = 0; i < kGameStatusCount; ++i) {
        const GameStatusGame game = game_status_game(i);
        table = table && game.application_id == ids[i] && game.name.bytes &&
                game.name.bytes <= kGatewayLocalGameNameBytes;
        for (u32 j = i + 1; j < kGameStatusCount; ++j) table = table && game.application_id != ids[j];
    }
    check(table && !game_status_game(kGameStatusCount).application_id && !game_status_game(kGameStatusCount).name.bytes &&
              !game_status_active(false, 0) && game_status_active(true, kGameStatusCount - 1) &&
              !game_status_active(true, kGameStatusCount),
          "game status: ten unique games with Discord's application ids; out-of-range picks show nothing");
    // Minecraft (pick 4) goes out as the account's playing activity, like a detected game's.
    const GameStatusGame pick = game_status_game(4);
    GatewayLocalPresence local{};
    local.game = true;
    local.game_application_id = pick.application_id;
    local.game_started_ms = 1700000000000ull;
    copy_bytes(local.game_name, pick.name.data, pick.name.bytes);
    local.game_name_bytes = static_cast<u8>(pick.name.bytes);
    const GatewayGameActivity played{{local.game_name, local.game_name_bytes}, local.game_application_id,
                                     local.game_started_ms};
    u8 out[512];
    const auto w = gateway_write_presence_update({0, GatewayUserStatus::online, false, false}, nullptr, &played, {out, 512});
    check(gateway_local_presence_valid(local) && w.ok() &&
              same_bytes(out, w.bytes,
                         utf8_literal(R"({"op":3,"d":{"status":"online","since":0,"activities":[{"name":"Minecraft","type":0,"application_id":"1402418491272986635","timestamps":{"start":1700000000000}}],"afk":false}})")),
          "game status: the picked game's name, application id and start go out as the playing activity");
}
} // namespace maicord::presence_wave_test

extern "C" __declspec(noreturn) void WINAPI maicord_presence_wave_entry() noexcept {
    using namespace maicord::presence_wave_test;
    unsafe_assets();
    scopes();
    opcode3();
    game_status();
    requests();
    device_indicators();
    maicord::test_process_exit(maicord::g_failures ? 1 : 0);
}
