// The member list must publish its group headings, names and letter-tile initials into the shell text stream.
#include "maicord/model/chat/chat_state.hpp"
#include "maicord/model/guild/member_list.hpp"
#include "maicord/model/guild/member_store.hpp"
#include "maicord/ui/guild/member_list_scene.hpp"
#include "maicord/ui/account/profile_media.hpp"
#include "maicord/ui/shell/text_presentation.hpp"
#include "maicord/ui/text/presentation.hpp"
#include "maicord/ui/theme/theme.hpp"
#include "../../support/test_check.hpp"
#include "../../support/test_user_bank.hpp"
#include "../../support/ui_scene_fixtures.hpp"
#include "maicord/core/win32_kernel.hpp"

namespace maicord::member_list_text_test {
namespace {

struct Collect {
    UiTextCommand commands[32];
    char text[256];
    u32 count;
    u32 bytes;
};

bool collect(void* context, const UiTextCommand& command, u32) noexcept {
    auto& out = *static_cast<Collect*>(context);
    if (out.count >= 32 || out.bytes + command.text.bytes > sizeof(out.text)) return false;
    UiTextCommand copy = command;
    copy.text = {out.text + out.bytes, command.text.bytes};
    copy_bytes(out.text + out.bytes, command.text.data, command.text.bytes);
    out.bytes += command.text.bytes;
    out.commands[out.count++] = copy;
    return true;
}

bool contains(const Collect& out, Utf8View needle) noexcept {
    for (u32 i = 0; i < out.count; ++i) {
        const auto& t = out.commands[i].text;
        if (t.bytes != needle.bytes) continue;
        bool same = true;
        for (u32 j = 0; j < t.bytes; ++j) same = same && t.data[j] == needle.data[j];
        if (same) return true;
    }
    return false;
}

GuildMemberStore g_members{};
GuildMemberRecord g_member_records[16]{};
u32 g_member_order[16]{};
TestUserBank<16, 4096> g_user_bank{};
UserStore g_users{};
ChatStateStore g_state{};
GuildRecord g_guilds[1]{};
ChannelRecord g_channels[1]{};
u16 g_guild_order[1]{};
u16 g_channel_order[1]{};
u8 g_state_names[512]{};
MemberListView g_view{};
MemberListRow g_view_rows[32]{};
MemberListSortKey g_view_scratch[16]{};
MemberListScene g_scene{};
MemberListRowWidget g_scene_rows[32]{};
UiWidget g_scene_widgets[129]{};
UiLayoutNode g_scene_nodes[129]{};

void member_list_projection() noexcept {
    bool ok = guild_member_store_initialize(&g_members, {g_member_records, 16}, {g_member_order, 16}) &&
              g_user_bank.init(&g_users) &&
              chat_state_store_initialize(&g_state, {g_guilds, 1}, {g_guild_order, 1}, {g_channels, 1},
                                          {g_channel_order, 1}, {g_state_names, sizeof(g_state_names)}) &&
              member_list_view_initialize(&g_view, {g_view_rows, 32}, {g_view_scratch, 16}) &&
              member_list_scene_initialize(&g_scene, {g_scene_rows, 32}, {g_scene_widgets, 129},
                                           {g_scene_nodes, 129});
    check(ok, "member_text: fixture initializes");
    if (!ok) return;
    const struct {
        u64 id;
        Utf8View name;
    } people[] = {{10, utf8_literal("alice")}, {11, utf8_literal("bob")}, {12, utf8_literal("carol")}};
    for (u32 i = 0; ok && i < 3; ++i) {
        ok = user_store_upsert(&g_users, people[i].id, people[i].name).ok() &&
             guild_member_store_upsert(&g_members, g_state, 7, people[i].id, {}, {}, false,
                                       GuildMemberStatus::online, i + 1, 70)
                 .ok();
    }
    // A bot and a user with a server tag: their badges are removed (empty badge widgets), so the name takes the
    // whole row instead of a negative right edge from an empty badge rectangle.
    if (ok) {
        UserAppearance bot{};
        bot.user_id = 11;
        bot.fields = appearance_bot;
        bot.bot = true;
        UserAppearance tag{};
        tag.user_id = 12;
        tag.fields = appearance_guild_tag;
        tag.primary_enabled = true;
        copy_bytes(tag.primary_tag.data, "TEST", 4);
        tag.primary_tag.bytes = 4;
        ok = user_appearance_upsert(&g_users.appearance, bot) && user_appearance_upsert(&g_users.appearance, tag);
    }
    ok = ok && member_list_view_rebuild(&g_view, g_members, g_users, g_state, 7, 70).ok() &&
         member_list_scene_update(&g_scene, &g_view, &g_members, &g_users, &g_state, {600, 100, 860, 700}, 0).ok();
    check(ok && g_scene.active && g_scene.count == 4, "member_text: scene materializes heading and rows");
    g_scene.media_cache = test_member_media_cache();
    UiTextEmitter emitter{};
    ui_text_emitter_initialize(&emitter, collect, nullptr);
    Collect out{};
    emitter.context = &out;
    UiTextOutput output{nullptr, &emitter};
    const bool projected = shell_text_presentation_member_output(g_scene, kDefaultTheme, &output);
    check(projected, "member_text: member text projects");
    check(projected && out.count >= 4, "member_text: heading and three names emit");
    bool heading = false;
    const Utf8View online = utf8_literal("ONLINE");
    for (u32 i = 0; i < out.count && !heading; ++i) {
        const auto& t = out.commands[i].text;
        if (t.bytes < online.bytes) continue;
        heading = true;
        for (u32 j = 0; j < online.bytes; ++j) heading = heading && t.data[j] == online.data[j];
    }
    check(heading, "member_text: ONLINE heading emits");
    check(contains(out, utf8_literal("alice")) && contains(out, utf8_literal("bob")) &&
              contains(out, utf8_literal("carol")),
          "member_text: member names emit");
    check(!contains(out, utf8_literal("A")) && !contains(out, utf8_literal("B")) && !contains(out, utf8_literal("C")),
          "member_text: no initials overlay when the avatar picture resolves");
    bool visible = true;
    for (u32 i = 0; i < out.count; ++i) {
        const auto& c = out.commands[i];
        visible = visible && c.rectangle.right > c.rectangle.left && c.rectangle.bottom > c.rectangle.top &&
                  minimum(c.rectangle.right, c.clip.right) > maximum(c.rectangle.left, c.clip.left) &&
                  minimum(c.rectangle.bottom, c.clip.bottom) > maximum(c.rectangle.top, c.clip.top);
    }
    check(visible, "member_text: every member command has a visible rectangle and clip");
    AvatarMedia avatar{};
    check(member_plain_avatar_resolve(g_scene, 1, &avatar) && avatar.rectangle.right > avatar.rectangle.left,
          "member_text: resident member rows resolve an avatar");
}

} // namespace

void run() noexcept { member_list_projection(); }
} // namespace maicord::member_list_text_test

extern "C" __declspec(noreturn) void WINAPI maicord_member_list_text_entry() noexcept {
    maicord::member_list_text_test::run();
    maicord::test_process_exit(maicord::g_failures ? 1 : 0);
}
