#include "maicord/protocol/user/spotify.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/core/json_reader.hpp"
#include "maicord/core/json_scan.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"

namespace maicord {
namespace {

// A day: longer "tracks" are not Spotify tracks the presence can time.
constexpr u64 kSpotifyMaximumTrackMs = 24ull * 60 * 60 * 1000;
constexpr u32 kSpotifyArtistLimit = 5;
constexpr u32 kSpotifyTextScratchBytes = 1024;

bool scan(const Utf8View& body, const Slice<u32>& structurals, JsonIndexedDocument* document) noexcept {
    if (!body.data || !body.bytes || !structurals.data || !structurals.count) return false;
    const auto scanned = json_scan_structurals_avx1(body, structurals);
    if (!scanned.ok()) return false;
    *document = {body, {structurals.data, scanned.count}, 0, nullptr};
    return true;
}

// A JSON string decoded through a bounded scratch buffer, cut to `capacity` bytes. Zero when it is not a string
// or does not fit the scratch.
u32 decode_string(const JsonValue& value, char* output, u32 capacity) noexcept {
    JsonString string{};
    if (!json_value_as_string(value, &string)) return 0;
    char decoded[kSpotifyTextScratchBytes];
    const auto result = json_string_decode_utf8(string, {decoded, sizeof(decoded)});
    if (!result.ok() || !result.bytes) return 0;
    const u32 bytes = minimum(result.bytes, capacity);
    copy_bytes(output, decoded, bytes);
    return bytes;
}

// A display text (track, artist, album): control characters are dropped, leading and trailing spaces trimmed,
// and the text cut to `capacity` bytes at a code point boundary. Zero when not a string or nothing is left.
u32 clean_text(const JsonValue& value, char* output, u32 capacity) noexcept {
    char decoded[kSpotifyTextScratchBytes];
    const u32 decoded_bytes = decode_string(value, decoded, sizeof(decoded));
    if (!decoded_bytes) return 0;
    char clean[kSpotifyTextScratchBytes];
    u32 written = 0, kept = 0;
    bool started = false;
    for (u32 at = 0; at < decoded_bytes;) {
        const auto scalar = utf8_decode_one(decoded + at, decoded_bytes - at);
        if (!scalar.valid || !scalar.width) break;
        const u32 codepoint = scalar.codepoint;
        const bool control = codepoint < 0x20 || codepoint == 0x7f || (codepoint >= 0x80 && codepoint <= 0x9f);
        const bool space = codepoint == ' ';
        if (!control && (started || !space)) {
            copy_bytes(clean + written, decoded + at, scalar.width);
            written += scalar.width;
            if (!space) kept = written;
            started = true;
        }
        at += scalar.width;
    }
    if (!kept) return 0;
    const u32 bytes = utf8_truncated_length({clean, kept}, capacity);
    copy_bytes(output, clean, bytes);
    return bytes;
}

bool alphanumeric(Utf8View text, u32 bytes) noexcept {
    if (text.bytes != bytes) return false;
    for (u32 i = 0; i < bytes; ++i)
        if (!ascii_is_alnum(static_cast<u8>(text.data[i]))) return false;
    return true;
}

// GET /users/@me/connections
struct ConnectionFields {
    bool spotify, sharing, revoked;
    JsonValue id;
};
bool connection_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& c = *static_cast<ConnectionFields*>(opaque);
    if (json_name_is(name, utf8_literal("type"))) {
        char type[16];
        const u32 bytes = decode_string(value, type, sizeof(type));
        c.spotify = bytes == 7 && bytes_equal(type, "spotify", 7);
    } else if (json_name_is(name, utf8_literal("id"))) {
        c.id = value;
    } else if (json_name_is(name, utf8_literal("show_activity"))) {
        c.sharing = json_value_to_bool(value, &c.sharing) && c.sharing;
    } else if (json_name_is(name, utf8_literal("revoked"))) {
        c.revoked = json_value_to_bool(value, &c.revoked) && c.revoked;
    }
    return true;
}
struct ConnectionList {
    const JsonIndexedDocument* document;
    char* id;
    u8* id_bytes;
    bool found;
};
bool connection_item(void* opaque, u32, JsonValue value) noexcept {
    auto& list = *static_cast<ConnectionList*>(opaque);
    if (list.found) return true;
    if (value.kind != JsonValueKind::object) return false;
    ConnectionFields fields{};
    if (!json_visit_indexed_object(*list.document, value, 6, connection_member, &fields).ok()) return false;
    if (!fields.spotify || !fields.sharing || fields.revoked) return true;
    char id[kSpotifyConnectionIdBytes + 1];
    const u32 bytes = decode_string(fields.id, id, sizeof(id));
    if (!bytes || bytes > kSpotifyConnectionIdBytes) return true;
    for (u32 i = 0; i < bytes; ++i) {
        const u8 c = static_cast<u8>(id[i]);
        if (!ascii_is_alnum(c) && c != '_' && c != '-') return true;
    }
    copy_bytes(list.id, id, bytes);
    *list.id_bytes = static_cast<u8>(bytes);
    list.found = true;
    return true;
}

// GET /users/@me/connections/spotify/{id}/access-token
struct TokenField {
    JsonValue token;
};
bool token_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& field = *static_cast<TokenField*>(opaque);
    if (!field.token.source.data && json_name_is(name, utf8_literal("access_token"))) field.token = value;
    return true;
}

