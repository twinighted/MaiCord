#include "gif_favorites.hpp"

namespace maicord::app_detail {
// GIF favorites are removed with GIFs: no saved fetch, view, state or mutation.
bool application_gif_favorites_open() noexcept { return false; }
void application_gif_favorites_set_visible(bool) noexcept {}
void application_gif_favorites_set_hovered(bool) noexcept {}
void application_gif_favorites_release() noexcept {}
ApplicationGifFavoritesView application_gif_favorites_view() noexcept { return {}; }
ApplicationGifFavoriteState application_gif_favorites_state(Utf8View) noexcept { return {}; }
bool application_gif_favorites_toggle(Utf8View, Utf8View, u32, u32, GifFavoriteFormat) noexcept { return false; }
void application_gif_favorites_synchronize() noexcept {}
}
