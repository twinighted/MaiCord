#include "interaction_card.hpp"

namespace maicord::app_detail {
// Slash-command interaction cards are removed: no popout, no interaction-data request.
bool application_interaction_card_toggle(u64) noexcept { return false; }
void application_interaction_card_close() noexcept {}
void application_interaction_card_press() noexcept {}
bool application_interaction_card_target(u64, UiTooltipTarget*, UiTooltipStyle*) noexcept { return false; }
bool application_interaction_card_pending(u64) noexcept { return false; }
bool application_interaction_card_submit(u64, u64) noexcept { return false; }
bool application_interaction_card_response(const RestClientResponse&, Utf8View) noexcept { return true; }
}