// GET /me/player
struct PlayerFields {
    JsonValue is_playing, currently_playing_type, device, item, progress_ms;
};
bool player_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& f = *static_cast<PlayerFields*>(opaque);
    if (!f.is_playing.source.data && json_name_is(name, utf8_literal("is_playing"))) f.is_playing = value;
    else if (!f.currently_playing_type.source.data &&
             json_name_is(name, utf8_literal("currently_playing_type")))
        f.currently_playing_type = value;
    else if (!f.device.source.data && json_name_is(name, utf8_literal("device"))) f.device = value;
    else if (!f.item.source.data && json_name_is(name, utf8_literal("item"))) f.item = value;
    else if (!f.progress_ms.source.data && json_name_is(name, utf8_literal("progress_ms")))
        f.progress_ms = value;
    return true;
}
struct PrivateDevice {
    bool private_session;
};
bool device_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& device = *static_cast<PrivateDevice*>(opaque);
    if (json_name_is(name, utf8_literal("is_private_session")))
        device.private_session = json_value_to_bool(value, &device.private_session) && device.private_session;
    return true;
}
struct ItemFields {
    JsonValue type, is_local, id, name, duration_ms, artists, album;
};
bool item_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& f = *static_cast<ItemFields*>(opaque);
    if (!f.type.source.data && json_name_is(name, utf8_literal("type"))) f.type = value;
    else if (!f.is_local.source.data && json_name_is(name, utf8_literal("is_local"))) f.is_local = value;
    else if (!f.id.source.data && json_name_is(name, utf8_literal("id"))) f.id = value;
    else if (!f.name.source.data && json_name_is(name, utf8_literal("name"))) f.name = value;
    else if (!f.duration_ms.source.data && json_name_is(name, utf8_literal("duration_ms"))) f.duration_ms = value;
    else if (!f.artists.source.data && json_name_is(name, utf8_literal("artists"))) f.artists = value;
    else if (!f.album.source.data && json_name_is(name, utf8_literal("album"))) f.album = value;
    return true;
}
struct ArtistFields {
    JsonValue name;
};
bool artist_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& field = *static_cast<ArtistFields*>(opaque);
    if (!field.name.source.data && json_name_is(name, utf8_literal("name"))) field.name = value;
    return true;
}
struct ArtistList {
    const JsonIndexedDocument* document;
    char* text;
    u32 bytes;
    u32 count;
};
bool artist_item(void* opaque, u32, JsonValue value) noexcept {
    auto& list = *static_cast<ArtistList*>(opaque);
    if (list.count >= kSpotifyArtistLimit) return true;
    if (value.kind != JsonValueKind::object) return false;
    ArtistFields fields{};
    if (!json_visit_indexed_object(*list.document, value, 4, artist_member, &fields).ok()) return false;
    char name[kSpotifyTextBytes];
    const u32 name_bytes = clean_text(fields.name, name, sizeof(name));
    char stripped[kSpotifyTextBytes];
    u32 stripped_bytes = 0;
    for (u32 i = 0; i < name_bytes; ++i)
        if (name[i] != ';') stripped[stripped_bytes++] = name[i];
    if (!stripped_bytes) return true;
    const u32 separator = list.bytes ? 2 : 0;
    if (list.bytes + separator >= kSpotifyTextBytes) {
        list.count = kSpotifyArtistLimit;
        return true;
    }
    // The last artist that fits is cut at a code point boundary; after it no room is left for more.
    const u32 added =
        utf8_truncated_length({stripped, stripped_bytes}, kSpotifyTextBytes - list.bytes - separator);
    if (!added) {
        list.count = kSpotifyArtistLimit;
        return true;
    }
    if (separator) {
        list.text[list.bytes++] = ';';
        list.text[list.bytes++] = ' ';
    }
    copy_bytes(list.text + list.bytes, stripped, added);
    list.bytes += added;
    ++list.count;
    if (added < stripped_bytes) list.count = kSpotifyArtistLimit;
    return true;
}
struct ImageFields {
    JsonValue url;
};
bool image_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& field = *static_cast<ImageFields*>(opaque);
    if (!field.url.source.data && json_name_is(name, utf8_literal("url"))) field.url = value;
    return true;
}
struct ImageList {
    const JsonIndexedDocument* document;
    char* key;
    u8* key_bytes;
    u32 count;
};
bool image_item(void* opaque, u32, JsonValue value) noexcept {
    auto& list = *static_cast<ImageList*>(opaque);
    if (*list.key_bytes || list.count >= 10) return true;
    ++list.count;
    if (value.kind != JsonValueKind::object) return true;
    ImageFields fields{};
    if (!json_visit_indexed_object(*list.document, value, 4, image_member, &fields).ok()) return false;
    char url[512];
    const u32 url_bytes = decode_string(fields.url, url, sizeof(url));
    static constexpr char kPrefix[] = "https://i.scdn.co/image/";
    constexpr u32 prefix_bytes = sizeof(kPrefix) - 1;
    constexpr u32 art_id_bytes = 40;
    if (url_bytes < prefix_bytes + art_id_bytes || !bytes_equal(url, kPrefix, prefix_bytes)) return true;
    for (u32 i = 0; i < art_id_bytes; ++i)
        if (!ascii_is_alnum(static_cast<u8>(url[prefix_bytes + i]))) return true;
    copy_bytes(list.key, "spotify:", 8);
    copy_bytes(list.key + 8, url + prefix_bytes, art_id_bytes);
    *list.key_bytes = kSpotifyImageKeyBytes;
    return true;
}
struct AlbumFields {
    JsonValue name, images;
};
bool album_member(void* opaque, JsonString name, JsonValue value) noexcept {
    auto& f = *static_cast<AlbumFields*>(opaque);
    if (!f.name.source.data && json_name_is(name, utf8_literal("name"))) f.name = value;
    else if (!f.images.source.data && json_name_is(name, utf8_literal("images"))) f.images = value;
    return true;
}

} // namespace

