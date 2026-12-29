// Spotify Presence: shows what plays on your Spotify account as your Discord
// status. Built against the stock MaiCord plugin SDK (ABI 6, API level 2).
//
// Why the plugin signs in to Spotify itself: the plugin API never gives a
// plugin your Discord token, and Discord's own hosts are refused, so it cannot
// read your linked Spotify connection the way Discord's client does. Instead
// you make a free Spotify developer app and approve it once (Authorization
// Code with PKCE, no client secret, works with a free Spotify account). The
// refresh token stays sealed in a Secret setting; nothing is in the repository.
//
// The activity is a Listening activity named "Spotify" with the track as
// details, the artists as state and the track progress as start/end times.
// The plugin API has no album art, sync_id or party fields, so the full
// Spotify card cannot be sent; see README.md.
//
// Timer use (the only wake source; the API has no Spotify event):
//   - one-shot timer, id 1, one request in flight at a time;
//   - while a track plays: every 20 s, or at the end of the track (+2 s);
//   - while nothing plays (or Discord is not ready): every 60 s, to notice
//     when playback starts;
//   - no timer at all when the plugin is off or no Spotify sign-in is saved;
//   - activity is cleared when playback stops/pauses, and never re-sent while
//     the same track and timestamps are already shown.
#include <maicord/sdk/plugin.hpp>
using namespace mc;

MC_SETTINGS(
    (Toggle, enabled, "Spotify Presence", false,
     .description = "Show what plays on your Spotify account as your Discord status."),
    (Text, client_id, "Spotify Client ID", {},
     .description = "Client ID of your own Spotify developer app. See the README for the 3-minute setup.",
     .hint = "Your app's Client ID", .max_bytes = 64, .visible_if = Setting::enabled),
    (Toggle, sign_in, "1. Start sign-in (opens your browser)", false,
     .description = "Opens Spotify's approval page. After you approve, copy the address of the page that fails to load and paste it below.",
     .visible_if = Setting::enabled),
    (Text, signin_link, "2. Paste the link you were sent to", {},
     .description = "The address from your browser after you approve. It starts with http://127.0.0.1:8888/callback?code=",
     .hint = "http://127.0.0.1:8888/callback?code=...", .max_bytes = 1024, .visible_if = Setting::enabled),
    (Secret, refresh_token, "Spotify sign-in token", {},
     .description = "Filled by sign-in and sealed by MaiCord. Clear it to sign out.", .max_bytes = 1024,
     .visible_if = Setting::enabled),
    (Secret, access_token, "Spotify access token", {},
     .max_bytes = 1024, .flags = MC_SET_HIDDEN));

struct State {
    u64 shown_hash;     // 0 = no activity shown
    u64 shown_start_ms; // Unix ms of the shown activity
    u64 shown_end_ms;   // Unix ms of the shown activity
    char verifier[48];  // PKCE code verifier while a sign-in is pending
    char pending_state[24]; // OAuth state for the pending sign-in
    u8 verifier_bytes;
    u8 pending_state_bytes;
    u8 applied;   // the host may hold an activity of ours (last set succeeded, clear not confirmed)
    u8 sent_ok;   // the host holds the activity described by shown_*
    u8 timer;     // the one-shot timer is armed
    u8 inflight;  // one HTTP request is in flight
    u8 retries;   // consecutive failures / 401 retries
    u8 playing;   // the last poll found a playing track
    u8 reserved[3];
};
MC_STATE(State, .version = 1);

static constexpr char kRedirect[] = "http://127.0.0.1:8888/callback";
static constexpr char kScope[] = "user-read-currently-playing";
static constexpr u64 kTimerId = 1;
static constexpr u32 kPlayingPollMs = 20'000; // while a track plays
static constexpr u32 kIdlePollMs = 60'000;    // nothing plays, or Discord is not ready
static constexpr u32 kErrorMinMs = 30'000;
static constexpr u32 kErrorMaxMs = 5 * 60'000;
static constexpr u32 kTrackEndGraceMs = 2'000;
static constexpr u64 kTokenMarginMs = 60'000;
static constexpr u64 kTagExchange = 1;
static constexpr u64 kTagRefresh = 2;
static constexpr u64 kTagPoll = 3;

static u64 g_random_counter;

struct Part {
    u32 begin, end;
    bool ok;
};

