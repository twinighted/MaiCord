#pragma once
#include "catalog.hpp"
#include "maicord/ui/core/input_router.hpp"
#include "maicord/ui/settings/scene.hpp"

namespace maicord::app_detail {
// Custom keybinds are removed. The hooks stay as no-ops while the settings catalog drops the Keybinds page.
inline void application_keybinds_settings_visible(bool) noexcept {}
inline bool application_keybinds_settings_project(SettingBinding, UiSettingsControl*) noexcept { return true; }
inline u32 application_keybinds_settings_list(SettingBinding, Slice<UiSettingsControl>,
                                              Slice<UiSettingsControlPresentation>) noexcept { return 0; }
inline bool application_keybinds_settings_activate(SettingBinding) noexcept { return false; }
inline bool application_keybinds_settings_activate_row(u64, u32) noexcept { return false; }
inline bool application_keybinds_settings_row(u64) noexcept { return false; }
inline bool application_keybinds_settings_capture(UiInputKind, u32) noexcept { return false; }
inline bool application_keybinds_settings_recording() noexcept { return false; }
inline constexpr u32 kKeybindsSettingsBankCapacity = 0;
inline void application_keybinds_settings_bank(UiSettingsControl**, UiSettingsControlPresentation**) noexcept {}
}