bool spotify_sharing_connection_decode(Utf8View body, Slice<u32> structurals, char* id, u8* id_bytes) noexcept {
    if (!id || !id_bytes) return false;
    *id_bytes = 0;
    JsonIndexedDocument document{};
    if (!scan(body, structurals, &document)) return false;
    ConnectionList list{&document, id, id_bytes, false};
    return json_visit_root_array(body, document.structurals, 8, connection_item, &list).ok();
}

bool spotify_access_token_decode(Utf8View body, Slice<u32> structurals, char* token, u32 capacity,
                                 u32* token_bytes) noexcept {
    if (!token || !capacity || !token_bytes) return false;
    *token_bytes = 0;
    JsonIndexedDocument document{};
    if (!scan(body, structurals, &document)) return false;
    TokenField field{};
    if (!json_visit_root_object(body, document.structurals, 8, token_member, &field).ok()) return false;
    JsonString string{};
    if (!json_value_as_string(field.token, &string)) return false;
    const auto decoded = json_string_decode_utf8(string, {token, capacity});
    if (!decoded.ok() || !decoded.bytes || decoded.bytes > kSpotifyAccessTokenBytes) return false;
    for (u32 i = 0; i < decoded.bytes; ++i) {
        const u8 c = static_cast<u8>(token[i]);
        if (c < '!' || c > '~') return false;
    }
    *token_bytes = decoded.bytes;
    return true;
}

