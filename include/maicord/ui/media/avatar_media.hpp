#pragma once

#include "maicord/media/core/asset.hpp"
#include "maicord/model/chat/asset_hash.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/ui/core/geometry.hpp"

namespace maicord {

// One borrowed visible avatar candidate: the shared user-avatar identity, the
// hash it came from (still owned by the scene or user store) and its placement.
// No name, image or hash bank is retained.
struct AvatarMedia {
    MediaAssetKey key;
    Utf8View hash;
    UiRect rectangle, clip;
};
static_assert(sizeof(AvatarMedia) <= 80);

// The CDN's default avatars: six pictures, picked by (user id >> 22) % 6 for every account on the username
// system. Each is fetched by URL from the CDN (nothing is bundled) under one shared key, so every surface that
// shows a user without an avatar, the profile card and Settings included, draws the same atlas entry.
inline constexpr u32 kDefaultAvatarCount = 6;
inline constexpr u32 kDefaultAvatarPathBytes = 19;
inline constexpr u64 kDefaultAvatarKeyBase = 0xD3FA17A800000000ull;

constexpr u32 default_avatar_index(u64 user_id) noexcept {
    return static_cast<u32>((user_id >> 22) % kDefaultAvatarCount);
}

constexpr MediaAssetKey default_avatar_key(u32 index) noexcept {
    MediaAssetKey key = media_asset_embed(kDefaultAvatarKeyBase + index, 1, 0, MediaEmbedResource::image,
                                          MediaAttachmentFormat::png, false, MediaResolutionTier::px512);
    key.kind = MediaAssetKind::profile_image;
    return key;
}

constexpr bool is_default_avatar_key(const MediaAssetKey& key) noexcept {
    return key.kind == MediaAssetKind::profile_image && key.id - kDefaultAvatarKeyBase < kDefaultAvatarCount;
}

// "embed/avatars/N.png": the path of a default avatar under https://cdn.discordapp.com/.
inline void default_avatar_path(u32 index, char (&path)[kDefaultAvatarPathBytes]) noexcept {
    static constexpr char head[] = "embed/avatars/";
    static constexpr char tail[] = ".png";
    u32 at = 0;
    for (char byte : head)
        if (byte) path[at++] = byte;
    path[at++] = static_cast<char>('0' + index);
    for (char byte : tail)
        if (byte) path[at++] = byte;
}

// One shared no-avatar predicate: user avatars, group DM icons (channel_icon) and default avatar
// pictures are removed throughout the client, so no layer fetches, decodes, places or draws them.
constexpr bool avatar_media_removed() noexcept { return true; }
constexpr bool avatar_media_removed(const MediaAssetKey& key) noexcept {
    return key.kind == MediaAssetKind::user_avatar || key.kind == MediaAssetKind::channel_icon ||
           is_default_avatar_key(key);
}

// User avatars are removed: no avatar key or placement resolves, so no avatar image is drawn, fetched or
// decoded. Callers keep their fields for compatibility.
__forceinline MediaAssetKey user_avatar_key(u64, const Utf8View&) noexcept { return MediaAssetKey{}; }

__forceinline bool avatar_media_key(u64, const Utf8View&, MediaAssetKey* key) noexcept {
    if (key) *key = MediaAssetKey{};
    return !avatar_media_removed();
}
__forceinline bool avatar_media_place(u64, const Utf8View&, const UiRect&, const UiRect&, AvatarMedia*) noexcept {
    return !avatar_media_removed();
}

// Whether resolve(slot, &media) admits `key` for a slot in [first, end).
template <class Resolve>
inline bool avatar_media_current(u32 first, u32 end, MediaAssetKey key, Resolve resolve) noexcept {
    for (u32 slot = first; slot < end; ++slot) {
        AvatarMedia media;
        if (resolve(slot, &media) && media_asset_key_equal(media.key, key)) return true;
    }
    return false;
}

} // namespace maicord
