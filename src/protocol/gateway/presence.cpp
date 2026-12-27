#include "maicord/protocol/gateway/presence.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/protocol/encoding/writer.hpp"

namespace maicord {
namespace {
bool custom_present(const GatewayCustomStatusActivity* custom) noexcept {
    return custom && (custom->text.bytes || custom->emoji_name.bytes || custom->emoji_id);
}
bool write_custom(ProtocolWriter* w, const GatewayCustomStatusActivity& custom) noexcept {
    bool ok = protocol_write(w, "{\"name\":\"Custom Status\",\"type\":4");
    if (custom.text.bytes) ok = ok && protocol_write(w, ",\"state\":", json_text(custom.text));
    if (custom.expires_at_ms)
        ok = ok && protocol_write(w, ",\"timestamps\":{\"end\":", custom.expires_at_ms, '}');
    if (custom.emoji_name.bytes || custom.emoji_id) {
        ok = ok && protocol_write(w, ",\"emoji\":{\"id\":", or_null(custom.emoji_id != 0, snowflake_text(custom.emoji_id)));
        ok = ok && protocol_write(w, ",\"name\":", json_text(custom.emoji_name), ",\"animated\":false}");
    }
    return ok && protocol_write(w, '}');
}
bool game_type_valid(u8 type) noexcept { return type == 0 || type == 2 || type == 3 || type == 5; }
bool write_game(ProtocolWriter* w, const GatewayGameActivity& game) noexcept {
    bool ok = protocol_write(w, "{\"name\":", json_text(game.name), ",\"type\":", game.type);
    if (game.application_id)
        ok = ok && protocol_write(w, ",\"application_id\":", snowflake_text(game.application_id));
    if (game.details.bytes) ok = ok && protocol_write(w, ",\"details\":", json_text(game.details));
    if (game.state.bytes) ok = ok && protocol_write(w, ",\"state\":", json_text(game.state));
    if (game.started_ms || game.ends_ms) {
        ok = ok && protocol_write(w, ",\"timestamps\":{");
        if (game.started_ms) ok = ok && protocol_write(w, "\"start\":", game.started_ms);
        if (game.ends_ms)
            ok = ok && (!game.started_ms || protocol_write(w, ',')) && protocol_write(w, "\"end\":", game.ends_ms);
        ok = ok && protocol_write(w, '}');
    }
    return ok && protocol_write(w, '}');
}
bool spotify_id_valid(Utf8View id, u32 bytes, bool alphanumeric_only) noexcept {
    if (id.bytes != bytes) return false;
    for (u32 i = 0; i < bytes; ++i) {
        const char c = id.data[i];
        if (!(ascii_is_alnum(static_cast<u8>(c)) || (!alphanumeric_only && (c == '_' || c == '-')))) return false;
    }
    return true;
}
bool spotify_valid(const GatewaySpotifyActivity* spotify) noexcept {
    if (!spotify) return false;
    const Utf8View image = spotify->image;
    return spotify->details.bytes && spotify->details.bytes <= kGatewayLocalSpotifyTextBytes &&
           utf8_validate(spotify->details).valid && spotify->state.bytes <= kGatewayLocalSpotifyTextBytes &&
           utf8_validate(spotify->state).valid && spotify->album.bytes <= kGatewayLocalSpotifyTextBytes &&
           utf8_validate(spotify->album).valid && spotify_id_valid(spotify->track_id, 22, true) && spotify->user_id &&
           spotify->started_ms && spotify->ends_ms > spotify->started_ms &&
           (!image.bytes ||
            (image.bytes == kGatewayLocalSpotifyImageBytes &&
             utf8_equal({image.data, 8}, utf8_literal("spotify:")) &&
             spotify_id_valid({image.data + 8, image.bytes - 8}, image.bytes - 8, true)));
}
bool write_spotify(ProtocolWriter* w, const GatewaySpotifyActivity& spotify) noexcept {
    bool ok = protocol_write(w, "{\"name\":\"Spotify\",\"type\":2,\"details\":", json_text(spotify.details));
    if (spotify.state.bytes) ok = ok && protocol_write(w, ",\"state\":", json_text(spotify.state));
    ok = ok && protocol_write(w, ",\"sync_id\":", json_text(spotify.track_id));
    ok = ok && protocol_write(w, ",\"timestamps\":{\"start\":", spotify.started_ms, ",\"end\":", spotify.ends_ms, '}');
    if (spotify.image.bytes || spotify.album.bytes) {
        ok = ok && protocol_write(w, ",\"assets\":{");
        bool comma = false;
        if (spotify.image.bytes) {
            ok = ok && protocol_write(w, "\"large_image\":", json_text(spotify.image));
            comma = true;
        }
        if (spotify.album.bytes)
            ok = ok && (comma ? protocol_write(w, ',') : true) && protocol_write(w, "\"large_text\":", json_text(spotify.album));
        ok = ok && protocol_write(w, '}');
    }
    ok = ok && protocol_write(w, ",\"party\":{\"id\":\"spotify:", spotify.user_id, "\"},\"flags\":48}");
    return ok;
}
} // namespace

GatewayCommandWriteResult gateway_write_presence_update(const GatewayPresenceUpdate& presence,
                                                        const GatewayCustomStatusActivity* custom,
                                                        const GatewayGameActivity* game,
                                                        Slice<u8> output) noexcept {
    return gateway_write_presence_update(presence, custom, game, nullptr, output);
}

GatewayCommandWriteResult gateway_write_presence_update(const GatewayPresenceUpdate& presence,
                                                        const GatewayCustomStatusActivity* custom,
                                                        const GatewayGameActivity* game,
                                                        const GatewaySpotifyActivity* spotify,
                                                        Slice<u8> output) noexcept {
    const Utf8View status = gateway_user_status_name(presence.status);
    // The status is one of the enumerators and since rides only with idle (client_outputs.cpp builds both).
    if ((game && (!game->name.bytes || !utf8_validate(game->name).valid || !game_type_valid(game->type) ||
                  !utf8_validate(game->details).valid || !utf8_validate(game->state).valid)) ||
        (spotify && !spotify_valid(spotify)))
        return {0, GatewayCommandError::invalid_input};
    // The desktop client's order; since is 0 unless idle.
    ProtocolWriter w{output, 0};
    bool ok = protocol_write(&w, "{\"op\":3,\"d\":{\"status\":\"", status, "\",\"since\":",
                             presence.has_since ? presence.since_ms : 0, ",\"activities\":[");
    const bool with_custom = custom_present(custom);
    bool comma = false;
    if (with_custom) {
        ok = ok && write_custom(&w, *custom);
        comma = true;
    }
    if (game) {
        ok = ok && (!comma || protocol_write(&w, ',')) && write_game(&w, *game);
        comma = true;
    }
    if (spotify) ok = ok && (!comma || protocol_write(&w, ',')) && write_spotify(&w, *spotify);
    ok = ok && protocol_write(&w, "],\"afk\":", presence.afk ? "true" : "false", "}}");
    if (!ok) return {0, GatewayCommandError::output_too_small};
    return {w.used, GatewayCommandError::none};
}

bool gateway_local_presence_valid(const GatewayLocalPresence& local) noexcept {
    if (local.game_name_bytes > kGatewayLocalGameNameBytes || (local.idle && !local.idle_since_ms) ||
        local.game_details_bytes > kGatewayLocalActivityTextBytes || local.game_state_bytes > kGatewayLocalActivityTextBytes ||
        (local.game && (!local.game_name_bytes || !utf8_validate({local.game_name, local.game_name_bytes}).valid ||
                        !game_type_valid(local.game_type) ||
                        !utf8_validate({local.game_details, local.game_details_bytes}).valid ||
                        !utf8_validate({local.game_state, local.game_state_bytes}).valid ||
                        (local.game_ends_ms && local.game_ends_ms < local.game_started_ms))))
        return false;
    for (u8 b : local.reserved)
        if (b) return false;
    return true;
}
bool gateway_local_presence_equal(const GatewayLocalPresence& a, const GatewayLocalPresence& b) noexcept {
    return a.idle == b.idle && (!a.idle || a.idle_since_ms == b.idle_since_ms) && a.game == b.game &&
           (!a.game || (a.game_application_id == b.game_application_id && a.game_started_ms == b.game_started_ms &&
                        a.game_ends_ms == b.game_ends_ms && a.game_type == b.game_type &&
                        a.game_name_bytes == b.game_name_bytes &&
                        bytes_equal(a.game_name, b.game_name, a.game_name_bytes) &&
                        a.game_details_bytes == b.game_details_bytes &&
                        bytes_equal(a.game_details, b.game_details, a.game_details_bytes) &&
                        a.game_state_bytes == b.game_state_bytes &&
                        bytes_equal(a.game_state, b.game_state, a.game_state_bytes)));
}
bool gateway_local_spotify_valid(const GatewayLocalSpotify& local) noexcept {
    if (!local.active) return true;
    const Utf8View image{local.image, local.image_bytes};
    return local.details_bytes && local.details_bytes <= kGatewayLocalSpotifyTextBytes &&
           local.state_bytes <= kGatewayLocalSpotifyTextBytes && local.album_bytes <= kGatewayLocalSpotifyTextBytes &&
           local.track_id_bytes == kGatewayLocalSpotifyTrackIdBytes &&
           utf8_validate({local.details, local.details_bytes}).valid &&
           utf8_validate({local.state, local.state_bytes}).valid &&
           utf8_validate({local.album, local.album_bytes}).valid &&
           spotify_id_valid({local.track_id, local.track_id_bytes}, kGatewayLocalSpotifyTrackIdBytes, true) &&
           local.started_ms && local.ends_ms > local.started_ms &&
           (!local.image_bytes ||
            (local.image_bytes == kGatewayLocalSpotifyImageBytes &&
             utf8_equal({image.data, 8}, utf8_literal("spotify:")) &&
             spotify_id_valid({image.data + 8, image.bytes - 8}, image.bytes - 8, true)));
}
bool gateway_local_spotify_equal(const GatewayLocalSpotify& a, const GatewayLocalSpotify& b) noexcept {
    return a.active == b.active &&
           (!a.active ||
            (a.started_ms == b.started_ms && a.ends_ms == b.ends_ms && a.details_bytes == b.details_bytes &&
             bytes_equal(a.details, b.details, a.details_bytes) && a.state_bytes == b.state_bytes &&
             bytes_equal(a.state, b.state, a.state_bytes) && a.album_bytes == b.album_bytes &&
             bytes_equal(a.album, b.album, a.album_bytes) && a.image_bytes == b.image_bytes &&
             bytes_equal(a.image, b.image, a.image_bytes) && a.track_id_bytes == b.track_id_bytes &&
             bytes_equal(a.track_id, b.track_id, a.track_id_bytes)));
}
GatewayPresenceUpdate gateway_presence_effective(const GatewayPresenceUpdate& desired,
                                                 const GatewayLocalPresence* local) noexcept {
    if (!local || !local->idle || !local->idle_since_ms) return desired;
    // Other statuses stay chosen but report when the user went idle.
    return {local->idle_since_ms, desired.status == GatewayUserStatus::online ? GatewayUserStatus::idle : desired.status,
            true, true};
}
} // namespace maicord