static bool same_text(Str a, Str b) {
    if (a.bytes != b.bytes) return false;
    for (u32 i = 0; i < a.bytes; ++i)
        if (a.data[i] != b.data[i]) return false;
    return true;
}

// ---- JSON (small, read-only) -------------------------------------------------

// The first member of the top-level object body with this key, as a byte range.
static Part member(Str body, Str key) {
    u32 at = 0;
    json::skip_space(body, at);
    if (at >= body.bytes || body.data[at] != '{') return {0, 0, false};
    ++at;
    for (;;) {
        json::skip_space(body, at);
        if (at >= body.bytes || body.data[at] == '}') return {0, 0, false};
        Text<64> name;
        if (!json::read_string(body, at, name)) return {0, 0, false};
        json::skip_space(body, at);
        if (at >= body.bytes || body.data[at] != ':') return {0, 0, false};
        ++at;
        json::skip_space(body, at);
        const u32 begin = at;
        if (!json::skip(body, at)) return {0, 0, false};
        const u32 end = at;
        if (name.view() == key) return {begin, end, true};
        json::skip_space(body, at);
        if (at >= body.bytes || body.data[at] != ',') return {0, 0, false};
        ++at;
    }
}

template <u32 N> static bool get_string(Str body, Str key, Text<N>& out) {
    out.clear();
    const Part p = member(body, key);
    if (!p.ok) return false;
    const Str slice{body.data + p.begin, p.end - p.begin};
    u32 at = 0;
    return json::read_string(slice, at, out);
}

static bool get_u64(Str body, Part p, u64& out) {
    if (!p.ok || p.end <= p.begin) return false;
    u64 value = 0;
    u32 digits = 0;
    for (u32 i = p.begin; i < p.end; ++i) {
        const char c = body.data[i];
        if (c < '0' || c > '9') break;
        if (value > (0xFFFFFFFFFFFFFFFFull - 9) / 10) return false;
        value = value * 10 + static_cast<u32>(c - '0');
        ++digits;
    }
    if (!digits) return false;
    out = value;
    return true;
}

static bool get_true(Str body, Part p) {
    return p.ok && p.end - p.begin == 4 && body.data[p.begin] == 't' && body.data[p.begin + 1] == 'r' &&
           body.data[p.begin + 2] == 'u' && body.data[p.begin + 3] == 'e';
}

static u32 utf8_fit(Str text, u32 limit) {
    if (text.bytes <= limit) return text.bytes;
    u32 n = limit;
    while (n > 0 && (static_cast<u8>(text.data[n]) & 0xC0) == 0x80) --n;
    return n;
}

static void put_fit(Text<128>& out, Str text) {
    out.clear();
    const u32 n = utf8_fit(text, 128);
    if (n) out.append(Str(text.data, n));
}

// ---- Encoders and crypto (PKCE needs SHA-256 and base64url) -------------------

static u32 base64url(const u8* in, u32 count, char* out) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    u32 used = 0, i = 0;
    while (i + 3 <= count) {
        const u32 v = (static_cast<u32>(in[i]) << 16) | (static_cast<u32>(in[i + 1]) << 8) | in[i + 2];
        out[used++] = kAlphabet[(v >> 18) & 63];
        out[used++] = kAlphabet[(v >> 12) & 63];
        out[used++] = kAlphabet[(v >> 6) & 63];
        out[used++] = kAlphabet[v & 63];
        i += 3;
    }
    if (count - i == 1) {
        const u32 v = static_cast<u32>(in[i]) << 16;
        out[used++] = kAlphabet[(v >> 18) & 63];
        out[used++] = kAlphabet[(v >> 12) & 63];
    } else if (count - i == 2) {
        const u32 v = (static_cast<u32>(in[i]) << 16) | (static_cast<u32>(in[i + 1]) << 8);
        out[used++] = kAlphabet[(v >> 18) & 63];
        out[used++] = kAlphabet[(v >> 12) & 63];
        out[used++] = kAlphabet[(v >> 6) & 63];
    }
    return used;
}

template <u32 N> static bool url_encode(Str in, Text<N>& out) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (char c : in) {
        const u8 b = static_cast<u8>(c);
        const bool plain = (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '-' ||
                           b == '.' || b == '_' || b == '~';
        if (plain) {
            if (!out.push(c)) return false;
        } else if (!out.push('%') || !out.push(kHex[b >> 4]) || !out.push(kHex[b & 15])) {
            return false;
        }
    }
    return true;
}

