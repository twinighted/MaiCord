#pragma once

// MaiCord Mobile's hub: the rows of the MaiCord Hub page (src/app/settings/catalog.cpp) and the on-device mod
// switches and actions that need no plugin runtime (Android loads no plugin). Everything the message log keeps is in
// RAM: the keep store (src/app/plugins/keep.cpp) holds no file, and Clear RAM, the app's shutdown and the process's
// end erase it.
#include "maicord/core/base.hpp"
#include "maicord/core/slice.hpp"
#include "maicord/core/utf.hpp"

namespace maicord {
struct GatewayClientEvent;
enum class SettingBinding : u16;

namespace app_detail {

#if defined(__ANDROID__)
// Loads the saved switches (mod.bin in the app's files directory) and turns the keep hooks on; called once at start,
// after the data paths are set (application_preferences_initialize).
void application_mod_initialize() noexcept;
// Erases what the message log kept, at application_stop.
void application_mod_shutdown() noexcept;
// Before the event pump applies a Gateway event: deletions and edits of resident messages go into the RAM keep store.
void application_mod_gateway(const GatewayClientEvent&, ConstSlice<u8> payload) noexcept;
// Once per loop pass: puts kept tombstones back on the open channel's timeline, and drops them when the account changes.
void application_mod_poll() noexcept;
// The MaiCord Hub rows.
bool application_mod_toggle(SettingBinding, bool checked) noexcept;
bool application_mod_action(SettingBinding) noexcept;
bool application_mod_flag(SettingBinding) noexcept;
Utf8View application_mod_description(SettingBinding) noexcept;
// Clean tracking links on send (and save): rewrites the composer's text when a link carries tracking parameters.
bool application_mod_clean_composer_links() noexcept;
#endif

} // namespace app_detail
} // namespace maicord
