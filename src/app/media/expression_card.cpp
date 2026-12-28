#include "expression_card.hpp"

namespace maicord::app_detail {
// The emoji and sticker popout is removed with stickers and server emoji.
void application_expression_card_pointer_down(UiPoint) noexcept {}
void application_expression_card_pointer_up(UiPoint) noexcept {}
bool application_expression_card_open(const MessageExpression&) noexcept { return false; }
void application_expression_card_close() noexcept {}
bool application_expression_card_shows(const MessageExpression&) noexcept { return false; }
bool application_expression_card_contains(UiPoint) noexcept { return false; }
bool application_expression_card_window_event(const WindowEvent&) noexcept { return false; }
void application_expression_card_synchronize(u64) noexcept {}
bool application_expression_card_pending(u64) noexcept { return false; }
bool application_expression_card_submit(u64, u64) noexcept { return false; }
bool application_expression_card_response(const RestClientResponse&, Utf8View) noexcept { return true; }
u32 application_expression_card_media(MediaAssetKey*, u32) noexcept { return 0; }
const GuildRecord* application_expression_card_guild() noexcept { return nullptr; }
void application_expression_card_release() noexcept {}
}
