#include "maicord/ui/account/friends_media.hpp"
#include "maicord/ui/account/profile_media.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/media/core/asset.hpp"
#include "maicord/core/memory.hpp"

namespace maicord {
// User avatars are removed: no friends row or Active Now slot resolves an avatar image.
u32 friends_avatar_media_count(const UiFriendsScene&) noexcept { return 0; }
bool friends_avatar_media_resolve(const UiFriendsScene&, const UserStore&, u32, AvatarMedia*) noexcept {
    return false;
}
bool friends_avatar_media_current(const UiFriendsScene&, const UserStore&, MediaAssetKey) noexcept {
    return false;
}
FriendsAvatarMediaVisitResult friends_avatar_media_visit(const UiFriendsScene&, const UserStore&,
    const FriendsAvatarMediaCallbacks&) noexcept {
    return {true, false};
}
} // namespace maicord