bool spotify_playback_decode(Utf8View body, Slice<u32> structurals, u64 now_ms, SpotifyPlayback* out) noexcept {
    if (!out) return false;
    *out = SpotifyPlayback{};
    JsonIndexedDocument document{};
    if (!scan(body, structurals, &document)) return false;
    PlayerFields player{};
    if (!json_visit_root_object(body, document.structurals, 8, player_member, &player).ok()) return false;
    bool playing = false;
    if (!json_value_to_bool(player.is_playing, &playing) || !playing) return true;
    char playing_type[16];
    const u32 playing_type_bytes = decode_string(player.currently_playing_type, playing_type, sizeof(playing_type));
    if (playing_type_bytes != 5 || !bytes_equal(playing_type, "track", 5)) return true;
    if (player.device.kind == JsonValueKind::object) {
        PrivateDevice device{};
        if (!json_visit_indexed_object(document, player.device, 6, device_member, &device).ok()) return false;
        if (device.private_session) return true;
    }
    if (player.item.kind != JsonValueKind::object) return true;
    ItemFields item{};
    if (!json_visit_indexed_object(document, player.item, 8, item_member, &item).ok()) return false;
    char item_type[16];
    const u32 item_type_bytes = decode_string(item.type, item_type, sizeof(item_type));
    if (item_type_bytes != 5 || !bytes_equal(item_type, "track", 5)) return true;
    bool local = false;
    if (json_value_to_bool(item.is_local, &local) && local) return true;
    char id[kSpotifyTrackIdBytes + 1];
    const u32 id_bytes = decode_string(item.id, id, sizeof(id));
    if (!alphanumeric({id, id_bytes}, kSpotifyTrackIdBytes)) return true;
    const u32 details_bytes = clean_text(item.name, out->details, sizeof(out->details));
    if (!details_bytes) return true;
    u64 duration_ms = 0, progress_ms = 0;
    if (!json_value_to_u64(item.duration_ms, &duration_ms) || !duration_ms ||
        duration_ms > kSpotifyMaximumTrackMs)
        return true;
    if (!json_value_to_u64(player.progress_ms, &progress_ms)) progress_ms = 0;
    if (progress_ms >= duration_ms) return true;
    u32 state_bytes = 0;
    if (item.artists.kind == JsonValueKind::array) {
        ArtistList artists{&document, out->state, state_bytes, 0};
        if (!json_visit_indexed_array(document, item.artists, 8, artist_item, &artists).ok()) return false;
        state_bytes = artists.bytes;
    }
    u32 album_bytes = 0;
    if (item.album.kind == JsonValueKind::object) {
        AlbumFields album{};
        if (!json_visit_indexed_object(document, item.album, 8, album_member, &album).ok()) return false;
        album_bytes = clean_text(album.name, out->album, sizeof(out->album));
        if (album.images.kind == JsonValueKind::array) {
            ImageList images{&document, out->image, &out->image_bytes, 0};
            if (!json_visit_indexed_array(document, album.images, 8, image_item, &images).ok()) return false;
        }
    }
    const u64 started = now_ms > progress_ms ? now_ms - progress_ms : 1;
    if (started > ~0ull - duration_ms) return true;
    copy_bytes(out->track_id, id, kSpotifyTrackIdBytes);
    out->track_id_bytes = kSpotifyTrackIdBytes;
    out->details_bytes = static_cast<u8>(details_bytes);
    out->state_bytes = static_cast<u8>(state_bytes);
    out->album_bytes = static_cast<u8>(album_bytes);
    out->started_ms = started;
    out->ends_ms = started + duration_ms;
    out->active = true;
    return true;
}

GatewayLocalSpotify spotify_local_presence(const SpotifyPlayback& playback) noexcept {
    GatewayLocalSpotify local{};
    if (!playback.active) return local;
    local.active = true;
    local.started_ms = playback.started_ms;
    local.ends_ms = playback.ends_ms;
    local.details_bytes = playback.details_bytes;
    local.state_bytes = playback.state_bytes;
    local.album_bytes = playback.album_bytes;
    local.image_bytes = playback.image_bytes;
    local.track_id_bytes = playback.track_id_bytes;
    copy_bytes(local.details, playback.details, playback.details_bytes);
    copy_bytes(local.state, playback.state, playback.state_bytes);
    copy_bytes(local.album, playback.album, playback.album_bytes);
    copy_bytes(local.image, playback.image, playback.image_bytes);
    copy_bytes(local.track_id, playback.track_id, playback.track_id_bytes);
    return local;
}

bool spotify_keep_timestamps(const GatewayLocalSpotify& held, const GatewayLocalSpotify& candidate) noexcept {
    if (!held.active || !candidate.active || held.ends_ms <= held.started_ms ||
        candidate.ends_ms <= candidate.started_ms)
        return false;
    return candidate.ends_ms - candidate.started_ms == held.ends_ms - held.started_ms &&
           candidate.details_bytes == held.details_bytes &&
           bytes_equal(candidate.details, held.details, held.details_bytes) &&
           candidate.state_bytes == held.state_bytes && bytes_equal(candidate.state, held.state, held.state_bytes) &&
           candidate.album_bytes == held.album_bytes && bytes_equal(candidate.album, held.album, held.album_bytes) &&
           candidate.image_bytes == held.image_bytes && bytes_equal(candidate.image, held.image, held.image_bytes) &&
           candidate.track_id_bytes == held.track_id_bytes &&
           bytes_equal(candidate.track_id, held.track_id, held.track_id_bytes) &&
           candidate.started_ms + 5000 >= held.started_ms && held.started_ms + 5000 >= candidate.started_ms;
}

} // namespace maicord
