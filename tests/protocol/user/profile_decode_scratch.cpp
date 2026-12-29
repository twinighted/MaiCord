#include "../../../src/app/chat/messages/history_decode.hpp"
#include "maicord/core/virtual_memory.hpp"

namespace maicord {
void test_profile_decode_scratch(void (*check)(bool, const char*) noexcept) noexcept {
    using namespace app_detail;
    auto* ui = static_cast<AccountUiRuntime*>(
        pages_allocate(sizeof(AccountUiRuntime)));
    if (!ui) { check(false, "profile scratch fixture allocation"); return; }
    UserProfile retained{};
    const auto full = utf8_literal(
        R"({"user":{"id":"42","username":"user","global_name":"Name"},"user_profile":{"bio":"kept bio","banner":"a_banner","theme_colors":[1,2],"accent_color":0},"guild_member":{"roles":["10","11"]},"mutual_guilds":[{"id":"7","name":"guild"}]})");
    // accent_color 0 is black, a colour of its own.
    check(application_profile_decode_into(ui->profile_decode, full, 42, 7, retained) && retained.role_count == 2 &&
          retained.has_theme && retained.has_accent && retained.accent_color == 0 &&
          utf8_equal(retained.bio.view(), utf8_literal("kept bio")),
          "profile scratch commits complete decoded profile");
    for (auto& value : ui->message_history_page_structurals) value = 0xa5a5a5a5u;
    check(retained.user_id == 42 && retained.role_count == 2 && retained.roles[1] == 11 &&
          utf8_equal(retained.banner.view(), utf8_literal("a_banner")),
          "profile fields remain owned after decoder scratch is overwritten");
    check(!application_profile_decode_into(ui->profile_decode, full, 43, 7, retained) && retained.user_id == 42 &&
          retained.role_count == 2 && utf8_equal(retained.bio.view(), utf8_literal("kept bio")),
          "identity mismatch preserves the displayed profile");
    const auto invalid = utf8_literal(
        R"({"user":{"id":"42","username":"partial"},"user_profile":{"bio":"do not commit","theme_colors":["invalid"]}})");
    check(!application_profile_decode_into(ui->profile_decode, invalid, 42, 7, retained) &&
          utf8_equal(retained.username.view(), utf8_literal("user")) && retained.role_count == 2 &&
          utf8_equal(retained.bio.view(), utf8_literal("kept bio")),
          "late decode failure cannot expose a partially decoded profile");
    const auto minimal = utf8_literal(R"({"user":{"id":"42","username":"next"}})");
    check(application_profile_decode_into(ui->profile_decode, minimal, 42, 0, retained) && retained.guild_id == 0 &&
          retained.role_count == 0 && retained.bio.bytes == 0 && !retained.has_theme && !retained.has_accent &&
          utf8_equal(retained.display_name.view(), utf8_literal("next")),
          "scratch reuse clears fields absent from the next valid profile");
    // Profile widgets (Userdoccers: Get User Profile `widgets`, Widget object): game lists with their games'
    // comments and tags, and an application widget; unknown widget types and unreadable games are left out.
    const auto widgets = utf8_literal(
        R"({"user":{"id":"42","username":"gamer"},"widgets":[)"
        R"({"id":"1","data":{"type":"favorite_games","games":[{"game_id":"501","comment":"best","tags":["expert",)"
        R"("love_it","unknown_tag"]},{"game_id":"x"},{"game_id":"502"}]}},)"
        R"({"id":"2","data":{"type":"clips_gallery","clips":[]}},)"
        R"({"id":"3","data":{"type":"played_games","games":[{"game_id":"502"},{"game_id":"503"}]}},)"
        R"({"id":"4","data":{"type":"application","application_id":"77"}}]})");
    u64 ids[8]{};
    const bool decoded = application_profile_decode_into(ui->profile_decode, widgets, 42, 0, retained);
    const auto& w = retained.widgets;
    const auto& g = retained.widget_games;
    check(decoded && retained.widget_count == 3 && retained.widget_game_count == 4 &&
              w[0].kind == ProfileWidgetKind::favorite_games && w[0].id == 1 && w[0].first_game == 0 &&
              w[0].game_count == 2 && w[1].kind == ProfileWidgetKind::played_games && w[1].first_game == 2 &&
              w[1].game_count == 2 && w[2].kind == ProfileWidgetKind::application && w[2].application_id == 77 &&
              !w[2].game_count && g[0].game_id == 501 && utf8_equal(g[0].comment.view(), utf8_literal("best")) &&
              g[0].tags == (1u << profile_widget_expert | 1u << profile_widget_love_it) && g[1].game_id == 502 &&
              !g[1].tags && profile_widget_game_ids(retained, ids, 8) == 3 && ids[0] == 501 && ids[1] == 502 &&
              ids[2] == 503 && profile_widget_game_ids(retained, ids, 2) == 2,
          "profile widgets: game lists, their games' comments and tags and application widgets are decoded");
    check(application_profile_decode_into(ui->profile_decode, minimal, 42, 0, retained) && !retained.widget_count &&
              !retained.widget_game_count,
          "profile widgets: a profile without widgets clears them");
    // Connected accounts are not shown: a profile that lists them still decodes, and the field is ignored.
    const auto accounts = utf8_literal(
        R"({"user":{"id":"42","username":"linked"},"connected_accounts":[{"type":"steam","id":"7656","name":"Zupko","verified":true}]})");
    check(application_profile_decode_into(ui->profile_decode, accounts, 42, 0, retained) &&
              utf8_equal(retained.username.view(), utf8_literal("linked")) && retained.role_count == 0,
          "profile connections: connected accounts are ignored without failing the profile");
    // The layers of two type 1 items share the eight-entry table: the cap once counted each item's layers alone,
    // so the second item wrote past the table (and the decode's stack frame).
    ProfileEffect effect{};
    check(profile_effect_decode(
              utf8_literal(
                  R"({"sku_id":"125","items":[{"type":1,"reducedMotionSrc":"","effects":[)"
                  R"({"src":"https://cdn.discordapp.com/0.png","start":0,"duration":1,"loop":false,"zIndex":0},)"
                  R"({"src":"https://cdn.discordapp.com/1.png","start":0,"duration":1,"loop":false,"zIndex":1},)"
                  R"({"src":"https://cdn.discordapp.com/2.png","start":0,"duration":1,"loop":false,"zIndex":2},)"
                  R"({"src":"https://cdn.discordapp.com/3.png","start":0,"duration":1,"loop":false,"zIndex":3},)"
                  R"({"src":"https://cdn.discordapp.com/4.png","start":0,"duration":1,"loop":false,"zIndex":4}]},)"
                  R"({"type":1,"reducedMotionSrc":"","effects":[)"
                  R"({"src":"https://cdn.discordapp.com/5.png","start":0,"duration":1,"loop":false,"zIndex":5},)"
                  R"({"src":"https://cdn.discordapp.com/6.png","start":0,"duration":1,"loop":false,"zIndex":6},)"
                  R"({"src":"https://cdn.discordapp.com/7.png","start":0,"duration":1,"loop":false,"zIndex":7},)"
                  R"({"src":"https://cdn.discordapp.com/8.png","start":0,"duration":1,"loop":false,"zIndex":8},)"
                  R"({"src":"https://cdn.discordapp.com/9.png","start":0,"duration":1,"loop":false,"zIndex":9}]}]})"),
              {ui->profile_decode.structurals, 16384}, 125, &effect) &&
              effect.count == 8 &&
              utf8_equal(effect.layers[7].source.view(), utf8_literal("https://cdn.discordapp.com/7.png")),
          "profile effect: the layers of several items stop at the table");
    pages_release(ui);
}
}
