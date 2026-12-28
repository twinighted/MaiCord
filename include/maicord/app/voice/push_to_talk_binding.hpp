#pragma once

#include "maicord/app/voice/audio_settings.hpp"

namespace maicord {

// Keybinds are removed: push to talk no longer binds a global key.
inline void voice_push_to_talk_binding_update(bool, VoiceInputMode, u8) noexcept {}

}
