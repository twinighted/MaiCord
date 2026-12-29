#include "maicord/ui/guild/banner.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/core/text_bank.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/media/image/jpeg.hpp"
#include "maicord/media/image/webp.hpp"
#include "maicord/media/core/asset.hpp"

namespace maicord {
static_assert(kUiGuildImageMaximumPixels <= kJpegDimensionMaximum &&
                  kUiGuildImageMaximumPixels <= kWebpDimensionMaximum,
              "guild image requests must fit the CDN JPEG and WebP decoders");
namespace {
constexpr u16 kProxySizes[]{16,  20,  22,  24,  28,  32,  40,  44,   48,   56,   60,   64,   80,   96,   100, 128,
                            160, 240, 256, 300, 320, 480, 512, 600, 640, 1024, 1280, 1536, 2048, 3072, 4096};

// CDN asset hashes: 32 hexadecimal digits, a_ for animated assets.
bool hash_valid(const Utf8View& hash) noexcept {
    const u32 begin = ui_guild_banner_animated_hash(hash) ? 2u : 0u;
    if (!hash.data || hash.bytes != begin + 32) return false;
    for (u32 i = begin; i < hash.bytes; ++i) {
        const char c = hash.data[i];
        if (!ascii_is_hex_digit(c)) return false;
    }
    return true;
}
bool finish(TextWriter& w, MediaAttachmentFormat format, bool animated, UiGuildImageMedia* output) noexcept {
    if (!w.ok) return false;
    output->url_bytes = w.used;
    output->key = media_asset_embed(hash64_words(kHash64Seed, output->url, w.used), 1, 0, MediaEmbedResource::image,
                                    format, animated, MediaResolutionTier::px512);
    output->key.kind = MediaAssetKind::profile_image;
    return media_asset_key_valid(output->key);
}
} // namespace

u32 ui_media_proxy_size(u32 pixels) noexcept {
    for (const u16 size : kProxySizes)
        if (pixels <= size) return size;
    return 4096;
}

u32 ui_guild_image_request_size(u32 size_dips, u32 dpi) noexcept {
    const u32 pixels = static_cast<u32>((static_cast<u64>(size_dips) * (dpi ? dpi : 96u) + 95u) / 96u);
    return ui_media_proxy_size(minimum(pixels, kUiGuildImageMaximumPixels));
}

bool ui_guild_banner_animated_hash(const Utf8View& hash) noexcept {
    return hash.data && hash.bytes > 2 && hash.data[0] == 'a' && hash.data[1] == '_';
}

bool ui_guild_card_banner_media(u64 guild_id, Utf8View custom_banner, bool discoverable, u32 dpi,
                                UiGuildImageMedia* output) noexcept {
    reset_value(output);
    // hash_valid refuses an empty hash.
    if (!discoverable || !guild_id || !hash_valid(custom_banner)) return false;
    TextWriter w{{output->url, kUiGuildImageUrlBytes}};
    w.add("https://cdn.discordapp.com/discovery-splashes/");
    w.number(guild_id);
    w.add("/");
    w.add(custom_banner);
    w.add(".jpg?size=");
    w.number(ui_guild_image_request_size(kUiGuildCardBannerRequestDips, dpi));
    return finish(w, MediaAttachmentFormat::jpeg, false, output);
}

// Server tag badges are removed: no clan-badge URL is built or fetched.
bool ui_guild_tag_badge_media(u64, const Utf8View&, u32, u32, UiGuildImageMedia*) noexcept { return false; }

} // namespace maicord
