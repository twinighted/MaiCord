#include "maicord/model/guild/channel_settings_model.hpp"
#include "../../support/model_store_fixtures.hpp"
#include "maicord/model/guild/ban_store.hpp"
#include "maicord/model/guild/settings_model.hpp"
#include "maicord/model/guild/member_moderation.hpp"
#include "maicord/model/guild/member_store.hpp"
#include "maicord/model/guild/permission_grid.hpp"
#include "maicord/model/chat/message_draft_store.hpp"
#include "maicord/model/chat/message_store.hpp"
#include "maicord/protocol/guild/assets.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/model/guild/detail_store.hpp"
#include "../../support/test_check.hpp"

namespace maicord {
namespace guild_settings_test {

constexpr u64 kGuild = 100, kOwner = 1, kSelf = 7, kChannel = 500, kCategory = 501;
constexpr u64 kRoleTop = 10, kRoleSelf = 11, kRoleMid = 12, kRoleLow = 13, kRoleBot = 14;

struct Model {
    ChatStateStore state;
    GuildRecord guilds[2];
    ChannelRecord channels[8];
    RoleRecord roles[16];
    PermissionOverwriteRecord overwrites[16];
    u16 guild_order[2], channel_order[8];
    u8 names[4096];
};
Model model;

bool add_role(u64 id, PermissionSet permissions, u32 position, bool managed = false) noexcept {
    RoleInput input{id, kGuild, permissions, utf8_literal("role"), position};
    input.managed = managed;
    return chat_state_store_upsert_role(&model.state, input);
}

// Self holds kRoleSelf with the given permissions, below kRoleTop and above the rest.
bool build(u64 owner, PermissionSet self_permissions) noexcept {
    clear_bytes(&model, sizeof(model));
    auto& state = model.state;
    if (!chat_state_store_initialize(&state, {model.guilds, 2}, {model.guild_order, 2}, {model.channels, 8},
                                        {model.channel_order, 8}, {model.names, sizeof(model.names)}) ||
        !chat_state_store_bind_permissions(&state, {model.roles, 16}, {model.overwrites, 16}))
        return false;
    state.self_user_id = kSelf;
    state.self_mfa = SelfMfaState::enabled;
    if (!chat_state_store_upsert_guild(&state, {kGuild, utf8_literal("Guild"), GuildMutationKind::create, owner})
             .ok() ||
        !chat_state_store_upsert_channel(&state, {kCategory, kGuild, 0, utf8_literal("cat"), 0, 0, 4}).ok() ||
        !chat_state_store_upsert_channel(&state, {kChannel, kGuild, kCategory, utf8_literal("chat"), 1, 0, 0})
             .ok() ||
        !add_role(kGuild, kPermissionViewChannel | kPermissionSendMessages, 0) || !add_role(kRoleTop, 0, 9) ||
        !add_role(kRoleSelf, self_permissions, 6) || !add_role(kRoleMid, kPermissionAttachFiles, 4) ||
        !add_role(kRoleLow, 0, 2) || !add_role(kRoleBot, 0, 3, true))
        return false;
    const u64 self_roles[] = {kRoleSelf};
    if (!chat_state_store_set_self_roles(&state, kGuild, owner, kSelf, {self_roles, 1})) return false;
    chat_state_store_recompute_guild_permissions(&state, kGuild);
    return true;
}

bool body_equals(const GuildAdminRequest& request, const char* expected) noexcept {
    if (!guild_admin_request_valid(request)) return false;
    u8 body[4096];
    const auto written = guild_admin_write_body(request, {body, sizeof(body)});
    u32 length = 0;
    while (expected[length]) ++length;
    return written.ok() && written.bytes == length && bytes_equal(body, expected, length);
}

// The profile PATCH body of a draft, exactly.
bool profile_body(const GuildServerProfileDraft& draft, Utf8View icon_uri, const char* expected,
                  Utf8View custom_banner_uri = {}) noexcept {
    GuildServerProfileTraitWrite traits[kGuildAdminProfileTraits];
    GuildServerProfileWrite write{};
    if (!guild_server_profile_write(draft, icon_uri, custom_banner_uri, model.state, kGuild, {traits, 5}, &write))
        return false;
    GuildSettingsPatch patch{};
    patch.fields = guild_settings_patch_profile;
    patch.profile = &write;
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::profile_update;
    request.guild_id = kGuild;
    request.guild = &patch;
    return body_equals(request, expected);
}

void test_server_profile() noexcept {
    check(build(kSelf, 0), "server profile: owner fixture");
    // A GET /guilds/{g}/profile reply: unknown members ignored, a trait at
    // position 7 dropped, the description key absent.
    constexpr char body[] =
        R"({"id":"100","name":"Guild","icon_hash":"0123456789abcdef0123456789abcdef","custom_banner_hash":null,)"
        R"("brand_color_primary":"","visibility":3,"online_count":4,"member_count":9,"features":["DISCOVERABLE"],)"
        R"("traits":[{"label":"Chill","position":1,"emoji_id":null,"emoji_name":"fire","emoji_animated":null},)"
        R"({"label":"Gone","position":0,"emoji_id":"777","emoji_name":"pepe","emoji_animated":true},)"
        R"({"label":"Late","position":7}],"game_application_ids":["555","556"],"tag":"ABCD"})";
    u32 scratch[512];
    GuildAdminProfile profile{};
    check(guild_admin_decode_profile(utf8_literal(body), {scratch, 512}, &profile).ok() && profile.name_known &&
              profile.icon_known && profile.icon_bytes == 32 && profile.custom_banner_known &&
              !profile.custom_banner_bytes && !profile.brand_color_bytes && profile.visibility_known &&
              profile.visibility == 3 && profile.discoverable && profile.game_count == 2 &&
              profile.traits[1].label_bytes == 5 && profile.traits[0].emoji_id == 777 && !profile.traits[2].label_bytes &&
              !profile.description_bytes,
          "server profile: the read keeps the hashes, key presence, traits by position and games");
    auto base = guild_server_profile_draft(profile), draft = base;
    // Unchanged: all eight fields, the icon as its hash, the unknown custom
    // emoji left out and the unicode one kept by name.
    check(guild_server_profile_equal(base, draft) &&
              profile_body(draft, {},
                           R"({"name":"Guild","description":"","icon":"0123456789abcdef0123456789abcdef",)"
                           R"("custom_banner":null,"visibility":3,"brand_color_primary":null,)"
                           R"("traits":[{"label":"Gone","position":0},{"label":"Chill","position":1,)"
                           R"("emoji_name":"fire"}],"game_application_ids":["555","556"]})"),
          "server profile: an unchanged save resends the icon hash and every field in the official order");
    draft.icon = GuildProfileImageEdit::replace;
    check(!guild_server_profile_equal(base, draft) &&
              profile_body(draft, utf8_literal("data:image/png;base64,iVBORw0KGgo="),
                           R"({"name":"Guild","description":"","icon":"data:image/png;base64,iVBORw0KGgo=",)"
                           R"("custom_banner":null,"visibility":3,"brand_color_primary":null,)"
                           R"("traits":[{"label":"Gone","position":0},{"label":"Chill","position":1,)"
                           R"("emoji_name":"fire"}],"game_application_ids":["555","556"]})") &&
              !profile_body(draft, {}, ""),
          "server profile: a new icon is its PNG data URI; without one the save is refused");
    draft.icon = GuildProfileImageEdit::remove;
    copy_bytes(draft.profile.description, "Hi\nthere", 8);
    draft.profile.description_bytes = 8;
    guild_server_profile_set_private(&draft, base.profile, true);
    guild_server_profile_set_banner_choice(&draft, 6);
    check(guild_server_profile_private(draft) && guild_server_profile_banner_choice(draft) == 6 &&
              profile_body(draft, {},
                           R"({"name":"Guild","description":"Hi\nthere","icon":null,"custom_banner":null,)"
                           R"("visibility":2,"brand_color_primary":"#029FFC",)"
                           R"("traits":[{"label":"Gone","position":0},{"label":"Chill","position":1,)"
                           R"("emoji_name":"fire"}],"game_application_ids":["555","556"]})"),
          "server profile: removal sends null, private sends RESTRICTED and a swatch its preset colour");
    guild_server_profile_set_private(&draft, base.profile, false);
    check(draft.profile.visibility == 3 && !guild_server_profile_private(draft),
          "server profile: turning privacy off restores the stored public-with-recruitment kind");
    // A new custom banner (the Discoverable upload tile) travels as its data URI; a swatch removes it again.
    draft = base;
    guild_server_profile_set_custom_banner(&draft);
    GuildServerProfileTraitWrite banner_traits[kGuildAdminProfileTraits];
    GuildServerProfileWrite banner_write{};
    const Utf8View banner_uri = utf8_literal("data:image/png;base64,iVBORw0KGgo=");
    const bool uploaded =
        guild_server_profile_banner_choice(draft) == ~0u && !guild_server_profile_equal(base, draft) &&
        guild_server_profile_write(draft, {}, banner_uri, model.state, kGuild, {banner_traits, 5}, &banner_write) &&
        (banner_write.fields & guild_profile_write_custom_banner) &&
        bytes_equal(banner_write.custom_banner.data, banner_uri.data, banner_uri.bytes) &&
        banner_write.custom_banner.bytes == banner_uri.bytes &&
        !guild_server_profile_write(draft, {}, {}, model.state, kGuild, {banner_traits, 5}, &banner_write);
    guild_server_profile_set_banner_choice(&draft, 8);
    check(uploaded && draft.custom_banner == GuildProfileImageEdit::keep && guild_server_profile_banner_choice(draft) == 8 &&
              guild_server_profile_write(draft, {}, {}, model.state, kGuild, {banner_traits, 5}, &banner_write) &&
              (banner_write.fields & guild_profile_write_custom_banner) && !banner_write.custom_banner.bytes,
          "server profile: an uploaded banner is sent as its data URI and a preset swatch sends it as null");
    draft = base;
    draft.profile.name_bytes = 1;
    check(!profile_body(draft, {}, ""), "server profile: one-character names are refused");
    // A minimal reply: no description, icon, banner, visibility or traits keys.
    GuildAdminProfile minimal{};
    check(guild_admin_decode_profile(utf8_literal(R"({"id":"100","name":"Guild"})"), {scratch, 512}, &minimal).ok() &&
              profile_body(guild_server_profile_draft(minimal), {},
                           R"({"name":"Guild","description":"","brand_color_primary":null,"traits":[],)"
                           R"("game_application_ids":[]})"),
          "server profile: absent keys stay absent; description, colour, traits and games are always sent");
    check(!guild_admin_decode_profile(utf8_literal(R"({"name":"a","name":"b"})"), {scratch, 512}, &minimal).ok(),
          "server profile: duplicate keys are refused");
    check(profile.online_count == 4 && profile.member_count == 9 && profile.traits[0].emoji_animated &&
              !profile.traits[1].emoji_animated,
          "server profile: the read keeps the online and member counts and a trait emoji's animation");
    draft = base;
    // A label is cut at 24 characters; an emoji replaces the stored custom one; a cleared slot saves nothing.
    const bool label = guild_server_profile_set_trait_label(&draft, 2, utf8_literal("abcdefghijklmnopqrstuvwxyz")) &&
                       draft.profile.traits[2].label_bytes == 24;
    const bool emoji = guild_server_profile_set_trait_emoji(&draft, 0, utf8_literal("video_game")) &&
                       !draft.profile.traits[0].emoji_id && draft.profile.traits[0].emoji_name_bytes == 10;
    guild_server_profile_clear_trait(&draft, 1);
    check(label && emoji && !guild_server_profile_equal(base, draft) && !draft.profile.traits[1].label_bytes &&
              profile_body(draft, {},
                           R"({"name":"Guild","description":"","icon":"0123456789abcdef0123456789abcdef",)"
                           R"("custom_banner":null,"visibility":3,"brand_color_primary":null,)"
                           R"("traits":[{"label":"Gone","position":0,"emoji_name":"video_game"},)"
                           R"({"label":"abcdefghijklmnopqrstuvwx","position":2}],"game_application_ids":["555","556"]})"),
          "server profile: traits keep their slots, a cut label, a standard emoji by name and drop cleared ones");
    draft = base;
    // Games toggle in and out in the order chosen, at most 20.
    const bool removed = guild_server_profile_toggle_game(&draft, 555) && draft.profile.game_count == 1 &&
                         draft.profile.game_application_ids[0] == 556 && !guild_server_profile_has_game(draft, 555);
    const bool added = guild_server_profile_toggle_game(&draft, 557) && guild_server_profile_has_game(draft, 557) &&
                       draft.profile.game_application_ids[1] == 557;
    for (u64 id = 600; draft.profile.game_count < kGuildAdminProfileGameMaximum; ++id)
        guild_server_profile_toggle_game(&draft, id);
    check(removed && added && !guild_server_profile_equal(base, draft) &&
              !guild_server_profile_toggle_game(&draft, 999) && !guild_server_profile_toggle_game(&draft, 0) &&
              draft.profile.game_count == kGuildAdminProfileGameMaximum,
          "server profile: games toggle in order and stop at 20");
}

void test_overrides() noexcept {
    PermissionSet allow = 0, deny = 0;
    permission_tri_set(&allow, &deny, kPermissionSendMessages, PermissionTriState::deny);
    permission_tri_set(&allow, &deny, kPermissionAttachFiles, PermissionTriState::allow);
    check(deny == kPermissionSendMessages && allow == kPermissionAttachFiles &&
              permission_tri_get(allow, deny, kPermissionSendMessages) == PermissionTriState::deny &&
              permission_tri_get(allow, deny, kPermissionEmbedLinks) == PermissionTriState::neutral,
          "overrides: tri-state values map to allow and deny bits");
    permission_tri_set(&allow, &deny, kPermissionSendMessages, PermissionTriState::allow);
    permission_tri_set(&allow, &deny, kPermissionAttachFiles, PermissionTriState::neutral);
    check(allow == kPermissionSendMessages && deny == 0 &&
              permission_tri_get(kPermissionSendMessages, kPermissionSendMessages, kPermissionSendMessages) ==
                  PermissionTriState::allow,
          "overrides: switching state clears the opposite bit; malformed pairs read as allow");
    check(build(kOwner, kPermissionManageRoles), "overrides: fixture builds");
    const PermissionOverwriteRecord everyone{kGuild, 0, kPermissionSendMessages, 0};
    chat_state_store_append_channel_overwrite(&model.state, kChannel, everyone);
    const auto* channel = chat_state_store_find_channel(model.state, kChannel);
    const auto stored = chat_state_store_channel_overwrites(model.state, *channel);
    static PermissionOverwriteDraft draft;
    check(permission_overwrite_draft_load(&draft, stored) && permission_overwrite_draft_equal(draft, stored) &&
              permission_overwrite_draft_add(&draft, kRoleMid, 0) && !permission_overwrite_draft_add(&draft, kRoleMid, 0) &&
              !permission_overwrite_draft_equal(draft, stored) &&
              permission_overwrite_draft_set(&draft, kRoleMid, kPermissionAttachFiles, PermissionTriState::allow) &&
              permission_overwrite_draft_set(&draft, kGuild, kPermissionSendMessages, PermissionTriState::neutral),
          "overrides: drafts add targets once and edit their bits");
    PermissionOverwriteWrite writes[4];
    ChannelPatch patch{};
    patch.fields = channel_patch_overwrites;
    patch.overwrites = {writes, permission_overwrite_draft_write(draft, {writes, 4})};
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::channel_update;
    request.channel_id = kChannel;
    request.channel = &patch;
    check(patch.overwrites.count == 2 &&
              body_equals(request, R"({"permission_overwrites":[{"id":"100","type":0,"allow":"0","deny":"0"},)"
                                   R"({"id":"12","type":0,"allow":"32768","deny":"0"}]})"),
          "overrides: the channel PATCH replaces the full override list");
    check(permission_overwrite_draft_remove(&draft, kRoleMid) && permission_overwrite_draft_find(draft, kRoleMid) == ~0u,
          "overrides: removal is handled");
    u32 voice = 0, text = 0, guild_only = 0;
    const auto entries = permission_grid_entries();
    for (u32 i = 0; i < entries.count; ++i) {
        const auto& entry = entries[i];
        voice += permission_grid_applies(entry, permission_grid_channel_scope(2));
        text += permission_grid_applies(entry, permission_grid_channel_scope(0));
        guild_only += entry.scopes == permission_scope_guild;
    }
    const auto& view = permission_grid_entries()[0];
    check(voice && text && guild_only >= 10 && permission_grid_channel_scope(4) == permission_scope_channels &&
              utf8_equal(permission_grid_label(view, permission_scope_text), utf8_literal("View channel")) &&
              utf8_equal(permission_grid_label(view, permission_scope_guild), utf8_literal("View channels")),
          "overrides: the grid filters by channel type and renames channel-level entries");
}

void test_channel_and_bans() noexcept {
    ChannelSettingsDraft voice{};
    check(channel_settings_decode(
              utf8_literal(R"({"id":"9","guild_id":"100","type":2,"name":"Lounge","parent_id":null,"bitrate":64000,)"
                           R"("user_limit":5,"rate_limit_per_user":0,"nsfw":false,"permission_overwrites":[]})"),
              &voice) &&
              voice.bitrate == 64'000 && voice.user_limit == 5 && voice.type == 2 && voice.name_bytes == 6,
          "channel: voice details decode");
    ChannelSettingsDraft rejected = voice;
    check(!channel_settings_decode(utf8_literal(R"({"id":"9","guild_id":"100","type":0,"name":"text"})"), &rejected) &&
              rejected.bitrate == 64'000,
          "channel: text channels stay with the overview controller");
    auto draft = voice;
    draft.bitrate = 96'000;
    draft.user_limit = 0;
    ChannelPatch patch{};
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::channel_update;
    request.channel_id = 9;
    request.channel = &patch;
    check(channel_settings_patch(voice, draft, &patch) && body_equals(request, R"({"bitrate":96000,"user_limit":0})"),
          "channel: voice patch carries bitrate and limit");
    draft.user_limit = 100;
    check(!channel_settings_patch(voice, draft, &patch), "channel: user limits above 99 are refused");

    static GuildBanRecord records[4];
    GuildBanStore store{};
    GuildAdminBan page[2]{};
    page[0].user.id = 20;
    page[1].user.id = 30;
    check(guild_ban_store_bind(&store, {records, 4}) && (guild_ban_store_reset(&store, kGuild), true) &&
              guild_ban_store_append_page(&store, kGuild, {page, 2}, true) && store.complete &&
              guild_ban_store_apply_add(&store, kGuild, 25, utf8_literal("late")) &&
              guild_ban_store_apply_remove(&store, kGuild, 20) && store.count == 2 && store.records[0].user_id == 25 &&
              !guild_ban_store_apply_add(&store, 999, 40, {}),
          "bans: gateway additions and removals update the cached list in order");
}

void test_expressions_and_safety() noexcept {
    check(guild_emoji_slots(0, 0) == 50 && guild_emoji_slots(1, 0) == 100 && guild_emoji_slots(2, 0) == 150 &&
              guild_emoji_slots(3, 0) == 250 && guild_emoji_slots(0, guild_feature_more_emoji) == 200 &&
              guild_emoji_slots(3, guild_feature_more_emoji) == 250 && guild_emoji_slots(9, 0) == 250,
          "expressions: emoji slots follow the boost tier and MORE_EMOJI");
    check(guild_sticker_slots(0, 0) == 5 && guild_sticker_slots(1, 0) == 15 && guild_sticker_slots(2, 0) == 30 &&
              guild_sticker_slots(3, 0) == 60 && guild_sticker_slots(3, guild_feature_more_stickers) == 120 &&
              guild_sticker_slots(2, guild_feature_more_stickers) == 30,
          "expressions: sticker slots follow the boost tier; MORE_STICKERS applies at tier 3");
    check(!guild_role_icons_available(1, 0) && guild_role_icons_available(0, guild_feature_role_icons),
          "expressions: role icons unlock by tier or feature");
    char name[kGuildEmojiNameMaximum];
    const auto suggest = [&](Utf8View file, Utf8View expected) noexcept {
        const u32 bytes = guild_emoji_name_from_filename(file, {name, sizeof(name)});
        return utf8_equal({name, bytes}, expected) && guild_emoji_name_valid({name, bytes});
    };
    check(suggest(utf8_literal("C:\\pics\\party parrot.v2.gif"), utf8_literal("party_parrot_v2")) &&
              suggest(utf8_literal("x.png"), utf8_literal("x_")) &&
              suggest(utf8_literal("\xC3\xA9t\xC3\xA9.png"), utf8_literal("_t_")) &&
              suggest(utf8_literal("abcdefghijklmnopqrstuvwxyz0123456789.png"),
                      utf8_literal("abcdefghijklmnopqrstuvwxyz012345")),
          "expressions: emoji names come from file names with invalid characters replaced and bounds applied");
    check(build(kSelf, 0), "safety: fixture builds");
    GuildSettings settings{};
    settings.known = guild_settings_mfa_level | guild_settings_verification_level | guild_settings_explicit_content_filter;
    settings.mfa_level = 1;
    settings.verification_level = 2;
    settings.explicit_content_filter = 1;
    check(chat_state_store_set_guild_settings(&model.state, kGuild, settings), "safety: settings apply");
    const auto base = guild_safety_from_state(model.state, kGuild);
    auto draft = base;
    GuildSettingsPatch patch{};
    check(base.verification_level == 2 && base.explicit_content_filter == 1 && base.mfa_level == 1 &&
              !guild_safety_patch(base, draft, &patch),
          "safety: the draft mirrors the stored levels and an unchanged draft has no patch");
    draft.verification_level = 4;
    draft.explicit_content_filter = 2;
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::guild_update;
    request.guild_id = kGuild;
    request.guild = &patch;
    check(guild_safety_patch(base, draft, &patch) && !guild_safety_equal(base, draft) &&
              body_equals(request, R"({"verification_level":4,"explicit_content_filter":2})"),
          "safety: verification and filter changes serialize as one guild PATCH");
    draft = base;
    draft.mfa_level = 0;
    check(!guild_safety_patch(base, draft, &patch) && !guild_safety_equal(base, draft),
          "safety: a 2FA-only change is not part of the guild PATCH");
    draft.verification_level = 5;
    check(!guild_safety_patch(base, draft, &patch), "safety: out-of-range levels are refused");
    check(guild_delete_confirmed(utf8_literal("  My Server "), utf8_literal("My Server")) &&
              !guild_delete_confirmed(utf8_literal("my server"), utf8_literal("My Server")) &&
              !guild_delete_confirmed(utf8_literal("My Serve"), utf8_literal("My Server")) &&
              !guild_delete_confirmed({}, {}),
          "delete: the confirmation needs the exact server name");
}

// Synthetic details: flags 0x880 (two bits the page never shows) and four
// names, one of them unknown, in server order.
struct Details {
    GuildDetailStore store;
    GuildDetailRecord records[2];
    char text[1024];
};
Details details;
constexpr u8 kNames[] = "\x04" "NEWS" "\x09" "COMMUNITY" "\x1E" "ACTIVITY_FEED_DISABLED_BY_USER" "\x0E"
                        "FUTURE_FEATURE";

bool engagement_fixture(u64 owner, PermissionSet permissions, u32 member_count) noexcept {
    if (!build(owner, permissions)) return false;
    clear_bytes(&details, sizeof(details));
    if (!guild_detail_store_bind(&details.store, {details.records, 2}, {details.text, sizeof(details.text)}))
        return false;
    GuildDetailInput input{};
    input.guild_id = kGuild;
    input.details.known = static_cast<u16>(guild_detail_all & ~guild_detail_member_count);
    if (member_count) {
        input.details.known = guild_detail_all;
        input.details.member_count = member_count;
    }
    input.details.system_channel_flags = 0x880;
    input.feature_names = {kNames, sizeof(kNames) - 1};
    input.details.feature_count = 4;
    input.keep_feature_names = true;
    GuildSettings settings{};
    settings.known = guild_settings_system_channel | guild_settings_afk_timeout;
    settings.system_channel_id = kChannel;
    settings.afk_timeout_seconds = 900;
    return guild_detail_store_apply(&details.store, input) &&
           chat_state_store_set_guild_settings(&model.state, kGuild, settings);
}

bool engagement_body(const GuildEngagementDraft& base, const GuildEngagementDraft& draft, const char* expected) noexcept {
    const auto* record = guild_detail_store_find(details.store, kGuild);
    u8 names[512];
    GuildSettingsPatch patch{};
    if (!record || !guild_engagement_patch(base, draft, guild_detail_store_feature_names(details.store, *record),
                                           record->feature_count, {names, sizeof(names)}, &patch))
        return false;
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::guild_update;
    request.guild_id = kGuild;
    request.guild = &patch;
    return body_equals(request, expected);
}

void test_engagement() noexcept {
    check(engagement_fixture(kOwner, kPermissionManageGuild, 9'999), "engagement: fixture builds");
    const auto base = guild_engagement_from_state(model.state, details.store, kGuild);
    auto draft = base;
    check(base.system_channel_id == kChannel && base.afk_timeout_seconds == 900 && base.system_channel_flags == 0x880 &&
              (base.features & guild_feature_activity_feed_disabled) && guild_engagement_equal(base, draft) &&
              guild_engagement_next_step(base, draft, false) == GuildEngagementStep::none,
          "engagement: the draft mirrors the gateway settings and details; nothing to save");
    check(guild_engagement_message_enabled(draft, guild_system_suppress_join), "engagement: a clear bit reads as send");
    guild_engagement_set_message(&draft, guild_system_suppress_join, false);
    check(draft.system_channel_flags == 0x881 && !guild_engagement_message_enabled(draft, guild_system_suppress_join),
          "engagement: turning one message off sets only its suppress bit (0x880 to 0x881)");
    check(engagement_body(base, draft,
                          R"({"afk_channel_id":null,"afk_timeout":900,"system_channel_id":"500",)"
                          R"("default_message_notifications":0,"system_channel_flags":2177})"),
          "engagement: the PATCH sends all five scalars in order, without features when the set is unchanged");
    guild_engagement_set_message(&draft, guild_system_suppress_join, true);
    check(guild_engagement_equal(base, draft) && draft.system_channel_flags == 0x880,
          "engagement: turning it back on restores the stored flags");

    check(!guild_engagement_activity_feed(draft, 9'999, true), "engagement: the disabled feature wins over the size");
    guild_engagement_set_activity_feed(&draft, true);
    check(guild_engagement_activity_feed(draft, 50'000, true) && guild_engagement_features_changed(base, draft) &&
              engagement_body(base, draft,
                              R"({"features":["NEWS","COMMUNITY","FUTURE_FEATURE","ACTIVITY_FEED_ENABLED_BY_USER"],)"
                              R"("afk_channel_id":null,"afk_timeout":900,"system_channel_id":"500",)"
                              R"("default_message_notifications":0,"system_channel_flags":2176})"),
          "engagement: enabling the feed sends the full list in server order, the new name appended and the "
          "disabled one removed");
    guild_engagement_set_activity_feed(&draft, false);
    check(!guild_engagement_features_changed(base, draft) && guild_engagement_equal(base, draft),
          "engagement: switching the feed back leaves the same set, so features are not sent");
    GuildEngagementDraft fresh{};
    check(guild_engagement_activity_feed(fresh, 9'999, true) && !guild_engagement_activity_feed(fresh, 10'000, true) &&
              !guild_engagement_activity_feed(fresh, 0, false),
          "engagement: without either feature the feed is on below 10,000 known members");
    draft = base;
    guild_engagement_set_activity_feed(&draft, true);
    u8 names[512];
    GuildSettingsPatch patch{};
    check(!guild_engagement_patch(base, draft, {}, 0, {names, sizeof(names)}, &patch),
          "engagement: a features change without the stored names cannot be saved");

    // Footer: a widget-only change still sends the guild PATCH first, then the widget.
    auto loaded = base, widget = base;
    guild_engagement_set_widget(&loaded, false, 0);
    widget = loaded;
    guild_engagement_set_widget(&widget, true, kChannel);
    check(!guild_engagement_equal(loaded, widget) &&
              guild_engagement_next_step(loaded, widget, false) == GuildEngagementStep::guild &&
              guild_engagement_next_step(loaded, widget, true) == GuildEngagementStep::widget,
          "engagement: the Save bar sends the guild PATCH for any change, then the widget PATCH");
    guild_engagement_widget_patch(widget, &patch);
    GuildAdminRequest request{};
    request.operation = GuildAdminOperation::widget_update;
    request.guild_id = kGuild;
    request.guild = &patch;
    check(body_equals(request, R"({"enabled":true,"channel_id":"500"})"), "engagement: the widget PATCH body");
    auto saved = widget;
    check(guild_engagement_next_step(saved, widget, true) == GuildEngagementStep::none &&
              guild_engagement_next_step(saved, widget, false) == GuildEngagementStep::none &&
              guild_engagement_next_step(base, base, true) == GuildEngagementStep::none,
          "engagement: after both PATCHes the page is clean; with no widget change the guild PATCH ends the save");

    const auto manager = guild_settings_access(model.state, kGuild);
    check(engagement_fixture(kOwner, kPermissionBanMembers, 0), "engagement: moderator fixture");
    const auto moderator = guild_settings_access(model.state, kGuild);
    check(guild_settings_can_manage_guild(manager) && (moderator.sections & guild_settings_engagement) &&
              !guild_settings_can_manage_guild(moderator),
          "engagement: visible to anyone who opens Server Settings, editable only with Manage Server");
}


void test_storage_compaction() noexcept {
    // Message text compaction after an edit moved one message's text to the end:
    // records are copied in source-offset order, and every message keeps its exact content.
    MessageRecord records[8]{};
    u32 order[8]{};
    u8 text[64]{};
    MessageStore store{};
    bool ok = message_store_initialize(&store, {records, 8}, {order, 8}, {text, sizeof(text)});
    ok = ok && message_store_upsert(&store, {30, 1, 1, 30, 0, utf8_literal("first"), 0}).ok() &&
         message_store_upsert(&store, {10, 1, 1, 10, 0, utf8_literal("middle"), 0}).ok() &&
         message_store_upsert(&store, {20, 1, 1, 20, 0, utf8_literal("last"), 0}).ok();
    // A longer edit moves id 30's text to the end; id 10 and id 20 keep lower offsets.
    ok = ok && message_store_upsert(&store, {30, 1, 1, 30, 0, utf8_literal("first extended text"), 0}).ok() &&
         message_store_upsert(&store, {40, 1, 1, 40, 0, Utf8View{}, 0}).ok();
    ok = ok && message_store_find_record(store, 30)->content_offset == 15 &&
         message_store_find_record(store, 10)->content_offset == 5 &&
         message_store_find_record(store, 20)->content_offset == 11 &&
         message_store_find_record(store, 40)->content_offset == 34;
    message_store_compact_in_place(&store);
    const MessageRecord* m10 = message_store_find_record(store, 10);
    const MessageRecord* m20 = message_store_find_record(store, 20);
    const MessageRecord* m30 = message_store_find_record(store, 30);
    const MessageRecord* m40 = message_store_find_record(store, 40);
    const bool compacted = m10 && m20 && m30 && m40 &&
        utf8_equal(message_store_content(store, {store.order[0], m10->generation}), utf8_literal("middle")) &&
        utf8_equal(message_store_content(store, {store.order[1], m20->generation}), utf8_literal("last")) &&
        utf8_equal(message_store_content(store, {store.order[2], m30->generation}),
                   utf8_literal("first extended text")) &&
        message_store_content(store, {store.order[3], m40->generation}).bytes == 0 &&
        store.text_used == 6 + 4 + 19 && store.text_wasted == 0 && store.compactions == 1 &&
        m10->content_offset == 0 && m20->content_offset == 6 && m30->content_offset == 10 &&
        m40->content_offset == store.text_used;
    check(ok && compacted && bytes_zero(text + store.text_used, sizeof(text) - store.text_used),
          "storage compaction: unordered message text keeps exact contents and scrubs freed text bytes");

    // A page append that needs room compacts first, then appends with the same content.
    MessageRecord small_records[4]{};
    u32 small_order[4]{};
    u8 small_text[40]{};
    MessageStore small{};
    bool append_ok = message_store_initialize(&small, {small_records, 4}, {small_order, 4}, {small_text, sizeof(small_text)}) &&
        message_store_upsert(&small, {1, 1, 1, 1, 0, utf8_literal("0123456789"), 0}).ok() &&
        message_store_upsert(&small, {2, 1, 1, 2, 0, utf8_literal("abcdefghij"), 0}).ok() &&
        message_store_upsert(&small, {1, 1, 1, 1, 0, utf8_literal("0123456789X"), 0}).ok() &&
        message_store_delete(&small, 2) &&
        message_store_upsert(&small, {3, 1, 1, 3, 0, utf8_literal("new content 123456789"), 0}).ok();
    const MessageRecord* a = message_store_find_record(small, 1);
    const MessageRecord* b = message_store_find_record(small, 3);
    check(append_ok && a && b && small.compactions == 1 && small.count == 2 &&
              utf8_equal(message_store_content(small, {small.order[0], a->generation}),
                         utf8_literal("0123456789X")) &&
              utf8_equal(message_store_content(small, {small.order[1], b->generation}),
                         utf8_literal("new content 123456789")),
          "storage compaction: an append that needs room compacts and keeps every message");

    // A retained tombstone drops its content from RAM; a deleted message's bytes are gone too.
    MessageRecord scrub_records[2]{};
    u32 scrub_order[2]{};
    u8 scrub_text[32]{};
    MessageStore scrub{};
    bool scrub_ok = message_store_initialize(&scrub, {scrub_records, 2}, {scrub_order, 2}, {scrub_text, sizeof(scrub_text)}) &&
        message_store_upsert(&scrub, {1, 1, 1, 1, 0, utf8_literal("secret one"), 0}).ok() &&
        message_store_upsert(&scrub, {2, 1, 1, 2, 0, utf8_literal("secret two"), 0}).ok();
    MessageInput tombstone{1, 1, 1, 1, 0, Utf8View{}, 0};
    tombstone.delivery = MessageDeliveryState::retained;
    const bool tombstoned = scrub_ok && message_store_upsert(&scrub, tombstone).ok() &&
        message_store_find_record(scrub, 1)->content_bytes == 0 &&
        bytes_zero(scrub_text, 10);
    const bool deleted = tombstoned && message_store_delete(&scrub, 2) && bytes_zero(scrub_text + 10, 10);
    check(deleted, "storage compaction: tombstone and delete scrub content bytes from the text bank");

    // Reusing a growing store's kept first page across a channel reset scrubs the old message text.
    Arena arena{};
    MessageRecord arena_records[2]{};
    u32 arena_order[2]{};
    MessageStore growing{};
    bool growing_ok = arena_initialize(&arena, 32 * 1024, 0, kMessageStoreTextCommitStep, ArenaTag::messages) &&
        message_store_initialize_growing(&growing, {arena_records, 2}, {arena_order, 2}, &arena) &&
        message_store_upsert(&growing, {1, 1, 1, 1, 0, utf8_literal("old channel secret"), 0}).ok() &&
        message_store_initialize_growing(&growing, {arena_records, 2}, {arena_order, 2}, &arena);
    const bool growing_scrubbed = growing_ok && arena.base &&
        bytes_zero(arena.base, kMessageStoreTextCommitStep) && growing.count == 0;
    arena_release(&arena);
    check(growing_scrubbed && !arena.base,
          "storage compaction: a channel reset scrubs the retained first text page and releases the arena");

    // Draft text compaction after drafts grew and shrank out of slot order.
    MessageDraftRecord draft_records[4]{};
    u8 draft_text[32]{};
    MessageDraftStore drafts{};
    bool draft_ok = message_draft_store_initialize(&drafts, {draft_records, 4}, {draft_text, sizeof(draft_text)}) &&
        message_draft_store_save(&drafts, {1, utf8_literal("aaaa"), 0, 4}).ok() &&
        message_draft_store_save(&drafts, {2, utf8_literal("bbbb"), 0, 4}).ok() &&
        message_draft_store_save(&drafts, {3, utf8_literal("cccc"), 0, 4}).ok() &&
        message_draft_store_save(&drafts, {1, utf8_literal("aaaaaaaaaa"), 0, 10}).ok() &&
        message_draft_store_save(&drafts, {2, utf8_literal("bb"), 0, 2}).ok() &&
        message_draft_store_save(&drafts, {3, utf8_literal("c"), 0, 1}).ok() &&
        message_draft_store_save(&drafts, {4, utf8_literal("new draft 12"), 0, 12}).ok();
    MessageDraftSnapshot one{}, two{}, three{}, four{};
    check(draft_ok && drafts.text_used == 10 + 2 + 1 + 12 && drafts.text_wasted == 0 &&
              message_draft_store_snapshot(drafts, 1, &one) && utf8_equal(one.text, utf8_literal("aaaaaaaaaa")) &&
              message_draft_store_snapshot(drafts, 2, &two) && utf8_equal(two.text, utf8_literal("bb")) &&
              message_draft_store_snapshot(drafts, 3, &three) && utf8_equal(three.text, utf8_literal("c")) &&
              message_draft_store_snapshot(drafts, 4, &four) && utf8_equal(four.text, utf8_literal("new draft 12")),
          "storage compaction: draft text compaction keeps every saved draft exact and drops wasted space");
}

void test_member_lookup_cache() noexcept {
    // The member store caches the last found (guild, user) order index. Every entry must stay
    // identical to the binary-search lookup across inserts before it, removals, slot reuse,
    // eviction, updates and guilds that share a user id.
    GuildMemberStore members{};
    GuildMemberRecord records[8]{};
    u32 order[8]{};
    ChatStateStore state{};
    check(guild_member_store_initialize(&members, {records, 8}, {order, 8}),
          "member lookup cache: initialize");
    const auto add = [&](u64 guild, u64 user, Utf8View name) noexcept {
        return guild_member_store_upsert(&members, state, guild, user, name, {}, false,
                                         GuildMemberStatus::online)
            .ok();
    };
    check(add(2, 30, utf8_literal("c")) && add(2, 10, utf8_literal("a")) &&
              add(2, 20, utf8_literal("b")) && add(1, 10, utf8_literal("x")) && members.count == 4,
          "member lookup cache: sorted guild/user order");
    const GuildMemberRecord* c = guild_member_store_find(members, 2, 30);
    const auto* a = guild_member_store_find(members, 2, 10);
    const GuildMemberRecord* b = guild_member_store_find(members, 2, 20);
    const GuildMemberRecord* x = guild_member_store_find(members, 1, 10);
    check(c && a && b && x && guild_member_store_find(members, 2, 30) == c &&
              guild_member_store_find(members, 2, 10) == a && guild_member_store_find(members, 2, 20) == b &&
              guild_member_store_find(members, 1, 10) == x && c != a && x->guild_id == 1 && a->guild_id == 2,
          "member lookup cache: repeated lookups and shared user id");
    check(guild_member_store_set_status(&members, 2, 20, GuildMemberStatus::idle) &&
              guild_member_store_find(members, 2, 20) == b &&
              b->status == GuildMemberStatus::idle,
          "member lookup cache: status update through cached order index");
    // Cache (2, 20) at order index 2, then remove the earlier (1, 10): the cached index now
    // points at (2, 30), so the validation must reject it and binary search must find (2, 20).
    check(guild_member_store_remove(&members, 1, 10) && guild_member_store_find(members, 2, 20) == b &&
              members.count == 3 && guild_member_store_find(members, 1, 10) == nullptr,
          "member lookup cache: removal before the cached member shifts order");
    // Inserting before the cached member shifts its order index too.
    check(add(2, 5, utf8_literal("first")) && guild_member_store_find(members, 2, 30) == c &&
              guild_member_store_find(members, 2, 5) != nullptr,
          "member lookup cache: insertion before the cached member");
    check(guild_member_store_remove(&members, 2, 20) && guild_member_store_find(members, 2, 20) == nullptr &&
              add(2, 20, utf8_literal("b2")) &&
              (b = guild_member_store_find(members, 2, 20)) != nullptr &&
              guild_member_store_find(members, 2, 20) == b &&
              guild_member_store_find(members, 2, 30) == c && members.count == 4,
          "member lookup cache: removal and re-insertion reusing a slot");
    // A full store evicts the least recently touched unpinned record; the cached evicted user
    // must then read as missing and the new member must be found.
    check(guild_member_store_find(members, 2, 30) == c && add(2, 40, utf8_literal("d")) &&
              add(2, 50, utf8_literal("e")) && add(2, 60, utf8_literal("f")) &&
              add(2, 70, utf8_literal("g")) && members.count == 8,
          "member lookup cache: fill to capacity");
    check(add(2, 80, utf8_literal("h")) && members.count == 8 &&
              guild_member_store_find(members, 2, 30) == nullptr &&
              guild_member_store_find(members, 2, 30) == nullptr &&
              (x = guild_member_store_find(members, 2, 80)) != nullptr &&
              guild_member_store_find(members, 2, 80) == x &&
              guild_member_store_find(members, 2, 20) == b &&
              guild_member_store_find(members, 2, 50) != nullptr,
          "member lookup cache: capacity eviction and reuse");
}

} // namespace guild_settings_test
} // namespace maicord

MAICORD_TEST_ENTRY(maicord_guild_settings_entry) {
    using namespace maicord::guild_settings_test;
    test_engagement();
    test_storage_compaction();
    test_member_lookup_cache();
    test_server_profile();
    test_overrides();
    test_channel_and_bans();
    test_expressions_and_safety();
    maicord::test_exit(maicord::g_failures, "guild settings model");
}
