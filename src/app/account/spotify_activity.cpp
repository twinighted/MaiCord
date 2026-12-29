#include "maicord/app/account/spotify_activity.hpp"
#include "maicord/app/update/https.hpp"
#include "maicord/core/log.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/scratch_pages.hpp"
#include "maicord/core/time.hpp"
#include "maicord/os/thread.hpp"
#include "maicord/os/wait.hpp"
#include "maicord/protocol/http/client_user_agent.hpp"

namespace maicord {
namespace {

constexpr u64 kSpotifyTokenLifetimeMs = 50ull * 60 * 1000;
// Nothing playing: the poll still runs, at half the pace, so a new track shows within half a minute.
constexpr u32 kSpotifyIdlePollIntervalMs = 2 * kSpotifyPollIntervalMs;
// The connection list changes only when the user links or unlinks Spotify in Discord: it is read at most this often
// while a connection is held (and at this pace while there is none), so an idle client does not open a fresh HTTPS
// connection every poll. A token the connection no longer accepts drops the connection and reads the list again on
// the next poll.
constexpr u32 kSpotifyConnectionRefreshMs = 4 * kSpotifyPollIntervalMs;
// No Spotify connection linked: the connection list is read again 60 s, 2 m, 4 m, then every 5 m, so an account
// without Spotify stops opening an HTTPS connection every minute. A linked connection keeps the 60 s refresh.
constexpr u32 kSpotifyUnlinkedRefreshMaximumMs = 5 * 60 * 1000;
constexpr u32 kSpotifyForbiddenWaitMs = 5 * 60 * 1000;
constexpr u32 kSpotifyMinimumRetryMs = kSpotifyPollIntervalMs;
constexpr u32 kSpotifyMaximumRetryMs = 5 * 60 * 1000;
constexpr u32 kSpotifyWorkerStackBytes = 256u * 1024u;
constexpr char kConnectionsTarget[] = "/api/v9/users/@me/connections";
constexpr char kAccessTokenPrefix[] = "/api/v9/users/@me/connections/spotify/";
constexpr char kAccessTokenSuffix[] = "/access-token";
constexpr char kPlayerTarget[] = "/v1/me/player";

bool graphic_token(ConstSlice<u8> token) noexcept {
    if (!token.count || token.count > kSpotifyCredentialBytes || !token.data) return false;
    for (u32 i = 0; i < token.count; ++i)
        if (token.data[i] < '!' || token.data[i] > '~') return false;
    return true;
}

// A published playback: the same track and duration with a start within five seconds of the published one keeps
// the timestamps first published, so the progress bar stays steady between polls.
void publish(SpotifyActivity* activity, const SpotifyPlayback& playback) noexcept {
    GatewayLocalSpotify next = spotify_local_presence(playback);
    bool changed = false;
    AcquireSRWLockExclusive(&activity->lock);
    if (spotify_keep_timestamps(activity->published, next)) next = activity->published;
    if (!gateway_local_spotify_equal(activity->published, next)) {
        copy_value(&activity->published, next);
        activity->dirty = true;
        changed = true;
    }
    ReleaseSRWLockExclusive(&activity->lock);
    if (changed) event_set(activity->notify_event);
}

struct Reply {
    bool ok; // The transport worked, the status is 200 and a body arrived.
    u16 status;
    u32 retry_after_ms;
};

bool response_sink(void* context, ConstSlice<u8> bytes) noexcept {
    auto& activity = *static_cast<SpotifyActivity*>(context);
    if (bytes.count > kSpotifyResponseBytes - activity.response_bytes) return false;
    copy_bytes(activity.response + activity.response_bytes, bytes.data, bytes.count);
    activity.response_bytes += static_cast<u32>(bytes.count);
    return true;
}

// One bounded GET with the account's token or the Spotify access token as the Authorization value.
Reply get(SpotifyActivity* activity, Utf8View host, ConstSlice<char> target, Utf8View authorization) noexcept {
    const HttpsHeader headers[] = {
        {utf8_literal("User-Agent"), {kClientUserAgent, sizeof(kClientUserAgent) - 1}},
        {utf8_literal("Accept"), utf8_literal("application/json")},
        {utf8_literal("Authorization"), authorization},
    };
    activity->response_bytes = 0;
    const UpdateHttpRequest request{UpdateHost::provider, host, target, kSpotifyResponseBytes, response_sink, activity};
    UpdateHttpResponse response{};
    const auto error = https_exchange(activity->https, request, {{headers, 3}}, &response);
    Reply reply{error == UpdateTransportError::none && response.status == 200 && activity->response_bytes != 0,
                response.status, 0};
    if (response.retry_after_seconds >= kSpotifyMaximumRetryMs / 1000)
        reply.retry_after_ms = kSpotifyMaximumRetryMs;
    else if (response.retry_after_seconds > 0)
        reply.retry_after_ms = static_cast<u32>(response.retry_after_seconds) * 1000;
    return reply;
}

// How long a failed request waits: a rate limit its Retry-After (at least one poll interval), a forbidden account
// five minutes, anything else the next poll interval.
u32 failure_wait_ms(const Reply& reply) noexcept {
    if (reply.status == 429) return maximum(reply.retry_after_ms, kSpotifyMinimumRetryMs);
    if (reply.status == 403) return kSpotifyForbiddenWaitMs;
    return kSpotifyPollIntervalMs;
}

void forget_spotify_token(SpotifyActivity* activity) noexcept {
    secure_clear_bytes(activity->access_token, sizeof(activity->access_token));
    activity->access_token_bytes = 0;
    activity->access_token_expires_ms = 0;
}

void forget_connection(SpotifyActivity* activity) noexcept {
    secure_clear_bytes(activity->spotify_id, sizeof(activity->spotify_id));
    activity->spotify_id_bytes = 0;
    activity->connection_refresh_at_ms = 0;
}

// Discord's sharing Spotify connection: 0 when one is held, else the wait before the next attempt. The connection
// list is read when none is held and every kSpotifyConnectionRefreshMs while one is; a revoked or relinked
// connection applies on the next poll after its access token is refused.
u32 refresh_connection(SpotifyActivity* activity, const char* user_token, u32 user_token_bytes,
                       u64 mono_now_ms) noexcept {
    const Reply connections = get(activity, utf8_literal("discord.com"),
                                  {kConnectionsTarget, sizeof(kConnectionsTarget) - 1},
                                  {user_token, user_token_bytes});
    if (!connections.ok) {
        activity->connection_refresh_at_ms = 0;
        if (connections.status) {
            forget_spotify_token(activity);
            forget_connection(activity);
            publish(activity, SpotifyPlayback{});
        }
        return failure_wait_ms(connections);
    }
    char id[kSpotifyConnectionIdBytes + 1];
    u8 id_bytes = 0;
    const Utf8View body{reinterpret_cast<const char*>(activity->response), activity->response_bytes};
    if (!spotify_sharing_connection_decode(body, {activity->structurals, kSpotifyStructuralCount}, id, &id_bytes)) {
        forget_connection(activity);
        publish(activity, SpotifyPlayback{});
        return kSpotifyPollIntervalMs;
    }
    if (!id_bytes) {
        // No Spotify connection shares activity (or none is linked): nothing to publish.
        forget_spotify_token(activity);
        forget_connection(activity);
        publish(activity, SpotifyPlayback{});
        activity->unlinked_backoff = static_cast<u8>(minimum<u32>(activity->unlinked_backoff + 1u, 4u));
        return minimum<u32>(static_cast<u32>(kSpotifyConnectionRefreshMs) << (activity->unlinked_backoff - 1u),
                            kSpotifyUnlinkedRefreshMaximumMs);
    }
    activity->unlinked_backoff = 0;
    if (id_bytes != activity->spotify_id_bytes || !bytes_equal(id, activity->spotify_id, id_bytes)) {
        forget_spotify_token(activity);
        copy_bytes(activity->spotify_id, id, id_bytes);
        activity->spotify_id_bytes = id_bytes;
    }
    activity->connection_refresh_at_ms = mono_now_ms + kSpotifyConnectionRefreshMs;
    return 0;
}

// Discord's access token for the held Spotify connection: 0 when a token is held, else the wait before the next
// attempt.
u32 refresh_access_token(SpotifyActivity* activity, const char* user_token, u32 user_token_bytes,
                         u64 mono_now_ms) noexcept {
    if (!activity->spotify_id_bytes) {
        publish(activity, SpotifyPlayback{});
        return kSpotifyPollIntervalMs;
    }
    constexpr u32 prefix_bytes = sizeof(kAccessTokenPrefix) - 1;
    constexpr u32 suffix_bytes = sizeof(kAccessTokenSuffix) - 1;
    char target[prefix_bytes + kSpotifyConnectionIdBytes + suffix_bytes];
    copy_bytes(target, kAccessTokenPrefix, prefix_bytes);
    copy_bytes(target + prefix_bytes, activity->spotify_id, activity->spotify_id_bytes);
    copy_bytes(target + prefix_bytes + activity->spotify_id_bytes, kAccessTokenSuffix, suffix_bytes);
    const u32 target_bytes = prefix_bytes + activity->spotify_id_bytes + suffix_bytes;
    const Reply token = get(activity, utf8_literal("discord.com"), {target, target_bytes},
                            {user_token, user_token_bytes});
    if (!token.ok) {
        if (token.status) {
            forget_spotify_token(activity);
            // 400 is Discord's revoked-connection error (code 40012): drop the id so the next poll relinks.
            if (token.status == 400 || token.status == 401 || token.status == 403 || token.status == 404)
                forget_connection(activity);
            publish(activity, SpotifyPlayback{});
        }
        return failure_wait_ms(token);
    }
    u32 token_bytes = 0;
    const Utf8View body{reinterpret_cast<const char*>(activity->response), activity->response_bytes};
    if (!spotify_access_token_decode(body, {activity->structurals, kSpotifyStructuralCount}, activity->access_token,
                                     kSpotifyAccessTokenBytes, &token_bytes) ||
        !token_bytes) {
        forget_spotify_token(activity);
        forget_connection(activity);
        publish(activity, SpotifyPlayback{});
        return kSpotifyPollIntervalMs;
    }
    activity->access_token_bytes = token_bytes;
    activity->access_token_expires_ms = mono_now_ms + kSpotifyTokenLifetimeMs;
    return 0;
}

// One poll: the credential, Discord's Spotify access token, then Spotify's playback. Returns the wait until the
// next poll (the end of the track at the soonest).
u32 poll_once(SpotifyActivity* activity) noexcept {
    char user_token[kSpotifyCredentialBytes];
    u32 user_token_bytes = 0, generation = 0;
    AcquireSRWLockShared(&activity->lock);
    const ConstSlice<u8> stored = secure_buffer_view(activity->credential);
    generation = activity->generation;
    if (stored.count && stored.count <= sizeof(user_token)) {
        copy_bytes(user_token, stored.data, stored.count);
        user_token_bytes = stored.count;
    }
    ReleaseSRWLockShared(&activity->lock);
    if (generation != activity->seen_generation) {
        activity->seen_generation = generation;
        activity->unlinked_backoff = 0;
        forget_spotify_token(activity);
        forget_connection(activity);
    }
    if (!user_token_bytes) {
        publish(activity, SpotifyPlayback{});
        secure_clear_bytes(user_token, sizeof(user_token));
        return kSpotifyConnectionRefreshMs;
    }
    const u64 mono_now_ms = clock_monotonic_milliseconds();
    // The connection list is read when none is held, when the refresh is due and after a refused access token.
    u32 wait = 0;
    if (!activity->spotify_id_bytes || !activity->connection_refresh_at_ms ||
        mono_now_ms >= activity->connection_refresh_at_ms) {
        wait = refresh_connection(activity, user_token, user_token_bytes, mono_now_ms);
        if (wait) {
            secure_clear_bytes(user_token, sizeof(user_token));
            return wait;
        }
    }
    if (!activity->access_token_bytes || mono_now_ms >= activity->access_token_expires_ms) {
        wait = refresh_access_token(activity, user_token, user_token_bytes, mono_now_ms);
        if (wait) {
            secure_clear_bytes(user_token, sizeof(user_token));
            return wait;
        }
    }
    char authorization[7 + kSpotifyAccessTokenBytes];
    copy_bytes(authorization, "Bearer ", 7);
    copy_bytes(authorization + 7, activity->access_token, activity->access_token_bytes);
    const Reply player = get(activity, utf8_literal("api.spotify.com"), {kPlayerTarget, sizeof(kPlayerTarget) - 1},
                             {authorization, 7 + activity->access_token_bytes});
    secure_clear_bytes(authorization, sizeof(authorization));
    secure_clear_bytes(user_token, sizeof(user_token));
    if (!player.ok) {
        if (player.status) {
            publish(activity, SpotifyPlayback{});
            if (player.status == 401) forget_spotify_token(activity);
            else if (player.status == 403) {
                forget_spotify_token(activity);
                return kSpotifyForbiddenWaitMs;
            }
        }
        return failure_wait_ms(player);
    }
    SpotifyPlayback playback{};
    const u64 unix_now_ms = clock_unix_milliseconds();
    const Utf8View body{reinterpret_cast<const char*>(activity->response), activity->response_bytes};
    if (!spotify_playback_decode(body, {activity->structurals, kSpotifyStructuralCount}, unix_now_ms, &playback)) {
        publish(activity, SpotifyPlayback{});
        return kSpotifyPollIntervalMs;
    }
    publish(activity, playback);
    if (!playback.active) return kSpotifyIdlePollIntervalMs;
    // Poll again when the track ends (a second after it), at most one poll interval from now.
    const u64 remaining = playback.ends_ms > unix_now_ms ? playback.ends_ms - unix_now_ms + 1000 : 1000;
    return static_cast<u32>(minimum<u64>(remaining, kSpotifyPollIntervalMs));
}

u32 worker_main(void* opaque) noexcept {
    auto* activity = static_cast<SpotifyActivity*>(opaque);
    for (;;) {
        const u32 wait = poll_once(activity);
        const Waitable waits[2] = {activity->stop_event, activity->wake_event};
        const u32 waited = wait_any(waits, 2, wait);
        if (waited == WAIT_OBJECT_0 + 1) continue; // the credential changed: poll at once
        if (waited == WAIT_TIMEOUT) continue;
        if (waited != WAIT_OBJECT_0 || wait_one(activity->stop_event, 0) == WAIT_OBJECT_0) break;
    }
    return 0;
}

void release_start(SpotifyActivity* activity) noexcept {
    if (activity->stop_event) waitable_close(activity->stop_event);
    if (activity->wake_event) waitable_close(activity->wake_event);
    if (activity->notify_event) waitable_close(activity->notify_event);
    activity->stop_event = activity->wake_event = activity->notify_event = nullptr;
    if (activity->https) {
        update_https_release(activity->https);
        pages_release(activity->https, sizeof(UpdateHttpsTransport));
        activity->https = nullptr;
    }
    secure_buffer_release(&activity->credential);
}

} // namespace

bool spotify_activity_start(SpotifyActivity* activity, ConstSlice<u8> credential) noexcept {
    if (!activity || activity->started || activity->thread || activity->https) return false;
    activity->https = static_cast<UpdateHttpsTransport*>(commit_pages(sizeof(UpdateHttpsTransport)));
    if (!activity->https || !update_https_initialize(activity->https)) {
        if (activity->https) pages_release(activity->https, sizeof(UpdateHttpsTransport));
        activity->https = nullptr;
        log_write(LogLevel::warning, "spotify", "transport_failed");
        return false;
    }
    activity->stop_event = event_create(true, false);
    activity->wake_event = event_create(false, false);
    activity->notify_event = event_create(false, false);
    if (!activity->stop_event || !activity->wake_event || !activity->notify_event ||
        !secure_buffer_initialize(&activity->credential, kSpotifyCredentialBytes).ok()) {
        release_start(activity);
        log_write(LogLevel::warning, "spotify", "resources_failed");
        return false;
    }
    if (graphic_token(credential) && !secure_buffer_assign(&activity->credential, credential).ok())
        secure_buffer_clear(&activity->credential);
    activity->generation = 1;
    activity->seen_generation = 0;
    u32 native_error = 0;
    activity->thread = thread_start(worker_main, activity, kSpotifyWorkerStackBytes, &native_error);
    if (!activity->thread) {
        release_start(activity);
        log_u64(LogLevel::warning, "spotify", "worker_start_failed", native_error);
        return false;
    }
    activity->started = true;
    return true;
}

void spotify_activity_set_credential(SpotifyActivity* activity, ConstSlice<u8> credential) noexcept {
    if (!activity || !activity->started) return;
    const bool valid = graphic_token(credential);
    AcquireSRWLockExclusive(&activity->lock);
    if (!valid || !activity->credential.data || !secure_buffer_assign(&activity->credential, credential).ok())
        secure_buffer_clear(&activity->credential);
    if (++activity->generation == 0) activity->generation = 1;
    ReleaseSRWLockExclusive(&activity->lock);
    if (activity->wake_event) event_set(activity->wake_event);
}

bool spotify_activity_take(SpotifyActivity* activity, GatewayLocalSpotify* output) noexcept {
    if (!activity || !output) return false;
    AcquireSRWLockExclusive(&activity->lock);
    const bool dirty = activity->dirty;
    if (dirty) {
        copy_value(output, activity->published);
        activity->dirty = false;
    }
    ReleaseSRWLockExclusive(&activity->lock);
    return dirty;
}

void spotify_activity_republish(SpotifyActivity* activity) noexcept {
    if (!activity) return;
    bool changed = false;
    AcquireSRWLockExclusive(&activity->lock);
    changed = activity->published.active && !activity->dirty;
    if (changed) activity->dirty = true;
    ReleaseSRWLockExclusive(&activity->lock);
    if (changed && activity->notify_event) event_set(activity->notify_event);
}

void spotify_activity_clear(SpotifyActivity* activity) noexcept {
    if (!activity) return;
    bool changed = false;
    AcquireSRWLockExclusive(&activity->lock);
    changed = activity->published.active || activity->dirty;
    reset_value(&activity->published);
    activity->dirty = changed;
    ReleaseSRWLockExclusive(&activity->lock);
    if (changed && activity->notify_event) event_set(activity->notify_event);
}

bool spotify_activity_stop(SpotifyActivity* activity, u32 timeout_ms) noexcept {
    if (!activity) return true;
    if (activity->stop_event) event_set(activity->stop_event);
    if (activity->https) update_https_cancel(activity->https);
    if (activity->thread) {
        if (!thread_wait(activity->thread, timeout_ms)) return false;
        thread_close(activity->thread);
        activity->thread = nullptr;
    }
    activity->started = false;
    release_start(activity);
    AcquireSRWLockExclusive(&activity->lock);
    secure_clear_bytes(activity->access_token, sizeof(activity->access_token));
    secure_clear_bytes(activity->spotify_id, sizeof(activity->spotify_id));
    activity->access_token_bytes = 0;
    activity->spotify_id_bytes = 0;
    activity->access_token_expires_ms = 0;
    reset_value(&activity->published);
    activity->dirty = false;
    activity->generation = 0;
    activity->seen_generation = 0;
    ReleaseSRWLockExclusive(&activity->lock);
    return true;
}

HANDLE spotify_activity_notification_handle(const SpotifyActivity* activity) noexcept {
    return activity && activity->started ? activity->notify_event : nullptr;
}

} // namespace maicord
