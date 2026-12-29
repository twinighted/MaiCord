// The Spotify activity decoders: the account's sharing connection, its access token and the player's track.
#include "maicord/protocol/user/spotify.hpp"
#include "maicord/core/json_scan.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"
#include "../../support/test_check.hpp"

namespace maicord {
namespace {
u32 g_structurals[2048];

bool connections(Utf8View body, char* id, u8* id_bytes) noexcept {
    const auto scan = json_scan_structurals_avx1(body, {g_structurals, 2048});
    *id_bytes = 0;
    return scan.ok() && spotify_sharing_connection_decode(body, {g_structurals, scan.count}, id, id_bytes);
}
bool token(Utf8View body, char* output, u32 capacity, u32* bytes) noexcept {
    const auto scan = json_scan_structurals_avx1(body, {g_structurals, 2048});
    *bytes = 0;
    return scan.ok() && spotify_access_token_decode(body, {g_structurals, scan.count}, output, capacity, bytes);
}
bool playback(Utf8View body, u64 now_ms, SpotifyPlayback* out) noexcept {
    const auto scan = json_scan_structurals_avx1(body, {g_structurals, 2048});
    return scan.ok() && spotify_playback_decode(body, {g_structurals, scan.count}, now_ms, out);
}
bool text_is(const char* data, u8 bytes, Utf8View expected) noexcept {
    return bytes == expected.bytes && bytes_equal(data, expected.data, bytes);
}

void connections_decode() noexcept {
    char id[kSpotifyConnectionIdBytes + 1];
    u8 id_bytes = 99;
    const auto sharing = utf8_literal(
        R"([{"type":"twitch","id":"tw","show_activity":true},)"
        R"({"type":"spotify","id":"hidden_one","show_activity":false},)"
        R"({"type":"spotify","id":"linked-User_42","show_activity":true,"revoked":false,"name":"me"}])");
    check(connections(sharing, id, &id_bytes) && text_is(id, id_bytes, utf8_literal("linked-User_42")),
          "spotify connections: the Spotify connection that shares activity is chosen");
    check(connections(utf8_literal(R"([{"type":"spotify","id":"user","show_activity":true,"revoked":true}])"), id,
                      &id_bytes) &&
              connections(utf8_literal(R"([{"type":"spotify","id":"user"}])"), id, &id_bytes) && !id_bytes,
          "spotify connections: a revoked or non-sharing connection is no connection");
    check(connections(utf8_literal("[]"), id, &id_bytes) && !id_bytes &&
              connections(utf8_literal(R"([{"type":"spotify","id":"bad id","show_activity":true}])"), id,
                          &id_bytes) &&
              !id_bytes &&
              connections(utf8_literal(R"([{"type":"spotify","id":"bad/id","show_activity":true}])"), id,
                          &id_bytes) &&
              !id_bytes &&
              !connections(utf8_literal(R"({"connections":[]})"), id, &id_bytes) &&
              !connections(utf8_literal("["), id, &id_bytes),
          "spotify connections: ids are letters, digits, '_' and '-', and the body must be an array");
}

void token_decode() noexcept {
    char output[kSpotifyAccessTokenBytes];
    u32 bytes = 99;
    check(token(utf8_literal(R"({"access_token":"BQ-abc_123.xyz","expires_in":3600})"), output,
                kSpotifyAccessTokenBytes, &bytes) &&
              bytes == 14 && bytes_equal(output, "BQ-abc_123.xyz", 14),
          "spotify token: access_token is decoded");
    check(token(utf8_literal(R"({"access_token":"a\u002db"})"), output, kSpotifyAccessTokenBytes, &bytes) &&
              bytes == 3 && bytes_equal(output, "a-b", 3),
          "spotify token: JSON escapes decode");
    check(!token(utf8_literal(R"({"access_token":""})"), output, kSpotifyAccessTokenBytes, &bytes) && !bytes &&
              !token(utf8_literal(R"({"access_token":"has space"})"), output, kSpotifyAccessTokenBytes, &bytes) &&
              !token(utf8_literal(R"({"access_token":"valid"})"), output, 4, &bytes) &&
              !token(utf8_literal(R"({"scope":"x"})"), output, kSpotifyAccessTokenBytes, &bytes) &&
              !token(utf8_literal("["), output, kSpotifyAccessTokenBytes, &bytes),
          "spotify token: empty, non-graphic, oversized and missing tokens are refused");
}

void playback_decode() noexcept {
    constexpr u64 now = 1'700'000'060'000ull;
    SpotifyPlayback song{};
    const auto track = utf8_literal(
        R"({"device":{"is_private_session":false,"name":"PC"},"is_playing":true,"progress_ms":60000,)"
        R"("currently_playing_type":"track","item":{"type":"track","is_local":false,)"
        R"("id":"4uLU6hMCjMI75M1A2tKUQC","name":"  Never\t Gonna Give \"You\" Up  ","duration_ms":200000,)"
        R"("artists":[{"name":"Rick Astley"},{"name":"A;B"},{"name":"C"},{"name":"D"},{"name":"E"},{"name":"F"}],)"
        R"("album":{"name":"Whenever You Need Somebody","images":[)"
        R"({"url":"https://mosaic.scdn.co/640/abc"},)"
        R"({"url":"https://i.scdn.co/image/ab67616d0000b273e0b6f4d1a2b3c4d5e6f70819"}]}}})");
    const bool parsed = playback(track, now, &song);
    check(parsed && song.active && song.started_ms == now - 60000 && song.ends_ms == song.started_ms + 200000,
          "spotify playback: a playing track builds the activity with its times");
    check(text_is(song.details, song.details_bytes, utf8_literal("Never Gonna Give \"You\" Up")) &&
              text_is(song.track_id, song.track_id_bytes, utf8_literal("4uLU6hMCjMI75M1A2tKUQC")),
          "spotify playback: the track name is cleaned and the id decoded");
    check(text_is(song.state, song.state_bytes, utf8_literal("Rick Astley; AB; C; D; E")),
          "spotify playback: five artists are joined, ';' dropped and the rest cut");
    check(text_is(song.album, song.album_bytes, utf8_literal("Whenever You Need Somebody")) &&
              text_is(song.image, song.image_bytes,
                      utf8_literal("spotify:ab67616d0000b273e0b6f4d1a2b3c4d5e6f70819")),
          "spotify playback: the album and its i.scdn.co art are decoded");
    const auto local = spotify_local_presence(song);
    check(local.active && local.started_ms == song.started_ms && local.ends_ms == song.ends_ms &&
              local.details_bytes == song.details_bytes && local.track_id_bytes == song.track_id_bytes &&
              bytes_equal(local.image, song.image, song.image_bytes),
          "spotify playback: the local presence carries the decoded playback");
    check(!spotify_local_presence(SpotifyPlayback{}).active,
          "spotify playback: an inactive playback shares nothing");

    char body[4096];
    const auto build = [&](Utf8View prefix, Utf8View item) noexcept {
        u32 at = 0;
        const auto put = [&](Utf8View part) noexcept {
            copy_bytes(body + at, part.data, part.bytes);
            at += part.bytes;
        };
        put(prefix);
        put(item);
        put(utf8_literal("}"));
        return Utf8View{body, at};
    };
    const auto item_ok = utf8_literal(
        R"({"type":"track","is_local":false,"id":"4uLU6hMCjMI75M1A2tKUQC","name":"Song","duration_ms":1000})");
    const auto item_local = utf8_literal(
        R"({"type":"track","is_local":true,"id":"4uLU6hMCjMI75M1A2tKUQC","name":"Song","duration_ms":1000})");
    const auto item_episode = utf8_literal(
        R"({"type":"episode","id":"4uLU6hMCjMI75M1A2tKUQC","name":"Song","duration_ms":1000})");
    const auto item_short_id = utf8_literal(
        R"({"type":"track","id":"4uLU6hMCjMI75M1A2tKUQ","name":"Song","duration_ms":1000})");
    const auto item_other_art = utf8_literal(
        R"({"type":"track","id":"4uLU6hMCjMI75M1A2tKUQC","name":"Song","duration_ms":1000,)"
        R"("album":{"name":"Album","images":[{"url":"https://example.com/art.jpeg"}]}})");
    const auto playing = utf8_literal(
        R"({"is_playing":true,"progress_ms":0,"currently_playing_type":"track","item":)");
    const auto paused = utf8_literal(
        R"({"is_playing":false,"progress_ms":0,"currently_playing_type":"track","item":)");
    const auto private_session = utf8_literal(
        R"({"is_playing":true,"progress_ms":0,"currently_playing_type":"track",)"
        R"("device":{"is_private_session":true},"item":)");
    const auto episode = utf8_literal(
        R"({"is_playing":true,"progress_ms":0,"currently_playing_type":"episode","item":)");
    const auto ended = utf8_literal(
        R"({"is_playing":true,"progress_ms":1000,"currently_playing_type":"track","item":)");
    SpotifyPlayback quiet{};
    check(playback(build(playing, item_ok), now, &quiet) && quiet.active && quiet.started_ms == now &&
              !quiet.state_bytes && !quiet.album_bytes && !quiet.image_bytes,
          "spotify playback: a minimal track without artists or album is active");
    check(playback(build(paused, item_ok), now, &quiet) && !quiet.active &&
              playback(build(private_session, item_ok), now, &quiet) && !quiet.active &&
              playback(build(episode, item_ok), now, &quiet) && !quiet.active &&
              playback(build(playing, item_local), now, &quiet) && !quiet.active &&
              playback(build(playing, item_episode), now, &quiet) && !quiet.active &&
              playback(build(ended, item_ok), now, &quiet) && !quiet.active &&
              playback(build(playing, item_short_id), now, &quiet) && !quiet.active,
          "spotify playback: paused, private, local, podcast, ended and malformed-id tracks share nothing");
    check(playback(build(playing, item_other_art), now, &quiet) && quiet.active && quiet.image_bytes == 0 &&
              text_is(quiet.album, quiet.album_bytes, utf8_literal("Album")),
          "spotify playback: an album art outside i.scdn.co leaves the image empty");
    check(!playback(utf8_literal(R"({"is_playing":true,)"), now, &quiet) && !quiet.active &&
              !playback(utf8_literal("[]"), now, &quiet) && !quiet.active,
          "spotify playback: malformed bodies fail and clear the output");

    char long_item[512];
    u32 long_bytes = 0;
    const auto add = [&](Utf8View part) noexcept {
        copy_bytes(long_item + long_bytes, part.data, part.bytes);
        long_bytes += part.bytes;
    };
    add(utf8_literal(R"({"type":"track","id":"4uLU6hMCjMI75M1A2tKUQC","name":")"));
    for (u32 i = 0; i < 100; ++i) {
        long_item[long_bytes++] = static_cast<char>(0xC3);
        long_item[long_bytes++] = static_cast<char>(0xA9);
    }
    add(utf8_literal(R"(","duration_ms":1000})"));
    check(playback(build(playing, {long_item, long_bytes}), now, &quiet) && quiet.active &&
              quiet.details_bytes == 128 && utf8_validate({quiet.details, quiet.details_bytes}).valid,
          "spotify playback: long names are cut to 128 bytes at a code point boundary");
}

void timestamp_keep() noexcept {
    GatewayLocalSpotify held{};
    held.active = true;
    held.started_ms = 1'700'000'000'000ull;
    held.ends_ms = held.started_ms + 200'000;
    copy_bytes(held.details, "Never Gonna Give You Up", 23);
    held.details_bytes = 23;
    copy_bytes(held.track_id, "4uLU6hMCjMI75M1A2tKUQC", 22);
    held.track_id_bytes = 22;
    GatewayLocalSpotify next = held;
    next.started_ms = held.started_ms + 1200; // poll jitter: the same track started within five seconds
    next.ends_ms = next.started_ms + 200'000;
    check(spotify_keep_timestamps(held, next), "spotify playback: small drift keeps the published timestamps");
    next.started_ms = held.started_ms + 6000;
    next.ends_ms = next.started_ms + 200'000;
    check(!spotify_keep_timestamps(held, next), "spotify playback: a seek past five seconds updates the timestamps");
    next = held;
    next.ends_ms = held.ends_ms + 1;
    check(!spotify_keep_timestamps(held, next), "spotify playback: a changed duration replaces the timestamps");
    next = held;
    next.details[0] = 'X';
    check(!spotify_keep_timestamps(held, next), "spotify playback: another track text replaces the timestamps");
    next = GatewayLocalSpotify{};
    check(!spotify_keep_timestamps(held, next) && !spotify_keep_timestamps(next, held) &&
              !spotify_keep_timestamps(next, next),
          "spotify playback: an inactive playback never keeps timestamps");
}
} // namespace

MAICORD_TEST_ENTRY(maicord_spotify_tests_entry) {
    connections_decode();
    token_decode();
    playback_decode();
    timestamp_keep();
    test_exit(g_failures, "spotify");
}
} // namespace maicord
