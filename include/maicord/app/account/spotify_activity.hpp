#pragma once

#include "maicord/core/base.hpp"
#include "maicord/core/slice.hpp"
#include "maicord/core/win32_kernel.hpp"
#include "maicord/platform/crypto/secure_buffer.hpp"
#include "maicord/protocol/gateway/presence.hpp"
#include "maicord/protocol/user/spotify.hpp"

namespace maicord {

struct Thread;
struct UpdateHttpsTransport;

inline constexpr u32 kSpotifyPollIntervalMs = 15'000;
inline constexpr u32 kSpotifyCredentialBytes = 2048; // kGatewayUserMaximumTokenBytes
inline constexpr u32 kSpotifyResponseBytes = 32 * 1024;
inline constexpr u32 kSpotifyStructuralCount = 8 * 1024;

// The linked Spotify account's listening activity. A worker thread asks Discord for the account's Spotify
// connection and access token, polls Spotify for the current playback and holds the activity for the UI thread
// to publish (spotify_activity_take). The worker owns the HTTPS transport and its response and JSON scratch
// buffers; the published activity and the credential copy are behind `lock`. Zero-initialize.
struct SpotifyActivity {
    Thread* thread;
    UpdateHttpsTransport* https;
    HANDLE stop_event;   // Manual reset: stop requested.
    HANDLE wake_event;   // Auto reset: the credential changed.
    HANDLE notify_event; // Auto reset: the published activity changed.
    SRWLOCK lock;
    SecureBuffer credential; // The account token copy; never logged.
    GatewayLocalSpotify published; // Under lock: what the session publishes.
    bool dirty;                    // Under lock: published changed since the last take.
    u32 generation;                // Under lock: bumped with every credential change.
    bool started;                  // Between start and stop (UI thread).
    u32 seen_generation;           // Worker only.
    char spotify_id[kSpotifyConnectionIdBytes + 1]; // Worker only; empty rereads the connection list.
    u8 spotify_id_bytes;
    char access_token[kSpotifyAccessTokenBytes + 1];
    u32 access_token_bytes;
    u64 access_token_expires_ms; // Monotonic milliseconds.
    u64 connection_refresh_at_ms; // Worker only; monotonic ms of the next connection list read while one is held.
    u8 unlinked_backoff;          // Worker only; connection list reads in a row that found no Spotify connection.
    u32 response_bytes;
    u8 response[kSpotifyResponseBytes];
    u32 structurals[kSpotifyStructuralCount];
};

// Starts the worker with a copy of the account's token (1..kSpotifyCredentialBytes graphic ASCII characters; a
// malformed one leaves the poller idle). False when the worker could not start.
bool spotify_activity_start(SpotifyActivity* activity, ConstSlice<u8> credential) noexcept;
// The account's token changed (refreshed or replaced): copied, and the poller drops its cached Spotify token.
void spotify_activity_set_credential(SpotifyActivity* activity, ConstSlice<u8> credential) noexcept;
// Copies the latest activity into `output` when it changed since the last call.
bool spotify_activity_take(SpotifyActivity* activity, GatewayLocalSpotify* output) noexcept;
// Marks the latest activity as changed again: a new Gateway session needs the current playback.
void spotify_activity_republish(SpotifyActivity* activity) noexcept;
// Stops publishing (the account's session ended or was rejected): the next take returns an inactive activity.
void spotify_activity_clear(SpotifyActivity* activity) noexcept;
// Stops the worker and releases its transport, events and credential copy; true once stopped.
bool spotify_activity_stop(SpotifyActivity* activity, u32 timeout_ms) noexcept;
// The change event for the loop's wait set; null when not started.
HANDLE spotify_activity_notification_handle(const SpotifyActivity* activity) noexcept;

} // namespace maicord
