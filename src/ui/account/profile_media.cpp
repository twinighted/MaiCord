#include "maicord/ui/widgets/badge.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/ui/account/profile_media.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/ui/account/profile_appearance.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/model/chat/chat_state.hpp"
#include "maicord/model/guild/member_store.hpp"
#include "maicord/model/guild/member_list.hpp"
#include "maicord/ui/guild/member_list_scene.hpp"
#include "maicord/ui/widgets/activity_status.hpp"
#include "maicord/ui/guild/banner.hpp"
#include "maicord/ui/media/avatar_media.hpp"
#include "maicord/ui/chat/game_media.hpp"
#include "maicord/model/user/profile_connection.hpp"
#include "maicord/model/chat/game_store.hpp"
#if defined(MAICORD_TOUCH_SHELL)
#include "maicord/ui/theme/touch_table.hpp"
#endif

#include "maicord/media/core/asset.hpp"
namespace maicord {
bool profile_media_use_compatibility_banner(ProfileScene* scene) noexcept {
    if (scene->banner_compatibility) return false;
    scene->banner_compatibility = true;
    return true;
}
namespace {
// Sets every field of a result but the unused bytes of its URL, which a reader never reads past its length: about
// 90 bytes written, not 480. One body for the six resolvers.
__declspec(noinline) ProfileMedia& start(ProfileMedia* out) noexcept {
    clear_bytes(out, __builtin_offsetof(ProfileMedia, url));
    out->url.bytes = 0;
    clear_bytes(&out->rectangle, sizeof(ProfileMedia) - __builtin_offsetof(ProfileMedia, rectangle));
    return *out;
}
bool append(ProfileString<384>* s, const char* text, u32 bytes) noexcept {
    if (bytes > 384u - s->bytes) return false;
    copy_bytes(s->data + s->bytes, text, bytes);
    s->bytes += static_cast<u16>(bytes);
    return true;
}
bool append(ProfileString<384>* s, const Utf8View& text) noexcept {
    return append(s, text.data, text.bytes);
}
// A literal goes in as pointer and length: no Utf8View temporary on the caller's stack.
template <u32 N> bool append(ProfileString<384>* s, const char (&text)[N]) noexcept {
    return append(s, text, N - 1);
}
bool id(ProfileString<384>* s, u64 value) noexcept {
    const u32 n = decimal_digits(value);
    if (n > 384u - s->bytes) return false;
    s->bytes += static_cast<u16>(decimal_write(s->data + s->bytes, value));
    return true;
}
void segment(ProfileString<384>* url, const char* prefix, u32 prefix_bytes, u64 value) noexcept {
    append(url, prefix, prefix_bytes);
    id(url, value);
    append(url, "/");
}
void segment(ProfileString<384>* url, const Utf8View& prefix, u64 value) noexcept {
    segment(url, prefix.data, prefix.bytes, value);
}
template <u32 N> void segment(ProfileString<384>* url, const char (&prefix)[N], u64 value) noexcept {
    segment(url, prefix, N - 1, value);
}
// The CDN's default (embed) avatar after the CDN's root: "embed/avatars/<index>.png".
void default_avatar_path(ProfileString<384>* url, u32 index) noexcept {
    append(url, "embed/avatars/");
    id(url, index);
    append(url, ".png");
}
// A member's per-server image directory after the CDN's root: "guilds/<guild>/users/<user>/".
void member_path(ProfileString<384>* url, u64 guild, u64 user) noexcept {
    segment(url, "guilds/", guild);
    segment(url, "users/", user);
}
void cdn_root(ProfileString<384>* url) noexcept {
    append(url, "https://cdn.discordapp.com/");
}
bool asset(const Utf8View& value) noexcept {
    if (!value.bytes) return false;
    for (u32 i = 0; i < value.bytes; ++i) {
        const char c = value.data[i];
        if (!(ascii_is_alnum(c) || c == '_')) return false;
    }
    return true;
}
// The smallest CDN `size` covering `dips` at `dpi` (ui_media_proxy_size), so an image takes the pixels it is
// drawn at. `limit`, itself a proxy size, caps it at the largest the image's decoder and atlas page take.
u32 cdn_display_size(float dips, u32 dpi, u32 limit = 4096) noexcept {
    const u32 pixels = static_cast<u32>(dips * static_cast<float>(dpi ? dpi : 96u) / 96.f + .999f);
    return ui_media_proxy_size(minimum(pixels, limit));
}
// Animated WebP frames decode up to 512 px (kWebpDimensionMaximum). An identity atlas entry keeps 1 px of padding
// on each side, so a page takes 2046 columns and 1022 rows: a square image fits up to 640 and a 5:2 banner up to
// 1536 (2048 would be 2 px too wide).
inline constexpr u32 kCdnAnimatedWebpSizeLimit = 512, kCdnSquareSizeLimit = 640, kCdnBannerSizeLimit = 1536;
// The key of an image fetched from `url`; an effect layer's is marked so its decode fits the effect slot.
MediaAssetKey profile_key(const ProfileString<384>& url, MediaAttachmentFormat format, bool animated,
                          bool effect_layer = false) noexcept {
    auto key = media_asset_embed(hash64_words(kHash64Seed, url.data, url.bytes), 1,
                                 effect_layer ? kMediaProfileEffectLayerIndex : 0, MediaEmbedResource::image, format,
                                 animated, MediaResolutionTier::px512);
    key.kind = MediaAssetKind::profile_image;
    return key;
}
// A picked image placed so its crop mask covers target (profile editor
// preview): the whole turned image at the target's scale. The rectangles are copies: callers pass out's own.
bool pending_media(const ProfilePendingImage& image, UiRect target, UiRect mask, float radius, UiRect clip,
                   ProfileMedia* out) noexcept {
    const auto crop = image_crop_mask_rect(image.crop);
    const float mask_width = crop.right - crop.left;
    if (!image.active || !media_asset_key_valid(image.key) || !(mask_width > 0)) return false;
    const auto whole = image_crop_image_rect(image.crop);
    const float k = ui_rect_width(target) / mask_width;
    ProfileMedia& result = start(out);
    result.domain = 1;
    result.key = image.key;
    result.rotation = image.crop.rotation;
    result.rectangle = {target.left + (whole.left - crop.left) * k, target.top + (whole.top - crop.top) * k,
                        target.left + (whole.right - crop.left) * k, target.top + (whole.bottom - crop.top) * k};
    result.mask = mask;
    result.mask_radius = radius;
    result.clip = clip;
    return true;
}
} // namespace
// Server tags, badges, nameplates and decorations are removed: no URL or request is ever made for them.
bool user_guild_badge_media(const UserAppearance&, const UiRect&, const UiRect&, ProfileMedia*) noexcept {
    return false;
}
bool user_guild_badge_media(const UserAppearanceRecord&, const UiRect&, const UiRect&, ProfileMedia*) noexcept {
    return false;
}
bool user_nameplate_media(const UserAppearanceRecord&, bool, const UiRect&, const UiRect&, ProfileMedia*) noexcept {
    return false;
}
bool profile_media_resolve(const ProfileScene& scene, u32 index, ProfileMedia* out) noexcept {
    // Most parts (text, buttons) have no media: the renderer and the media scans ask for every part each frame.
    if (!scene.active || !scene.profile || index >= scene.part_count ||
        scene.parts[index].media == ProfileMediaKind::none)
        return false;
    const auto& part = scene.parts[index];
    const auto& p = *scene.profile;
    const auto* node = ui_widget_manager_layout_node(scene.widgets, part.widget);
    if (!node) return false;
    // The media is built in *out itself: a caller reads it only on success (profile_media.hpp).
    ProfileMedia& result = start(out);
    result.rectangle = node->rectangle;
    result.clip = node->clip_rectangle;
    if (!ui_rect_intersects(result.rectangle, result.clip)) return false;
    if (part.media == ProfileMediaKind::status_emoji) {
        // Custom (server) status emojis are removed.
        return false;
    }
    if (part.media == ProfileMediaKind::nameplate) return false;
    if (part.media == ProfileMediaKind::avatar && scene.pending_avatar.active)
        return pending_media(scene.pending_avatar, result.rectangle, result.rectangle,
                             ui_rect_width(result.rectangle) * .5f, result.clip, out);
    if (part.media == ProfileMediaKind::banner && scene.pending_banner.active) {
        // Clipped to the banner; the renderer rounds it with the card's mask.
        const auto r = result.rectangle;
        return pending_media(scene.pending_banner, r, {}, 0, ui_rect_intersection(result.clip, r), out);
    }
    if (part.media == ProfileMediaKind::activity_large || part.media == ProfileMediaKind::activity_small) {
        // The laid-out copy, which the card's text came from.
        if (!scene.activity_set || part.source >= scene.activity_set->count) return false;
        const auto& activity = scene.activity_set->items[part.source];
        const bool corner = part.media == ProfileMediaKind::activity_small;
        const auto art = corner ? UserActivityArt::small_image : static_cast<UserActivityArt>(part.target);
        char url[384];
        auto format = MediaAttachmentFormat::png;
        u32 bytes = 0;
        if (art == UserActivityArt::application) {
            for (u32 i = 0; i < scene.applications.count; ++i)
                if (scene.applications[i].id == activity.application_id)
                    bytes = user_activity_application_icon_url(activity.application_id,
                                                               scene.applications[i].icon.view(), {url, sizeof(url)});
        } else if (art == UserActivityArt::large || art == UserActivityArt::small_image)
            bytes = user_activity_image_url(activity, art == UserActivityArt::large, {url, sizeof(url)}, &format);
        if (!bytes || !append(&result.url, {url, bytes})) return false;
        // Masked to their own shape: the full profile's cards lie outside the
        // profile card that unmasked media is rounded to. The artwork stays
        // concentric with its card (profile_scene_paint sets the radius).
        result.circular = corner;
        result.mask = result.rectangle;
        result.mask_radius = corner ? ui_rect_width(result.rectangle) * .5f : scene.activity_art_radius;
        result.key = profile_key(result.url, format, false);
        return media_asset_key_valid(result.key);
    }
    if (part.media == ProfileMediaKind::widget_game || part.media == ProfileMediaKind::collection_game) {
        // A game's cover (its icon without one), rounded like activity artwork; or its icon on the 24 DIP
        // collection plate, at half opacity under the row's "+N".
        const bool cover = part.media == ProfileMediaKind::widget_game;
        const auto* record = scene.games ? game_store_find(*scene.games, part.target) : nullptr;
        GameImageMedia image;
        const u32 size = static_cast<u32>(ui_rect_width(result.rectangle) + .5f);
        const u32 dpi = scene.media_dpi ? scene.media_dpi : 96;
        if (!record || record->state != GameState::known ||
            !((cover && game_cover_media(record->game, size, dpi, &image)) ||
              game_icon_media(record->game, size, dpi, &image)) ||
            !append(&result.url, image.url_view()))
            return false;
        result.key = image.key;
        result.mask = result.rectangle;
        result.mask_radius = cover ? scene.activity_art_radius : scene.game_icon_radius;
        if (!cover) result.opacity = part.style ? .5f : 0.f;
        return media_asset_key_valid(result.key);
    }
    if (part.media == ProfileMediaKind::connection_logo || part.media == ProfileMediaKind::connection_chip) {
        // The service's logo or a game's picture, from the web client's asset host, drawn inside its tile; no
        // file (an unlisted type) draws the bare tile.
        const bool logo = part.media == ProfileMediaKind::connection_logo;
        Utf8View file{};
        if (!logo) file = profile_connection_chip_icon(static_cast<ProfileConnectionChipIcon>(part.source));
        else if (part.source < p.connection_count)
            file = profile_connection_icon(profile_connection_kind(p.connections[part.source].type.view()));
        if (!file.bytes || !append(&result.url, "https://discord.com/assets/") ||
            !append(&result.url, file) || !append(&result.url, ".png"))
            return false;
        if (logo) result.rectangle = ui_rect_inset(result.rectangle, {4, 4, 4, 4});
        result.key = profile_key(result.url, MediaAttachmentFormat::png, false);
        return media_asset_key_valid(result.key);
    }
    auto& url = result.url;
    cdn_root(&url);
    Utf8View hash{};
    bool animated = false;
    auto format = MediaAttachmentFormat::webp;
    const auto display = profile_display(p);
    const bool main_avatar = part.media == ProfileMediaKind::peer_avatar && part.source == 0xFFFF;
    if (part.media == ProfileMediaKind::avatar && !display.avatar.bytes) {
        // Users without an avatar show the CDN's default (embed) avatar under the key every list shares.
        const u32 index = default_avatar_index(p.user_id);
        default_avatar_path(&url, index);
        result.circular = true;
        result.key = default_avatar_key(index);
        return media_asset_key_valid(result.key);
    }
    const auto* voice_user = part.media == ProfileMediaKind::voice_avatar && scene.users
                                 ? user_store_find(*scene.users, part.target)
                                 : nullptr;
    if (part.media == ProfileMediaKind::voice_avatar) {
        hash = voice_user ? user_store_avatar_hash(*voice_user) : Utf8View{};
        result.circular = true;
        result.mask = result.rectangle;
        result.mask_radius = ui_rect_width(result.rectangle) * .5f;
        if (!asset(hash)) {
            const u32 index = default_avatar_index(part.target);
            default_avatar_path(&url, index);
            result.key = default_avatar_key(index);
            return media_asset_key_valid(result.key);
        }
    }
    if (part.media == ProfileMediaKind::member_guild || part.media == ProfileMediaKind::guild_icon ||
        part.media == ProfileMediaKind::decoration || part.media == ProfileMediaKind::badge)
        return false;
    if (main_avatar) {
        hash = p.avatar.view();
        if (!asset(hash)) return false;
        segment(&url, "avatars/", p.user_id);
        result.circular = true;
        animated = ui_guild_banner_animated_hash(hash);
    } else if (part.media == ProfileMediaKind::voice_avatar) {
        segment(&url, "avatars/", part.target);
        animated = ui_guild_banner_animated_hash(hash);
    } else if (part.media == ProfileMediaKind::peer_avatar || part.media == ProfileMediaKind::peer_guild) {
        const bool user = part.media == ProfileMediaKind::peer_avatar;
        if (part.source >= (user ? p.mutual_friends_count : p.mutual_guild_count)) return false;
        const auto& peer = user ? p.mutual_friends[part.source] : p.mutual_guilds[part.source];
        hash = peer.icon.view();
        if (!user && scene.state) {
            const auto* guild = chat_state_store_find_guild(*scene.state, peer.id);
            if (guild) hash = chat_state_store_guild_icon_hash(*guild);
        }
        if (!asset(hash)) return false;
        segment(&url, user ? utf8_literal("avatars/") : utf8_literal("icons/"), peer.id);
        // Masked to their own circle: the full profile lists them outside the
        // profile card that unmasked media is rounded to.
        result.circular = true;
        result.mask = result.rectangle;
        result.mask_radius = ui_rect_width(result.rectangle) * .5f;
        animated = ui_guild_banner_animated_hash(hash);
    } else if (part.media == ProfileMediaKind::avatar || part.media == ProfileMediaKind::banner) {
        const bool avatar = part.media == ProfileMediaKind::avatar;
        // Per-server avatar and banner fall back to the user's.
        const bool guild = avatar ? display.guild_avatar : display.guild_banner;
        hash = avatar ? display.avatar : display.banner;
        if (!asset(hash)) return false;
        if (guild) {
            member_path(&url, p.guild_id, p.user_id);
            append(&url, avatar ? utf8_literal("avatars/") : utf8_literal("banners/"));
        } else segment(&url, avatar ? utf8_literal("avatars/") : utf8_literal("banners/"), p.user_id);
        animated = ui_guild_banner_animated_hash(hash);
        result.circular = avatar;
        if (!avatar)
            format = animated ? (scene.banner_compatibility ? MediaAttachmentFormat::gif
                                                            : MediaAttachmentFormat::webp)
                              : MediaAttachmentFormat::png;
    } else return false;
    append(&url, hash);
    append(&url, format == MediaAttachmentFormat::png   ? ".png"
                 : format == MediaAttachmentFormat::gif ? ".gif"
                                                        : ".webp",
           format == MediaAttachmentFormat::png || format == MediaAttachmentFormat::gif ? 4u : 5u);
    // Every part is fetched at the smallest CDN size covering the width it is drawn at on this display
    // (a DPI change is a new key), within what its decoder and atlas page take.
    const bool animated_webp = animated && format == MediaAttachmentFormat::webp;
    const u32 limit = animated_webp                              ? kCdnAnimatedWebpSizeLimit
                      : part.media == ProfileMediaKind::banner ? kCdnBannerSizeLimit
                                                                 : kCdnSquareSizeLimit;
    append(&url, "?size=");
    id(&url, cdn_display_size(ui_rect_width(result.rectangle), scene.media_dpi, limit));
    if (animated_webp) append(&url, "&animated=true");
    result.key = profile_key(url, format, animated);
    // Clipped to the banner; the renderer rounds it with the card's mask
    // (profile_scene_card_mask), so its top corners follow the card's.
    if (part.media == ProfileMediaKind::banner)
        result.clip = ui_rect_intersection(result.clip, result.rectangle);
    return media_asset_key_valid(result.key);
}
bool profile_avatar_still_media(const ProfileScene& scene, float dips, ProfileMedia* out) noexcept {
    if (!scene.active || !scene.profile) return false;
    const auto& p = *scene.profile;
    const auto display = profile_display(p);
    ProfileMedia& result = start(out);
    auto& url = result.url;
    cdn_root(&url);
    if (!display.avatar.bytes) {
        // The CDN's default (embed) avatar, under the key every list shares.
        const u32 index = default_avatar_index(p.user_id);
        default_avatar_path(&url, index);
        result.key = default_avatar_key(index);
    } else {
        if (!asset(display.avatar)) return false;
        if (display.guild_avatar) {
            member_path(&url, p.guild_id, p.user_id);
            append(&url, "avatars/");
        } else segment(&url, "avatars/", p.user_id);
        append(&url, display.avatar);
        // A static WebP: the first frame of an animated avatar. The same URL and key as a still avatar drawn
        // at this size, so a still one is not fetched twice.
        append(&url, ".webp?size=");
        id(&url, cdn_display_size(dips, scene.media_dpi, kCdnSquareSizeLimit));
        result.key = profile_key(url, MediaAttachmentFormat::webp, false);
    }
    return media_asset_key_valid(result.key);
}
namespace {
// What each layer of a member row reads: the row, its node, its avatar's node and the user's global and server
// appearance records. member_media_cache_fill looks them up once for all the layers of the row.
struct MemberRowMedia {
    const MemberListRowWidget* row;
    const UiLayoutNode *node, *avatar;
    const UserAppearanceRecord *global, *guild;
};
bool member_row_media(const MemberListScene& s, u32 index, bool visible_only, MemberRowMedia* out) noexcept {
    if (!s.active || !s.users || !s.source || index >= s.count) return false;
    const auto& row = s.rows[index];
    if (!member_list_scene_row_resident(s, index) || row.kind != MemberListRowKind::member) return false;
    const auto* r = member_list_scene_layout_node(s, row.widget);
    const auto* avatar = member_list_scene_layout_node(s, row.avatar);
    if (!r || !avatar || (visible_only && !ui_rect_intersects(r->rectangle, s.viewport))) return false;
    *out = {&row, r, avatar, user_appearance_find(s.users->appearance, row.user_id),
            user_appearance_find(s.users->appearance, row.user_id, s.source->guild_id)};
    return true;
}
// One layer of member_media_resolve. `badge` is the row's member_list_badge_resolve when the caller holds it.
bool member_layer_media(const MemberListScene& s, u32 index, const MemberRowMedia& m, MemberMedia layer,
                        const UiBadgeWidget* badge, ProfileMedia* out) noexcept {
    (void)index;
    const auto& row = *m.row;
    const auto *r = m.node, *avatar = m.avatar;
    const auto *global = m.global, *guild = m.guild;
    ProfileMedia& result = start(out);
    result.clip = s.viewport;
    result.rectangle = avatar->rectangle;
    if (layer == MemberMedia::status_emoji) {
        // Custom (server) status emojis are removed.
        (void)global;
        (void)guild;
        return false;
    }
    // Nameplates, avatar decorations and server badges are removed: only a member's avatar resolves here.
    (void)badge;
    (void)r;
    if (layer != MemberMedia::avatar) return false;
    auto& url = result.url;
    cdn_root(&url);
    auto format = MediaAttachmentFormat::webp;
    bool animated = false;
    Utf8View hash{};
    // Only a per-guild avatar needs its own URL identity. Plain avatars use
    // the shared user-avatar key (member_plain_avatar_resolve), so the
    // timeline, DM rows and member list decode each avatar once.
    if (!guild || !guild->avatar.bytes || !s.source->guild_id) return false;
    hash = guild->avatar.view();
    if (!asset(hash)) return false;
    member_path(&url, s.source->guild_id, row.user_id);
    append(&url, "avatars/");
    append(&url, hash);
    append(&url, ".webp?size=64");
    animated = ui_guild_banner_animated_hash(hash);
    result.circular = true;
    if (animated && format == MediaAttachmentFormat::webp) append(&url, "&animated=true");
    result.key = profile_key(url, format, animated);
    return media_asset_key_valid(result.key);
}
// member_plain_avatar_resolve past its row checks. `guild` is the user's server appearance record (null outside a
// server).
bool member_plain_avatar(const MemberListScene& s, const MemberListRowWidget& row, const UiLayoutNode& avatar,
                         const UserAppearanceRecord* guild, AvatarMedia* out) noexcept {
    if (guild && guild->avatar.bytes) return false;
    const auto* user = user_store_find(*s.users, row.user_id);
    if (!user) return false;
    const Utf8View hash = user_store_avatar_hash(*user);
    MediaAssetKey key;
    if (!avatar_media_key(row.user_id, hash, &key)) return false;
    *out = {key, hash, avatar.rectangle, s.viewport};
    return true;
}
} // namespace
bool member_media_resolve(const MemberListScene& s, u32 index, MemberMedia layer, ProfileMedia* out) noexcept {
    MemberRowMedia m;
    return member_row_media(s, index, true, &m) && member_layer_media(s, index, m, layer, nullptr, out);
}
void member_media_cache_fill(const MemberListScene& s, u32 index, const UiBadgeWidget& badge, float dx, float dy,
                             MemberMediaCacheEntry* entry) noexcept {
    MemberRowMedia m;
    if (!member_row_media(s, index, false, &m)) return;
    ProfileMedia media; // member_layer_media sets it
    for (u32 layer = 0; layer < kMemberMediaLayerCount; ++layer) {
        if (!member_layer_media(s, index, m, static_cast<MemberMedia>(layer), &badge, &media)) continue;
        entry->layer_mask = static_cast<u8>(entry->layer_mask | (1u << layer));
        entry->circular_mask = static_cast<u8>(entry->circular_mask | (media.circular ? 1u << layer : 0u));
        entry->keys[layer] = media.key;
        entry->rectangles[layer] = member_media_offset(media.rectangle, dx, dy);
    }
    constexpr u32 avatar = static_cast<u32>(MemberMedia::avatar);
    AvatarMedia plain;
    if (!(entry->layer_mask & (1u << avatar)) &&
        member_plain_avatar(s, *m.row, *m.avatar, s.source->guild_id ? m.guild : nullptr, &plain)) {
        entry->plain_avatar = true;
        entry->layer_mask = static_cast<u8>(entry->layer_mask | (1u << avatar));
        entry->circular_mask = static_cast<u8>(entry->circular_mask | (1u << avatar));
        entry->keys[avatar] = plain.key;
        entry->rectangles[avatar] = member_media_offset(plain.rectangle, dx, dy);
    }
}
bool member_plain_avatar_resolve(const MemberListScene& s, u32 index, AvatarMedia* out) noexcept {
    if (!s.active || !s.users || !s.source || index >= s.count) return false;
    const auto& row = s.rows[index];
    if (!member_list_scene_row_resident(s, index) || row.kind != MemberListRowKind::member || !row.user_id)
        return false;
    const auto* avatar = member_list_scene_layout_node(s, row.avatar);
    if (!avatar || !ui_rect_intersects(avatar->rectangle, s.viewport)) return false;
    return member_plain_avatar(
        s, row, *avatar,
        s.source->guild_id ? user_appearance_find(s.users->appearance, row.user_id, s.source->guild_id) : nullptr,
        out);
}
bool member_plain_avatar_current(const MemberListScene& s, MediaAssetKey key) noexcept {
    const bool shared = is_default_avatar_key(key);
    if ((key.kind != MediaAssetKind::user_avatar && !shared) || !s.active) return false;
    return avatar_media_current(0, s.count, key, [&](u32 i, AvatarMedia* media) noexcept {
        return (shared || s.rows[i].user_id == key.id) && member_plain_avatar_resolve(s, i, media);
    });
}
// Profile effects are removed: no layer is ever resolved or fetched.
bool profile_effect_media_resolve(const ProfileScene&, u32, u64, ProfileMedia*) noexcept { return false; }
} // namespace maicord
