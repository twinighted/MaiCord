#pragma once
#include "maicord/ui/widgets/button.hpp"
#include "maicord/ui/core/input_router.hpp"
#include "maicord/ui/chat/composer/message_composer_scene.hpp"

namespace maicord {
struct UiComposerVoiceView;
}

namespace maicord::app_detail {
// Voice message recording was removed. These no-op entry points remain for the
// shell and composer call sites that still reference the former composer
// recording flow; playback and display of received voice messages stay.

inline const UiComposerVoiceView* application_voice_message_view(u32, bool) noexcept { return nullptr; }
inline void application_voice_message_pointer(UiButtonPointerEvent, bool, bool) noexcept {}
inline bool application_voice_message_activate(MessageComposerControl) noexcept { return false; }
inline bool application_voice_message_bar_click() noexcept { return false; }
inline bool application_voice_message_input(UiInputKind, u32, bool) noexcept { return false; }
inline void application_voice_message_channel_changed(u64) noexcept {}
inline void application_voice_message_deactivated() noexcept {}
#if defined(MAICORD_TOUCH_SHELL)
inline void application_voice_message_leave() noexcept {}
#endif
inline bool application_voice_message_pump() noexcept { return true; }
inline u32 application_voice_message_wait_timeout(u64) noexcept { return 0; }
inline Utf8View application_voice_message_notice(bool* error) noexcept {
    if (error) *error = false;
    return {};
}
inline void application_voice_message_release() noexcept {}
}