static u32 rotr(u32 x, u32 n) { return (x >> n) | (x << (32 - n)); }

static constexpr u32 kShaK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static void sha256_block(u32 h[8], const u8* p) {
    u32 w[64];
    for (u32 i = 0; i < 16; ++i)
        w[i] = (static_cast<u32>(p[i * 4]) << 24) | (static_cast<u32>(p[i * 4 + 1]) << 16) |
               (static_cast<u32>(p[i * 4 + 2]) << 8) | p[i * 4 + 3];
    for (u32 i = 16; i < 64; ++i) {
        const u32 s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const u32 s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (u32 i = 0; i < 64; ++i) {
        const u32 s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const u32 ch = (e & f) ^ (~e & g);
        const u32 t1 = hh + s1 + ch + kShaK[i] + w[i];
        const u32 s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const u32 maj = (a & b) ^ (a & c) ^ (b & c);
        const u32 t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

static void sha256(const u8* data, u32 count, u8 out[32]) {
    u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    u8 block[64];
    u32 off = 0;
    for (; off + 64 <= count; off += 64) sha256_block(h, data + off);
    const u32 left = count - off;
    for (u32 i = 0; i < left; ++i) block[i] = data[off + i];
    block[left] = 0x80;
    for (u32 i = left + 1; i < 64; ++i) block[i] = 0;
    if (left + 1 > 56) {
        sha256_block(h, block);
        for (u32 i = 0; i < 64; ++i) block[i] = 0;
    }
    const u64 bits = static_cast<u64>(count) * 8;
    for (u32 i = 0; i < 8; ++i) block[56 + i] = static_cast<u8>(bits >> (56 - i * 8));
    sha256_block(h, block);
    for (u32 i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<u8>(h[i] >> 24);
        out[i * 4 + 1] = static_cast<u8>(h[i] >> 16);
        out[i * 4 + 2] = static_cast<u8>(h[i] >> 8);
        out[i * 4 + 3] = static_cast<u8>(h[i]);
    }
}

static u64 mix64(u64 x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

// Random bytes for the PKCE verifier and the OAuth state. The SDK has no RNG;
// clock, address and cycle-counter entropy are mixed here. The verifier never
// leaves this computer except as the challenge hash.
static void random_bytes(Ctx& ctx, u8* out, u32 count) {
    for (u32 i = 0; i < count; i += 8) {
        u64 seed = static_cast<u64>(ctx.now_ms()) ^ (++g_random_counter * 0x9E3779B97F4A7C15ull);
        seed ^= reinterpret_cast<u64>(out) * 0xD1B54A32D192ED03ull;
        seed ^= static_cast<u64>(__builtin_readcyclecounter());
        const u64 r = mix64(seed);
        for (u32 j = 0; j < 8 && i + j < count; ++j) out[i + j] = static_cast<u8>(r >> (j * 8));
    }
}

static bool client_id_valid(Str id) {
    if (id.bytes < 8 || id.bytes > 64) return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!ok) return false;
    }
    return true;
}

// ---- HTTP result handlers (declared for ctx.http) ----------------------------

static void on_poll(Ctx& ctx, const HttpResult& result, u64 tag);
static void on_refresh(Ctx& ctx, const HttpResult& result, u64 tag);
static void on_exchange(Ctx& ctx, const HttpResult& result, u64 tag);

// ---- Timers and activity state ------------------------------------------------

static void disarm(Ctx& ctx) {
    State& s = ctx.state<State>();
    if (!s.timer) return;
    static_cast<void>(ctx.cancel_timer(kTimerId));
    s.timer = 0;
}

static void arm(Ctx& ctx, u32 delay_ms) {
    State& s = ctx.state<State>();
    if (delay_ms < 200) delay_ms = 200;
    if (ctx.timer(kTimerId, delay_ms, false) == MC_OK) s.timer = 1;
}

static void clear_shown(Ctx& ctx) {
    State& s = ctx.state<State>();
    // A failed clear keeps applied set, so the next poll tries again.
    if (s.applied && ctx.set_activity(nullptr) == MC_OK) {
        s.applied = 0;
        s.sent_ok = 0;
    }
    s.shown_hash = 0;
    s.shown_start_ms = 0;
    s.shown_end_ms = 0;
    s.playing = 0;
}

static void halt(Ctx& ctx) {
    disarm(ctx);
    clear_shown(ctx);
}

static u64 token_expires_ms(Ctx& ctx) {
    u64 value = 0;
    static_cast<void>(ctx.store.get(Str("at_exp"), value));
    return value;
}

static bool has_refresh(const Ctx& ctx) { return !ctx.settings().refresh_token.empty(); }

// Arms the next poll, or leaves the plugin with no timer when it should rest.
static void after_poll(Ctx& ctx, u32 delay_ms) {
    if (!ctx.settings().enabled || !has_refresh(ctx)) return;
    arm(ctx, delay_ms);
}

static u32 error_delay(State& s) {
    if (s.retries < 8) ++s.retries;
    u32 delay = kErrorMinMs;
    for (u8 i = 1; i < s.retries && delay < kErrorMaxMs; ++i) delay *= 2;
    return delay > kErrorMaxMs ? kErrorMaxMs : delay;
}

static u32 next_poll_delay(const State& s, u64 now_ms) {
    if (!s.playing || !s.sent_ok) return kIdlePollMs;
    if (s.shown_end_ms <= now_ms + kTrackEndGraceMs) return kTrackEndGraceMs;
    const u64 remaining = s.shown_end_ms - now_ms + kTrackEndGraceMs;
    return remaining < kPlayingPollMs ? static_cast<u32>(remaining) : kPlayingPollMs;
}

// ---- Track parsing and publishing ---------------------------------------------

struct Track {
    Text<128> title;
    Text<128> artists;
    u64 hash;
    u64 start_ms;
    u64 end_ms;
};

static void append_artists(Str body, Part array, Text<512>& out) {
    if (!array.ok) return;
    u32 at = array.begin;
    json::skip_space(body, at);
    if (at >= array.end || body.data[at] != '[') return;
    ++at;
    bool first = true;
    while (at < array.end) {
        json::skip_space(body, at);
        if (at >= array.end || body.data[at] == ']') break;
        const u32 begin = at;
        if (!json::skip(body, at)) break;
        const u32 end = at;
        Text<512> name;
        if (get_string(Str(body.data + begin, end - begin), Str("name"), name) && !name.empty()) {
            if (!first) out.append(Str(", "));
            out.append(name.view());
            first = false;
        }
        json::skip_space(body, at);
        if (at < array.end && body.data[at] == ',') {
            ++at;
            continue;
        }
        break;
    }
}

static u64 track_hash(Str title, Str artists, u64 duration_ms) {
    u64 h = 1469598103934665603ull;
    for (char c : title) {
        h ^= static_cast<u8>(c);
        h *= 1099511628211ull;
    }
    h ^= 0x1F;
    h *= 1099511628211ull;
    for (char c : artists) {
        h ^= static_cast<u8>(c);
        h *= 1099511628211ull;
    }
    for (u32 i = 0; i < 8; ++i) {
        h ^= (duration_ms >> (i * 8)) & 0xFF;
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

static bool parse_playing(Str body, u64 now_ms, Track& out) {
    if (!get_true(body, member(body, Str("is_playing")))) return false;
    Text<64> kind;
    if (get_string(body, Str("currently_playing_type"), kind) && !(kind.view() == Str("track"))) return false;
    const Part item = member(body, Str("item"));
    if (!item.ok) return false;
    const Str object{body.data + item.begin, item.end - item.begin};
    Text<1024> title;
    if (!get_string(object, Str("name"), title) || title.empty()) return false;
    u64 duration_ms = 0;
    static_cast<void>(get_u64(object, member(object, Str("duration_ms")), duration_ms));
    Text<512> joined;
    append_artists(object, member(object, Str("artists")), joined);
    put_fit(out.title, title.view());
    if (out.title.empty()) return false;
    put_fit(out.artists, joined.view());
    if (out.artists.empty()) out.artists.append(Str("Spotify"));
    u64 progress_ms = 0;
    static_cast<void>(get_u64(body, member(body, Str("progress_ms")), progress_ms));
    if (duration_ms && progress_ms > duration_ms) progress_ms = duration_ms;
    out.start_ms = now_ms > progress_ms ? now_ms - progress_ms : now_ms;
    out.end_ms = duration_ms ? out.start_ms + duration_ms : 0;
    out.hash = track_hash(out.title.view(), out.artists.view(), duration_ms);
    return true;
}

static Activity make_activity(const Track& track, u64 start_ms, u64 end_ms) {
    Activity activity{};
    activity.type = MC_ACTIVITY_LISTENING;
    activity.name = Str("Spotify");
    activity.details = track.title.view();
    activity.state = track.artists.view();
    activity.start_ms = start_ms;
    activity.end_ms = end_ms;
    return activity;
}

static u64 distance(u64 a, u64 b) { return a > b ? a - b : b - a; }

// Shows the track, unless the host already holds the same one. A seek of more
// than two seconds updates the timestamps; small drift keeps the first ones so
// the progress bar does not jump between polls.
static void show_track(Ctx& ctx, const Track& track) {
    State& s = ctx.state<State>();
    if (s.shown_hash == track.hash && s.shown_start_ms &&
        distance(s.shown_start_ms, track.start_ms) <= kTrackEndGraceMs) {
        s.playing = 1;
        if (!s.sent_ok) {
            const Activity activity = make_activity(track, s.shown_start_ms, s.shown_end_ms);
            if (ctx.set_activity(&activity) == MC_OK) {
                s.sent_ok = 1;
                s.applied = 1;
            }
        }
        return;
    }
    s.shown_hash = track.hash;
    s.shown_start_ms = track.end_ms >= track.start_ms ? track.start_ms : 0;
    s.shown_end_ms = track.end_ms >= track.start_ms ? track.end_ms : 0;
    s.playing = 1;
    const Activity activity = make_activity(track, track.start_ms, track.end_ms >= track.start_ms ? track.end_ms : 0);
    if (ctx.set_activity(&activity) == MC_OK) {
        s.sent_ok = 1;
        s.applied = 1;
    } else {
        // The host refused (busy, or not signed in). The older activity may still show,
        // so applied stays set: a later clear or retry still reaches the host.
        s.sent_ok = 0;
    }
}

// ---- Requests ------------------------------------------------------------------

static void refresh_now(Ctx& ctx) {
    State& s = ctx.state<State>();
    if (s.inflight) return;
    const Str refresh = ctx.settings().refresh_token;
    const Str client = ctx.settings().client_id;
    Text<2048> body;
    body.append(Str("grant_type=refresh_token&refresh_token="));
    url_encode(refresh, body);
    body.append(Str("&client_id="));
    url_encode(client, body);
    if (body.overflowed() || refresh.empty() || !client_id_valid(client)) {
        after_poll(ctx, error_delay(s));
        return;
    }
    const HttpHeader headers[] = {{Str("Content-Type"), Str("application/x-www-form-urlencoded")}};
    const mc_status status =
        ctx.http.post<on_refresh>(Str("https://accounts.spotify.com/api/token"), body.view(), kTagRefresh, headers);
    if (status != MC_OK) {
        after_poll(ctx, error_delay(s));
        return;
    }
    s.inflight = 1;
}

static bool request_poll(Ctx& ctx) {
    State& s = ctx.state<State>();
    if (s.inflight) return false;
    Text<1024> bearer;
    bearer.append(Str("Bearer "));
    bearer.append(ctx.settings().access_token);
    if (bearer.overflowed()) return false;
    const HttpHeader headers[] = {{Str("Accept"), Str("application/json")},
                                  {Str("Authorization"), bearer.view()}};
    const mc_status status = ctx.http.get<on_poll>(
        Str("https://api.spotify.com/v1/me/player/currently-playing"), kTagPoll, headers);
    if (status != MC_OK) return false;
    s.inflight = 1;
    return true;
}

// One step: refresh the access token when it is missing or old, else poll.
static void tick(Ctx& ctx) {
    State& s = ctx.state<State>();
    if (!ctx.settings().enabled || s.inflight) return;
    if (!has_refresh(ctx)) {
        disarm(ctx);
        clear_shown(ctx);
        return;
    }
    const Str access = ctx.settings().access_token;
    const u64 now = static_cast<u64>(ctx.now_ms());
    if (access.empty() || token_expires_ms(ctx) <= now + kTokenMarginMs) {
        refresh_now(ctx);
        return;
    }
    if (!request_poll(ctx)) after_poll(ctx, error_delay(s));
}

// ---- Sign-in -------------------------------------------------------------------

static bool query_param(Str link, Str name, Text<1024>& out) {
    out.clear();
    for (u32 i = 0; i + name.bytes < link.bytes; ++i) {
        const bool start = i == 0 || link.data[i - 1] == '?' || link.data[i - 1] == '&';
        if (!start) continue;
        bool match = true;
        for (u32 j = 0; j < name.bytes && match; ++j) match = link.data[i + j] == name.data[j];
        if (!match || link.data[i + name.bytes] != '=') continue;
        u32 at = i + name.bytes + 1;
        while (at < link.bytes) {
            const char c = link.data[at];
            if (c == '&' || c == '#' || c == ' ' || c == '\r' || c == '\n') break;
            if (c == '%' && at + 2 < link.bytes) {
                const auto digit = [](char h) -> i32 {
                    return h >= '0' && h <= '9' ? h - '0'
                           : h >= 'a' && h <= 'f' ? h - 'a' + 10
                           : h >= 'A' && h <= 'F' ? h - 'A' + 10
                                                  : -1;
                };
                const i32 hi = digit(link.data[at + 1]), lo = digit(link.data[at + 2]);
                if (hi >= 0 && lo >= 0) {
                    if (!out.push(static_cast<char>((hi << 4) | lo))) return false;
                    at += 3;
                    continue;
                }
            }
            if (!out.push(c)) return false;
            ++at;
        }
        return true;
    }
    return false;
}

static void begin_exchange(Ctx& ctx, Str link) {
    State& s = ctx.state<State>();
    if (s.inflight) {
        ctx.toast(Str("A Spotify request is in progress. Try again."), Tone::warning);
        return;
    }
    Text<1024> code;
    if (!query_param(link, Str("code"), code) || code.empty()) {
        ctx.toast(Str("That link has no Spotify code. Copy the full address from your browser."), Tone::warning);
        static_cast<void>(ctx.set_setting(Setting::signin_link, Str()));
        return;
    }
    Text<1024> state;
    const bool state_ok = query_param(link, Str("state"), state);
    if (!state_ok || s.pending_state_bytes == 0 || state.size() != s.pending_state_bytes ||
        !same_text(state.view(), Str(s.pending_state, s.pending_state_bytes))) {
        ctx.toast(Str("That link is not from this sign-in. Start sign-in again."), Tone::warning);
        static_cast<void>(ctx.set_setting(Setting::signin_link, Str()));
        return;
    }
    const Str client = ctx.settings().client_id;
    if (!client_id_valid(client) || s.verifier_bytes == 0) {
        ctx.toast(Str("Enter your Spotify Client ID and start sign-in again."), Tone::warning);
        static_cast<void>(ctx.set_setting(Setting::signin_link, Str()));
        return;
    }
    Text<2048> body;
    body.append(Str("grant_type=authorization_code&code="));
    url_encode(code.view(), body);
    body.append(Str("&redirect_uri="));
    url_encode(Str(kRedirect), body);
    body.append(Str("&client_id="));
    url_encode(client, body);
    body.append(Str("&code_verifier="));
    url_encode(Str(s.verifier, s.verifier_bytes), body);
    if (body.overflowed()) {
        ctx.toast(Str("The sign-in link is too long."), Tone::warning);
        return;
    }
    const HttpHeader headers[] = {{Str("Content-Type"), Str("application/x-www-form-urlencoded")}};
    const mc_status status = ctx.http.post<on_exchange>(Str("https://accounts.spotify.com/api/token"), body.view(),
                                                        kTagExchange, headers);
    if (status != MC_OK) {
        ctx.toast(Str("Could not start the sign-in request. Try again."), Tone::critical);
        return;
    }
    disarm(ctx);
    s.inflight = 1;
}

static void read_expiry(Str body, u64 now_ms, u64& expires_ms) {
    u64 seconds = 3600;
    static_cast<void>(get_u64(body, member(body, Str("expires_in")), seconds));
    if (!seconds || seconds > 7u * 24u * 3600u) seconds = 3600;
    expires_ms = now_ms + seconds * 1000;
}

// ---- Completions ---------------------------------------------------------------

static void on_exchange(Ctx& ctx, const HttpResult& result, u64) {
    State& s = ctx.state<State>();
    s.inflight = 0;
    if (!result.ok()) {
        if (result.status()) ctx.log(Level::warning, Str("Spotify sign-in failed."));
        ctx.toast(Str("Spotify sign-in failed. Check the Client ID and redirect URI, then start sign-in again."),
                  Tone::critical);
        s.verifier_bytes = 0;
        s.pending_state_bytes = 0;
        static_cast<void>(ctx.set_setting(Setting::signin_link, Str()));
        return;
    }
    Text<1024> access, refresh;
    const Str body = result.body();
    if (!json::find(body, Str("access_token"), access) || !json::find(body, Str("refresh_token"), refresh)) {
        ctx.toast(Str("Spotify sent an unexpected answer. Try sign-in again."), Tone::critical);
        s.verifier_bytes = 0;
        s.pending_state_bytes = 0;
        return;
    }
    u64 expires_ms = 0;
    read_expiry(body, static_cast<u64>(ctx.now_ms()), expires_ms);
    static_cast<void>(ctx.set_setting(Setting::access_token, access.view()));
    static_cast<void>(ctx.set_setting(Setting::refresh_token, refresh.view()));
    static_cast<void>(ctx.set_setting(Setting::signin_link, Str()));
    static_cast<void>(ctx.store.put(Str("at_exp"), expires_ms));
    s.verifier_bytes = 0;
    s.pending_state_bytes = 0;
    s.retries = 0;
    ctx.toast(Str("Signed in to Spotify."), Tone::positive);
    // The new tokens show from the next call; poll right after.
    if (ctx.settings().enabled) arm(ctx, 300);
}

static void on_refresh(Ctx& ctx, const HttpResult& result, u64) {
    State& s = ctx.state<State>();
    s.inflight = 0;
    if (!ctx.settings().enabled) return;
    if (!result.ok()) {
        if (result.status() == 400 || result.status() == 401) {
            // The sign-in expired or was revoked: clear and stop all work.
            static_cast<void>(ctx.set_setting(Setting::access_token, Str()));
            static_cast<void>(ctx.set_setting(Setting::refresh_token, Str()));
            static_cast<void>(ctx.store.put(Str("at_exp"), u64{0}));
            halt(ctx);
            ctx.log(Level::warning, Str("Spotify sign-in expired. Sign in again."));
            return;
        }
        after_poll(ctx, error_delay(s));
        return;
    }
    Text<1024> access, refresh;
    const Str body = result.body();
    if (!json::find(body, Str("access_token"), access)) {
        after_poll(ctx, error_delay(s));
        return;
    }
    u64 expires_ms = 0;
    read_expiry(body, static_cast<u64>(ctx.now_ms()), expires_ms);
    static_cast<void>(ctx.set_setting(Setting::access_token, access.view()));
    if (json::find(body, Str("refresh_token"), refresh))
        static_cast<void>(ctx.set_setting(Setting::refresh_token, refresh.view()));
    static_cast<void>(ctx.store.put(Str("at_exp"), expires_ms));
    s.retries = 0;
    // The new access token shows from the next call; poll right after.
    arm(ctx, 300);
}

static void on_poll(Ctx& ctx, const HttpResult& result, u64) {
    State& s = ctx.state<State>();
    s.inflight = 0;
    if (!ctx.settings().enabled || !has_refresh(ctx)) return;
    const u64 now = static_cast<u64>(ctx.now_ms());
    if (result.error() == MC_HTTP_OK && result.status() == 204) {
        s.retries = 0;
        clear_shown(ctx);
        after_poll(ctx, kIdlePollMs);
        return;
    }
    if (result.ok()) {
        Track track{};
        if (parse_playing(result.body(), now, track)) {
            s.retries = 0;
            show_track(ctx, track);
            after_poll(ctx, next_poll_delay(s, now));
        } else {
            s.retries = 0;
            clear_shown(ctx);
            after_poll(ctx, kIdlePollMs);
        }
        return;
    }
    if (result.status() == 401) {
        // Access token rejected: drop it and refresh once, right away.
        static_cast<void>(ctx.set_setting(Setting::access_token, Str()));
        static_cast<void>(ctx.store.put(Str("at_exp"), u64{0}));
        if (s.retries == 0) {
            s.retries = 1;
            refresh_now(ctx);
        } else {
            after_poll(ctx, error_delay(s));
        }
        return;
    }
    after_poll(ctx, error_delay(s));
}

// ---- Hooks ---------------------------------------------------------------------

static void on_setting(Ctx& ctx, const SettingChanged& changed) {
    State& s = ctx.state<State>();
    const u32 which = changed.index;
    if (which == static_cast<u32>(Setting::sign_in)) {
        const bool want = ctx.settings().sign_in;
        static_cast<void>(ctx.set_setting(Setting::sign_in, false));
        if (!want || !ctx.settings().enabled) return;
        const Str client = ctx.settings().client_id;
        if (!client_id_valid(client)) {
            ctx.toast(Str("Enter your Spotify Client ID first, then start sign-in."), Tone::warning);
            return;
        }
        u8 raw[32];
        random_bytes(ctx, raw, 32);
        s.verifier_bytes = static_cast<u8>(base64url(raw, 32, s.verifier));
        random_bytes(ctx, raw, 16);
        s.pending_state_bytes = static_cast<u8>(base64url(raw, 16, s.pending_state));
        u8 digest[32];
        sha256(reinterpret_cast<const u8*>(s.verifier), s.verifier_bytes, digest);
        char challenge[64];
        const u32 challenge_bytes = base64url(digest, 32, challenge);
        Text<1024> url;
        url.append(Str("https://accounts.spotify.com/authorize?client_id="));
        url_encode(client, url);
        url.append(Str("&response_type=code&redirect_uri="));
        url_encode(Str(kRedirect), url);
        url.append(Str("&scope="));
        url_encode(Str(kScope), url);
        url.append(Str("&code_challenge_method=S256&code_challenge="));
        url.append(Str(challenge, challenge_bytes));
        url.append(Str("&state="));
        url.append(Str(s.pending_state, s.pending_state_bytes));
        if (url.overflowed()) {
            ctx.toast(Str("Could not build the sign-in link."), Tone::critical);
            return;
        }
        if (ctx.open_url(url.view()) == MC_OK)
            ctx.toast(Str("Approve Spotify in your browser, then paste the address bar link below."), Tone::neutral);
        else
            ctx.toast(Str("Could not open your browser. Sign in to Discord first."), Tone::warning);
        return;
    }
    if (which == static_cast<u32>(Setting::signin_link)) {
        if (!ctx.settings().enabled) return;
        const Str link = ctx.settings().signin_link;
        if (link.empty()) return;
        begin_exchange(ctx, link);
        return;
    }
    if (which == static_cast<u32>(Setting::refresh_token)) {
        // The saved sign-in token was cleared or replaced by the user: start over.
        disarm(ctx);
        clear_shown(ctx);
        s.retries = 0;
        static_cast<void>(ctx.set_setting(Setting::access_token, Str()));
        static_cast<void>(ctx.store.put(Str("at_exp"), u64{0}));
        if (ctx.settings().enabled && !ctx.settings().refresh_token.empty()) tick(ctx);
        return;
    }
    if (which == static_cast<u32>(Setting::enabled)) {
        if (ctx.settings().enabled) {
            s.retries = 0;
            tick(ctx);
        } else {
            halt(ctx);
            s.retries = 0;
        }
        return;
    }
}

static void on_timer(Ctx& ctx, const Timer& timer) {
    if (timer.id != kTimerId) return;
    State& s = ctx.state<State>();
    s.timer = 0;
    tick(ctx);
}

static void start(Ctx& ctx) {
    State& s = ctx.state<State>();
    s.timer = 0;
    s.inflight = 0;
    s.applied = 0;
    s.sent_ok = 0;
    s.shown_hash = 0;
    s.shown_start_ms = 0;
    s.shown_end_ms = 0;
    s.playing = 0;
    s.retries = 0;
    if (ctx.settings().enabled) tick(ctx);
}

static void stop(Ctx& ctx) {
    State& s = ctx.state<State>();
    disarm(ctx);
    if (s.applied) static_cast<void>(ctx.set_activity(nullptr));
    s = {};
}

MC_HOOKS(on_setting, on_timer);
MC_PLUGIN(.owner = 0x6D63'6773'7074'6679, .name = "Spotify Presence", .version = "1.0.0",
          .summary = "Shows what plays on your Spotify account as your Discord status.", .author = "Layzal Siyad",
          .permissions = MC_PERM_ACT_PRESENCE, .network = {"accounts.spotify.com", "api.spotify.com"},
          .api_level = 2, .start = start, .stop = stop);
