#pragma once

#include "maicord/core/slice.hpp"
#include "maicord/protocol/gateway/presence.hpp"

namespace maicord {

inline constexpr u32 kSpotifyConnectionIdBytes = 128;
inline constexpr u32 kSpotifyAccessTokenBytes = 1024;
inline constexpr u32 kSpotifyTextBytes = 128;
inline constexpr u32 kSpotifyImageKeyBytes = 48; // "spotify:" and a 40-character art id
inline constexpr u32 kSpotifyTrackIdBytes = 22;

// GET /users/@me/connections: the Spotify connection that shares activity (type "spotify", show_activity true,
// revoked not true). Writes its id (1..128 characters of [A-Za-z0-9_-]) into `id` and its length into `id_bytes`.
// False for a body that is not a connection list and when no Spotify connection shares activity.
bool spotify_sharing_connection_decode(Utf8View body, Slice<u32> structurals, char* id, u8* id_bytes) noexcept;

// GET /users/@me/connections/spotify/{id}/access-token: the "access_token" string (1..capacity graphic ASCII
// characters). False when absent, malformed or longer than `capacity`.
bool spotify_access_token_decode(Utf8View body, Slice<u32> structurals, char* token, u32 capacity,
                                 u32* token_bytes) noexcept;

// GET /me/player at unix time now_ms: the track to share, or `active` false when nothing is shared (paused,
// a private session, a local file or podcast, an invalid track id, or a track at its end). False when the body
// is not a JSON object, with `out` cleared.
struct SpotifyPlayback {
    u64 started_ms, ends_ms;
    char details[kSpotifyTextBytes]; // the track name
    char state[kSpotifyTextBytes];   // the artists as "A; B", at most five
    char album[kSpotifyTextBytes];
    char image[kSpotifyImageKeyBytes];     // "spotify:<art id>" when the album art is on i.scdn.co
    char track_id[kSpotifyTrackIdBytes];   // 22 alphanumeric characters
    u8 details_bytes, state_bytes, album_bytes, image_bytes, track_id_bytes;
    bool active;
};
bool spotify_playback_decode(Utf8View body, Slice<u32> structurals, u64 now_ms, SpotifyPlayback* out) noexcept;

// The local presence that shares a decoded playback.
GatewayLocalSpotify spotify_local_presence(const SpotifyPlayback& playback) noexcept;

// True when `candidate` is the same track with the same duration as `held` and a start within five seconds of
// its start: the timestamps already published are kept so the progress bar stays steady between polls.
bool spotify_keep_timestamps(const GatewayLocalSpotify& held, const GatewayLocalSpotify& candidate) noexcept;

} // namespace maicord
