#pragma once
#include "maicord/core/slice.hpp"
#include "maicord/media/core/asset_key.hpp"

namespace maicord {
// Server image CDN URLs and media identities (a Discoverable server's custom
// banner, the server tag's badge) and animated asset hashes.

// Media proxy sizes: the smallest listed size at or above pixels, else the
// largest (4096).
u32 ui_media_proxy_size(u32 pixels) noexcept;

inline constexpr u32 kUiGuildImageUrlBytes = 192;
// The longest side the CDN JPEG and WebP decoders accept (the media atlas's
// 512 px images). Larger renditions cannot decode, so every request below asks
// for at most this many pixels and the renderer scales it up.
inline constexpr u32 kUiGuildImageMaximumPixels = 512;
// The proxy size a surface of size_dips asks for at dpi: size_dips * dpr capped at kUiGuildImageMaximumPixels (itself
// a proxy size, so the cap never rounds up).
u32 ui_guild_image_request_size(u32 size_dips, u32 dpi) noexcept;
struct UiGuildImageMedia {
    MediaAssetKey key; // profile_image identity of the exact URL
    u32 url_bytes;
    char url[kUiGuildImageUrlBytes];
    Utf8View url_view() const noexcept { return {url, url_bytes}; }
};
// Animated CDN asset hashes start with a_.
bool ui_guild_banner_animated_hash(const Utf8View& hash) noexcept;
// The server tag card's banner: a DISCOVERABLE profile's custom banner, from the discovery-splash path, JPEG at
// ui_media_proxy_size(min(512*dpr, 512)):
//   https://cdn.discordapp.com/discovery-splashes/{guild}/{hash}.jpg?size=N
// The CDN scales the splash to N px wide (a 16:9 splash: N x 9N/16). False (the card's colour glow,
// ui_guild_profile_banner_paint) for any other profile or a malformed hash.
inline constexpr u32 kUiGuildCardBannerRequestDips = 512;
bool ui_guild_card_banner_media(u64 guild_id, Utf8View custom_banner, bool discoverable, u32 dpi,
                                UiGuildImageMedia* output) noexcept;
// The server tag's badge as the saved profile names it: a PNG at ui_media_proxy_size(size_dips * dpr), a square the
// badge is drawn in on a tile (a badge picker tile, the tag chip):
//   https://cdn.discordapp.com/clan-badges/{guild}/{hash}.png?size=N
// False for a malformed hash, which leaves the caller its own drawing of the badge.
bool ui_guild_tag_badge_media(u64 guild_id, const Utf8View& hash, u32 size_dips, u32 dpi,
                              UiGuildImageMedia* output) noexcept;
} // namespace maicord
