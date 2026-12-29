#pragma once
#include "maicord/app/net/rest_client.hpp"
#include "maicord/protocol/guild/community.hpp"
namespace maicord { struct GatewayClientEvent; }

namespace maicord::app_detail {
// Community features of a server: the rules form (membership screening) and
// onboarding questions on joining. Modals run in the shared settings-modal
// framework and are hosted by application_channel_overview like the server
// lifecycle modals; requests use the DETAILS lane through that host. The server
// tag popout's profile and join requests use this lane too.

// Gateway events are not used by the rules or onboarding modals.
void application_guild_community_gateway(const GatewayClientEvent&, ConstSlice<u8> payload) noexcept;

// Composer placeholder while gated; empty otherwise.
Utf8View application_guild_community_composer_notice() noexcept;
// A press in a gated composer opens the rules instead; true when consumed.
bool application_guild_community_composer_press() noexcept;
// After joining (invite flow) or selecting a server: rules or onboarding.
void application_guild_community_joined(u64 guild_id) noexcept;
// The server tag popout's requests on this lane: GET /guilds/{id}/profile and
// the join of a discoverable server; answers go to the guild card.
bool application_guild_community_profile(u64 guild_id) noexcept;
bool application_guild_community_join(u64 guild_id) noexcept;
// The Server Hub's requests on this lane (space_get, space_hydrate, consent_get). Their answers go to the hub.
bool application_guild_community_hub(GuildCommunityOperation op, u64 guild_id) noexcept;

bool application_guild_community_open_rules(u64 guild_id) noexcept;
bool application_guild_community_open_onboarding(u64 guild_id) noexcept;
void application_guild_community_frame() noexcept;

// Settings-modal host contract (see application_channel_overview).
bool application_guild_community_active() noexcept;
void application_guild_community_close(bool restore_focus = true) noexcept;
void application_guild_community_release() noexcept;
bool application_guild_community_synchronize() noexcept;
struct SettingsLayer;
SettingsLayer* application_guild_community_settings_layer() noexcept;
bool application_guild_community_submit(u64 now) noexcept;
bool application_guild_community_owns_response(u64 request_id) noexcept;
bool application_guild_community_response(const RestClientResponse&, Utf8View) noexcept;
u64 application_guild_community_next_wake() noexcept;
u64 application_guild_community_caret_wake() noexcept;

}
