#include "gif_favorite_star.hpp"

namespace maicord::app_detail {
// The GIF favorite star is removed with GIFs.
void application_gif_favorite_star_synchronize() noexcept {}
bool application_gif_favorite_star_target(float, float) noexcept { return false; }
bool application_gif_favorite_star_press(float, float) noexcept { return false; }
#if defined(MAICORD_TOUCH_SHELL)
bool application_gif_favorite_viewer_press() noexcept { return false; }
#endif
}
