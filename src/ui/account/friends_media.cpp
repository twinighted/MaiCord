#include "maicord/ui/account/friends_media.hpp"
#include "maicord/ui/account/profile_media.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/media/core/asset.hpp"
#include "maicord/core/memory.hpp"

namespace maicord {
u32 friends_avatar_media_count(const UiFriendsScene& scene) noexcept {
    return ui_friends_scene_visible_count(scene);
}
bool friends_avatar_media_resolve(const UiFriendsScene& scene, const UserStore& users,
    u32 slot, AvatarMedia* output) noexcept {
    const u32 rows = ui_friends_scene_visible_count(scene);
    if (slot >= rows) return false;
    UiFriendsVisibleRow visible{};
    if (!ui_friends_scene_visible_row(scene, slot, &visible)) return false;
    const u64 user_id = visible.row.user_id;
    const UiRect avatar = visible.avatar, clip = visible.clip;
    if (!ui_rect_intersects(avatar, clip)) return false;
    const auto* user = user_store_find(users, user_id);
    if (!user) return false;
    const auto hash = user_store_avatar_hash(*user);
    MediaAssetKey key;
    // A malformed hash keeps the native placeholder; none shows the default avatar.
    if (!avatar_media_key(user->id, hash, &key)) return false;
    *output = {key, hash, avatar, clip};
    return true;
}
bool friends_avatar_media_current(const UiFriendsScene& scene, const UserStore& users,
    MediaAssetKey key) noexcept {
    if ((key.kind != MediaAssetKind::user_avatar && !is_default_avatar_key(key)) || !media_asset_key_valid(key)) return false;
    return avatar_media_current(0, friends_avatar_media_count(scene), key,
                                [&](u32 slot, AvatarMedia* media) noexcept {
                                    return friends_avatar_media_resolve(scene, users, slot, media);
                                });
}
FriendsAvatarMediaVisitResult friends_avatar_media_visit(const UiFriendsScene& scene,
    const UserStore& users, const FriendsAvatarMediaCallbacks& callbacks) noexcept {
    FriendsAvatarMediaVisitResult result{true, false};
    const u32 count = friends_avatar_media_count(scene);
    for (u32 i = 0; i < count; ++i) {
        AvatarMedia media{};
        if (!friends_avatar_media_resolve(scene, users, i, &media)) continue;
        const bool resident = callbacks.resident(callbacks.context, media.key);
        const bool animated = (media.key.flags & media_asset_flag_animated) != 0;
        const bool observed = animated && callbacks.observe_animation(callbacks.context, media.key);
        if (resident && (!animated || observed)) continue;
        bool stop = false;
        if (!callbacks.request(callbacks.context, media, animated && !observed, &stop)) { result.ok = false;return result; }
        if (stop) { result.stopped = true;return result; }
    }
    return result;
}
} // namespace maicord
