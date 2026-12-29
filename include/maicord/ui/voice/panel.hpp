#pragma once
#include "maicord/ui/core/geometry.hpp"
#include "maicord/ui/theme/theme.hpp"

namespace maicord {
struct PaintStream;

// Voice connection card floating above the account panel, plus the account
// panel's microphone button. Geometry here is shared by paint, text emission
// and input so all three agree.
enum class UiVoicePanelState : u8 { hidden, connecting, connected, failed };
enum class UiVoiceSignal : u8 { unknown, good, fair, poor };
enum class UiVoiceControl : u8 {
    none,
    mute,
    disconnect,
    channel
};
struct UiVoicePanelView {
    u64 guild_id, channel_id;
    UiVoicePanelState state;
    UiVoiceSignal signal;
    bool self_mute, self_deaf, server_mute, server_deaf, speaking;
    UiVoiceControl hovered, pressed;
};
inline constexpr float kUiVoicePanelHeight = 52, kUiVoicePanelGap = 8;
// Extra sidebar height reserved above the account panel while the card shows.
constexpr float ui_voice_panel_reserve(const UiVoicePanelView* view) noexcept {
    return view && view->state != UiVoicePanelState::hidden ? kUiVoicePanelHeight + kUiVoicePanelGap : 0;
}
UiRect ui_voice_panel_rectangle(const UiRect& footer) noexcept;
UiRect ui_voice_panel_disconnect(const UiRect& panel) noexcept;
UiRect ui_voice_panel_status_text(const UiRect& panel) noexcept;
UiRect ui_voice_panel_channel_text(const UiRect& panel) noexcept;
// Microphone button left of the settings button in the account panel.
UiRect ui_voice_account_button(const UiRect& footer, UiVoiceControl control) noexcept;
// Right edge reserved by the account panel buttons (settings included).
inline constexpr float kUiVoiceAccountButtonsWidth = 72;
UiVoiceControl ui_voice_hit(const UiRect& footer, const UiVoicePanelView& view, float x, float y) noexcept;
Color ui_voice_panel_status_color(const UiVoicePanelView& view, const Theme& theme) noexcept;
bool ui_voice_panel_paint(PaintStream* stream, const UiVoicePanelView& view, const UiRect& footer,
                          const Theme& theme) noexcept;
bool ui_voice_account_controls_paint(PaintStream* stream, const UiVoicePanelView& view, const UiRect& footer,
                                     const Theme& theme) noexcept;
// Avatars are removed: the account panel has no avatar slot. The empty rectangle sits at the panel's left edge so
// callers that offset text from its right keep their normal left inset instead of reserving avatar space.
constexpr UiRect ui_account_avatar_rectangle(UiRect footer) noexcept {
    const float middle = (footer.top + footer.bottom) * .5f;
    return {footer.left, middle, footer.left, middle};
}
// Speaking rings are removed (avatars are removed too): nothing is painted.
bool ui_account_speaking_ring_paint(PaintStream* stream, const UiVoicePanelView* view, const UiRect& avatar,
                                    const Theme& theme) noexcept;
} // namespace maicord
