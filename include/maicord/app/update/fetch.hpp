#pragma once

#include "maicord/core/base.hpp"
#include "maicord/core/slice.hpp"

namespace maicord {

inline constexpr u32 kUpdateHostNameCapacity = 64; // "<owner>.github.io" and the fixed hosts
inline constexpr u32 kUpdateTargetCapacity = 4096;
inline constexpr u32 kUpdateFetchMaximumRedirects = 5;
// The cap on server-requested retries.
inline constexpr u64 kUpdateRetryIntervalSeconds = 86400;

// pages is a repository's "<owner>.github.io"; provider is any other validated host (a package provider). Both are
// closed origins: they redirect only to themselves.
enum class UpdateHost : u8 { none, github, objects, release_assets, pages, provider };
// The fixed host names; pages and provider hosts travel in UpdateLocation.
Utf8View update_host_name(UpdateHost) noexcept;

// An origin and origin-relative target. origin holds the lowercase host name whenever host is pages or provider.
struct UpdateLocation {
    UpdateHost host;
    u32 origin_bytes, target_bytes;
    char origin[kUpdateHostNameCapacity];
    char target[kUpdateTargetCapacity];
};
Utf8View update_location_host(const UpdateLocation&) noexcept;
// A DNS name of at most 64 bytes: two or more dot-separated labels of 1-63 ASCII letters, digits and inner '-'. The
// last label is not all digits (no IPv4 literal) and not "localhost".
bool update_origin_host_valid(Utf8View host) noexcept;
// A provider-origin location: host as update_origin_host_valid (stored in lowercase) and an origin-relative target
// starting with '/' made of RFC 3986 path and query characters. out is unchanged on failure.
bool update_provider_location(Utf8View host, ConstSlice<char> target, UpdateLocation* out) noexcept;
// Location header: absolute https on an allowed host, or origin-relative on the current host. github.com and the
// release-asset hosts redirect among themselves; a Pages or provider origin only to itself. Userinfo, ports,
// fragments and control bytes are refused. next may be current; it is unchanged on failure.
bool update_redirect_target(const UpdateLocation& current, ConstSlice<u8> location, UpdateLocation* next) noexcept;

struct UpdateHttpResponse {
    u64 content_length;
    u64 body_bytes;
    u64 retry_after_seconds;
    u64 ratelimit_reset_unix;
    u32 location_bytes;
    u32 native_error; // transport failures: Winsock, resolver or SECURITY_STATUS code
    u16 status;
    u8 etag_bytes; // 0 when the response had no ETag (or one over the capacity)
    bool has_content_length, has_retry_after, has_ratelimit_reset, ratelimit_exhausted;
    bool gzip; // Content-Encoding: gzip (only asked for with HttpsExchangeOptions::accept_gzip)
    char location[kUpdateTargetCapacity + 128];
    char etag[96];
};
enum class UpdateTransportError : u8 {
    none, invalid_input, resolve, connect, tls, send, receive, http, oversize, sink, cancelled,
};
using UpdateBodySink = bool (*)(void* context, ConstSlice<u8> bytes) noexcept;
struct UpdateHttpRequest {
    UpdateHost host;
    Utf8View host_name;
    ConstSlice<char> target;
    u64 maximum_body_bytes;
    UpdateBodySink sink;
    void* sink_context;
};
// One GET per call. Records the status and observed fields for every response; streams only 2xx bodies, refusing
// announced or received bytes above maximum_body_bytes with `oversize`. update_fetch logs its responses under
// log_category ("update" when null).
struct UpdateTransport {
    void* context;
    UpdateTransportError (*get)(void* context, const UpdateHttpRequest&, UpdateHttpResponse*) noexcept;
    const char* log_category;
};
// Shared field observer for transports: Location, Retry-After (seconds), x-ratelimit-remaining and
// x-ratelimit-reset.
void update_http_observe_field(UpdateHttpResponse*, ConstSlice<u8> name, ConstSlice<u8> value) noexcept;

enum class UpdateFetchError : u8 {
    none, invalid_input, transport, redirect, not_found, rate_limited, status, oversize, size,
};
struct UpdateFetchResult {
    UpdateFetchError error;
    UpdateTransportError transport;
    u16 status;
    u32 redirects;
    u32 native_error;
    u64 bytes;
    u64 retry_at_unix;
    constexpr bool ok() const noexcept { return error == UpdateFetchError::none; }
};
// Body sink into a fixed buffer; refuses bytes beyond capacity.
struct UpdateBufferSink {
    u8* data;
    u32 capacity, used;
};
bool update_buffer_sink(void* context, ConstSlice<u8> bytes) noexcept;

// Starts at `start` and follows at most five allowlisted redirects, logging each response (host, status, sizes;
// never targets). A nonzero exact_bytes requires that body size. 429, or 403/503 with rate-limit fields, report the
// earliest permitted retry.
UpdateFetchResult update_fetch(const UpdateTransport&, const UpdateLocation& start, u64 maximum_bytes,
    u64 exact_bytes, UpdateBodySink, void* sink_context, u64 now_unix) noexcept;

} // namespace maicord
