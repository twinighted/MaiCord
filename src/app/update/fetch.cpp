#include "maicord/app/update/fetch.hpp"
#include "maicord/app/update/log.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/protocol/http/http1.hpp"
#include "maicord/core/text_bank.hpp"

namespace maicord {
namespace {
Utf8View as_text(const ConstSlice<u8>& bytes) noexcept {
    return {reinterpret_cast<const char*>(bytes.data), bytes.count};
}
bool equal_case(const ConstSlice<u8>& a, const Utf8View& b) noexcept {
    return ascii_equal_ignore_case(as_text(a), b);
}
bool decimal(ConstSlice<u8> text, u64* value) noexcept {
    text = http_trim_ows(text);
    return text.count <= 19 && decimal_parse(as_text(text), value);
}
bool target_byte(u8 c) noexcept {
    // RFC 3986 path/query characters; percent-encoding passes through as-is.
    if (ascii_is_alnum(static_cast<char>(c))) return true;
    static constexpr char allowed[] = "-._~!$&'()*+,;=:@/?%";
    for (char a : allowed) if (a && c == static_cast<u8>(a)) return true;
    return false;
}
constexpr Utf8View host_names[]{{}, utf8_literal("github.com"), utf8_literal("objects.githubusercontent.com"),
    utf8_literal("release-assets.githubusercontent.com")};
constexpr u32 kFixedHosts = 4;
// Pages and provider hosts are per location and closed: they redirect only to themselves.
bool closed_origin(UpdateHost host) noexcept { return host == UpdateHost::pages || host == UpdateHost::provider; }
bool location_valid(const UpdateLocation& l) noexcept {
    return l.host != UpdateHost::none && l.host <= UpdateHost::provider && l.target_bytes && l.target_bytes <= kUpdateTargetCapacity &&
        l.target[0] == '/' && (!closed_origin(l.host) || (l.origin_bytes && l.origin_bytes <= kUpdateHostNameCapacity));
}
// Host part of a Location value for diagnostics; relative targets stay on `current`.
inline Utf8View location_host(ConstSlice<u8> location, Utf8View current) noexcept {
    const Utf8View text = as_text(location);
    u32 at = 0;
    if (text.bytes > 8 && ascii_equal_ignore_case({text.data, 8}, utf8_literal("https://"))) at = 8;
    else if (text.bytes > 7 && ascii_equal_ignore_case({text.data, 7}, utf8_literal("http://"))) at = 7;
    else return current;
    u32 end = at;
    while (end < text.bytes && text.data[end] != '/' && text.data[end] != '?' && text.data[end] != '#') ++end;
    return {text.data + at, end - at};
}
} // namespace

Utf8View update_host_name(UpdateHost host) noexcept {
    return static_cast<u32>(host) < kFixedHosts ? host_names[static_cast<u32>(host)] : Utf8View{};
}
Utf8View update_location_host(const UpdateLocation& l) noexcept {
    return closed_origin(l.host) ? Utf8View{l.origin, minimum(l.origin_bytes, kUpdateHostNameCapacity)} : update_host_name(l.host);
}

bool update_origin_host_valid(Utf8View host) noexcept {
    if (!host.data || !host.bytes || host.bytes > kUpdateHostNameCapacity) return false;
    u32 labels = 0, start = 0;
    bool digits = true;
    for (u32 i = 0; i <= host.bytes; ++i) {
        if (i == host.bytes || host.data[i] == '.') {
            const u32 n = i - start;
            if (!n || n > 63 || host.data[start] == '-' || host.data[i - 1] == '-') return false;
            ++labels;
            if (i == host.bytes && (digits || ascii_equal_ignore_case({host.data + start, n}, utf8_literal("localhost")))) return false;
            start = i + 1; digits = true;
        } else {
            const char c = host.data[i];
            if (!ascii_is_alnum(c) && c != '-') return false;
            digits &= c >= '0' && c <= '9';
        }
    }
    return labels >= 2;
}

bool update_provider_location(Utf8View host, ConstSlice<char> target, UpdateLocation* out) noexcept {
    if (!out || !update_origin_host_valid(host) || !target.data || !target.count || target.count > kUpdateTargetCapacity ||
        target[0] != '/' || (target.count > 1 && target[1] == '/')) return false;
    for (u32 i = 0; i < target.count; ++i) if (!target_byte(static_cast<u8>(target[i]))) return false;
    out->host = UpdateHost::provider;
    for (u32 i = 0; i < host.bytes; ++i) out->origin[i] = ascii_lower(host.data[i]);
    out->origin_bytes = host.bytes;
    copy_bytes(out->target, target.data, target.count);
    out->target_bytes = target.count;
    return true;
}

bool update_redirect_target(const UpdateLocation& current, ConstSlice<u8> location, UpdateLocation* next) noexcept {
    if (!location_valid(current) || !location.data || !location.count) return false;
    UpdateHost host = current.host;
    u32 at = 0;
    if (location[0] != '/') {
        constexpr Utf8View scheme = utf8_literal("https://");
        if (location.count <= scheme.bytes || !equal_case({location.data, scheme.bytes}, scheme)) return false;
        u32 slash = scheme.bytes;
        while (slash < location.count && location[slash] != '/') ++slash;
        if (slash == location.count) return false;
        const ConstSlice<u8> authority{location.data + scheme.bytes, slash - scheme.bytes};
        host = UpdateHost::none;
        // Pages and provider origins are closed: they never hand off to
        // another host, and the release hosts never hand off to them.
        if (closed_origin(current.host)) {
            if (equal_case(authority, {current.origin, current.origin_bytes})) host = current.host;
        } else {
            for (u32 i = 1; i < kFixedHosts; ++i) if (equal_case(authority, host_names[i])) host = static_cast<UpdateHost>(i);
        }
        if (host == UpdateHost::none) return false;
        at = slash;
    } else if (location.count > 1 && location[1] == '/') return false; // network-path reference
    const u32 bytes = location.count - at;
    if (!bytes || bytes > kUpdateTargetCapacity) return false;
    for (u32 i = at; i < location.count; ++i) if (!target_byte(location[i])) return false;
    if (next != &current) { next->origin_bytes = current.origin_bytes; copy_bytes(next->origin, current.origin, sizeof(next->origin)); }
    copy_bytes(next->target, location.data + at, bytes);
    next->target_bytes = bytes; next->host = host;
    return true;
}

void update_http_observe_field(UpdateHttpResponse* r, ConstSlice<u8> name, ConstSlice<u8> value) noexcept {
    if (!r) return;
    u64 n = 0;
    if (equal_case(name, utf8_literal("location"))) {
        if (value.count <= sizeof(r->location)) { copy_bytes(r->location, value.data, value.count); r->location_bytes = value.count; }
        else r->location_bytes = 0;
    } else if (equal_case(name, utf8_literal("retry-after"))) {
        if (decimal(value, &n)) { r->retry_after_seconds = n; r->has_retry_after = true; }
    } else if (equal_case(name, utf8_literal("x-ratelimit-reset"))) {
        if (decimal(value, &n)) { r->ratelimit_reset_unix = n; r->has_ratelimit_reset = true; }
    } else if (equal_case(name, utf8_literal("x-ratelimit-remaining"))) {
        r->ratelimit_exhausted = decimal(value, &n) && n == 0;
    } else if (equal_case(name, utf8_literal("etag"))) {
        r->etag_bytes = value.count <= sizeof(r->etag) ? static_cast<u8>(value.count) : 0;
        copy_bytes(r->etag, value.data, r->etag_bytes);
    } else if (equal_case(name, utf8_literal("content-encoding"))) {
        r->gzip = equal_case(value, utf8_literal("gzip"));
    }
}

bool update_buffer_sink(void* context, ConstSlice<u8> bytes) noexcept {
    auto* b = static_cast<UpdateBufferSink*>(context);
    if (bytes.count > b->capacity - b->used) return false;
    copy_bytes(b->data + b->used, bytes.data, bytes.count); b->used += bytes.count; return true;
}

UpdateFetchResult update_fetch(const UpdateTransport& transport, const UpdateLocation& start, u64 maximum_bytes,
    u64 exact_bytes, UpdateBodySink sink, void* sink_context, u64 now) noexcept {
    UpdateFetchResult result{};
    if (!transport.get || !location_valid(start) || !maximum_bytes || exact_bytes > maximum_bytes || !sink) {
        result.error = UpdateFetchError::invalid_input; return result;
    }
    UpdateLocation at = start;
    for (;;) {
        UpdateHttpResponse response{};
        const UpdateHttpRequest request{at.host, update_location_host(at), {at.target, at.target_bytes}, maximum_bytes, sink, sink_context};
        result.transport = transport.get(transport.context, request, &response);
        result.status = response.status; result.native_error = response.native_error; result.bytes = response.body_bytes;
        // One line per response: host, status and sizes. Targets carry signed
        // query strings and provider paths, so they are never logged.
        UpdateLog line(transport.log_category, "http");
        line.host("host", request.host_name);
        if (result.transport != UpdateTransportError::none) {
            line.field("transport", static_cast<u8>(result.transport)).field("native", response.native_error)
                .field("status", response.status).field("bytes", response.body_bytes);
            if (response.has_content_length) line.field("length", response.content_length);
            line.write(LogLevel::warning);
            result.error = result.transport == UpdateTransportError::oversize ? UpdateFetchError::oversize : UpdateFetchError::transport;
            return result;
        }
        const u16 s = response.status;
        line.field("status", s);
        if (s == 301 || s == 302 || s == 303 || s == 307 || s == 308) {
            const ConstSlice<u8> location{reinterpret_cast<const u8*>(response.location), response.location_bytes};
            line.host("next", location_host(location, request.host_name));
            if (result.redirects == kUpdateFetchMaximumRedirects || !response.location_bytes || !update_redirect_target(at, location, &at)) {
                line.field("refused", 1).write(LogLevel::warning);
                result.error = UpdateFetchError::redirect; return result;
            }
            line.write();
            ++result.redirects; continue;
        }
        if (s >= 200 && s < 300) {
            if (response.has_content_length) line.field("length", response.content_length);
            line.field("bytes", response.body_bytes);
            if (exact_bytes) line.field("expected", exact_bytes);
            if (s != 200) result.error = UpdateFetchError::status;
            else if (response.body_bytes > maximum_bytes) result.error = UpdateFetchError::oversize;
            else if ((exact_bytes && response.body_bytes != exact_bytes) || !response.body_bytes) result.error = UpdateFetchError::size;
            line.write(result.ok() ? LogLevel::info : LogLevel::warning);
            return result;
        }
        if (s == 404) { line.write(LogLevel::warning); result.error = UpdateFetchError::not_found; return result; }
        const bool limited = s == 429 || ((s == 403 || s == 503) &&
            (response.has_retry_after || (response.ratelimit_exhausted && response.has_ratelimit_reset)));
        if (limited) {
            result.error = UpdateFetchError::rate_limited;
            if (response.has_retry_after) result.retry_at_unix = now + minimum<u64>(response.retry_after_seconds, kUpdateRetryIntervalSeconds);
            else if (response.has_ratelimit_reset && response.ratelimit_reset_unix > now)
                result.retry_at_unix = minimum<u64>(response.ratelimit_reset_unix, now + kUpdateRetryIntervalSeconds);
            line.field("retry_at", result.retry_at_unix).write(LogLevel::warning);
            return result;
        }
        line.write(LogLevel::warning);
        result.error = UpdateFetchError::status; return result;
    }
}

} // namespace maicord
