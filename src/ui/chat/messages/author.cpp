#include "maicord/ui/chat/messages/author.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/model/guild/member_store.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/ui/theme/background_presentation.hpp"
#include "maicord/ui/account/profile_appearance.hpp"
#include "maicord/ui/theme/role_color.hpp"
#include "maicord/ui/text/measure_cache.hpp"

namespace maicord {

// One author-line measurement (a name, a badge or a decoration label), keyed by the author; `salt` tells the runs apart.
static bool measure_author_text(UiTextMeasureCache* cache, u64 author_id, Utf8View text,
                                const ConstSlice<TextStyleSpan>& spans, float width, u16 salt, UiTextFace face,
                                UiTextMeasureValue* value) noexcept {
    return cache && ui_text_measure_cache_measure(
                        cache,
                        {{author_id, hash64_words(kHash64Seed, text.data, text.bytes), 0, salt, 0},
                         text,
                         spans,
                         {width, 64},
                         true,
                         face},
                        value)
                        .ok();
}

bool message_author_layout(const MessageScene& scene, const MessageTextCommand& command,
                           const ChatStateStore& state, const UserStore& users,
                           UiTextMeasureCache* cache, const Theme& theme,
                           MessageAuthorLayout* out,
                           const GuildMemberStore* members) noexcept {
    if (command.measurement_kind != MessageTextMeasurementKind::none || !command.styles_count ||
        command.measurement_slot != 0 || !scene.timeline || !scene.timeline->store ||
        command.owner_manager != &scene.widgets)
        return false;
    const auto* record = message_store_find_record(*scene.timeline->store, command.message_id);
    if (!record) return false;
    // Only the row's author widget carries the name header. Every other
    // unmeasured styled run (poll labels, card text) keeps its own style.
    const auto* owner_row = message_scene_resolve(scene, command.owner_handle);
    if (!owner_row || owner_row->message_id != record->id ||
        !ui_widget_handle_equal(owner_row->author, command.owner_handle))
        return false;
    const auto* global = user_appearance_find(users.appearance, record->author_id);
    const auto* channel = chat_state_store_find_channel(state, record->channel_id);
    const auto* guild =
        channel ? user_appearance_find(users.appearance, record->author_id, channel->guild_id) : nullptr;
    const auto* styled = guild && (guild->name.font_id || guild->name.effect_id) ? guild : global;
    const auto face = ui_text_face_chat(styled ? profile_name_face(styled->name.font_id) : UiTextFace::normal);
    const Utf8View name{command.text_data, minimum(command.text_bytes, command.styles_data[0].byte_count)};
    if (!name.bytes) return false;
    reset_value(out);
    out->appearance = global;
    auto& badge = out->badge;
    badge.owner = command.owner_handle;
    badge.style = text_style_subtext | text_style_bold;
    if (global && global->bot) {
        ui_app_badge(&badge, global->public_flags);
    } else if (global && global->primary_enabled && global->primary_tag.bytes) {
        badge.leading = true;
        badge.label = global->primary_tag.view();
    }
    const float badge_width =
        badge.label.bytes ? ui_rect_width(ui_badge_widget_layout(cache, badge, command.rectangle).outer) : 0;
    // Accessibility's Role Colors "Next to names": an 8-DIP dot in the role colour 4 DIPs before the name, as the
    // official client's username shows it; carried as the header's inline role colour (text_presentation_row.cpp).
    const float dot_space = command.inline_role_color.alpha > 0 ? 12.f : 0.f;
    const float name_limit = maximum(1.f, ui_rect_width(command.rectangle) - (badge_width ? badge_width + 6 : 0) -
                                              dot_space);
    UiTextMeasureValue measured{};
    const TextStyleSpan bold{0, name.bytes, text_style_bold};
    const bool have_measure =
        measure_author_text(cache, record->author_id, name, {&bold, 1}, name_limit, 0x4844, face, &measured);
    auto bounds = command.rectangle;
    if (dot_space) {
        out->role_dot = {utf8_literal("\xE2\x97\x8F"), message_text_command_owner(command),
                         {bounds.left, bounds.top, bounds.left + 10, bounds.bottom}, command.clip,
                         command.inline_role_color, text_style_subtext, UiTextAlignment::start,
                         UiTextAlignment::center, TextWrapping::no_wrap, TextOverflow::clip};
        bounds.left += dot_space;
    }
    bounds.right =
        bounds.left + minimum(name_limit, have_measure ? measured.size.width + 2 : name.bytes * 8.f);
    const auto* hovered = message_scene_resolve(scene, scene.widgets.hovered);
    // The official client draws the display-name effect only in DMs and group DMs, animated while the message is
    // hovered; in a server the name keeps the style's font and takes its role colour.
    const bool private_channel = !channel || !channel->guild_id;
    out->name = {name,
                 message_text_command_owner(command),
                 bounds,
                 command.clip,
                 command.color,
                 text_style_bold,
                 UiTextAlignment::start,
                 UiTextAlignment::center,
                 TextWrapping::no_wrap,
                 TextOverflow::ellipsis,
                 face,
                 private_channel && styled && hovered && hovered->message_id == record->id
                     ? profile_name_effect(styled->name, true, scene.widgets.hover_started_ms)
                     : UiTextEffect{}};
    // Enhanced role styles paint the author's gradient or holographic name in a server, moving while the message is
    // hovered.
    if (!private_channel && members && scene.display.role_style == kMessageRoleColorsOnNames &&
        record->delivery == MessageDeliveryState::authoritative) {
        const auto* member = guild_member_store_find(*members, channel->guild_id, record->author_id);
        const auto* role = member && member->color_role_id
                               ? chat_state_store_find_role(state, channel->guild_id, member->color_role_id)
                               : nullptr;
        if (role && role->color == member->role_color)
            out->name.effect = ui_role_gradient_effect(theme, state, *role,
                                                       hovered && hovered->message_id == record->id,
                                                       scene.widgets.hover_started_ms);
    }
    float tail_left = bounds.right + 8;
    if (badge_width) {
        auto line = command.rectangle;
        line.left = tail_left - 2;
        line.right = minimum(command.rectangle.right, line.left + badge_width);
        badge.rectangle = ui_badge_widget_layout(cache, badge, line).outer;
        tail_left = badge.rectangle.right + 8;
    }
    if (command.styles_count > 1 && tail_left < command.rectangle.right) {
        const auto& tail = command.styles_data[1];
        if (tail.byte_offset <= command.text_bytes &&
            tail.byte_count <= command.text_bytes - tail.byte_offset) {
            const Utf8View time{command.text_data + tail.byte_offset, tail.byte_count};
            UiRect stamp{tail_left, command.rectangle.top, command.rectangle.right, command.rectangle.bottom};
            out->timestamp = {time,
                              message_text_command_owner(command),
                              stamp,
                              command.clip,
                              ui_background_muted_text_color(theme),
                              tail.flags,
                              UiTextAlignment::start,
                              UiTextAlignment::center,
                              TextWrapping::no_wrap,
                              TextOverflow::ellipsis};
        }
    }
    return true;
}

MessageProfileHit message_author_compact_hit(const MessageScene& scene, const MessageTextCommand& command,
                                             UiTextMeasureCache* cache, float x, float y) noexcept {
    // The hit rectangle is inside the command's clip, so a point outside the clip needs no measurement.
    if (!ui_rect_contains(command.clip, x, y)) return {};
    const auto* row = message_scene_resolve(scene, command.owner_handle);
    // The name is the first bold span: the author's avatar cell and the role dot's cell (compact_content) may
    // precede it.
    u32 name_span = 0;
    while (name_span + 1 < command.styles_count && name_span < 1 &&
           !(command.styles_data[name_span].flags & text_style_bold))
        ++name_span;
    if (!row || (row->grouped && !scene.display.compact) || command.owner_manager != &scene.widgets ||
        !ui_widget_handle_equal(command.owner_handle, row->content) || command.message_id != row->message_id ||
        command.message_revision != row->message_revision || !command.styles_count ||
        (!(command.styles_data[name_span].flags & text_style_bold)) ||
        !(command.styles_data[name_span].flags & text_style_inline_role_color) ||
        command.styles_data[name_span].byte_offset > command.text_bytes ||
        command.styles_data[name_span].byte_count > command.text_bytes - command.styles_data[name_span].byte_offset)
        return {};
    const auto* record = message_store_resolve(*scene.timeline->store, row->message);
    const Utf8View name{command.text_data + command.styles_data[name_span].byte_offset,
                        command.styles_data[name_span].byte_count};
    if (!record || !record->author_id || !name.bytes) return {};
    auto bounds = command.rectangle;
    // A leading avatar cell (hair space, em space) is part of the click target, as the client's compact avatar opens
    // the profile too.
    const bool avatar = command.text_bytes >= 6 && bytes_equal(command.text_data, "\xE2\x80\x8A\xE2\x80\x83", 6);
    const u32 lead_bytes = command.styles_data[name_span].byte_offset;
    float name_left = bounds.left;
    if (lead_bytes) {
        UiTextMeasureValue prefix{};
        const Utf8View lead{command.text_data, lead_bytes};
        const bool measured_lead =
            measure_author_text(cache, record->author_id, lead, {command.styles_data, name_span},
                                maximum(1.f, ui_rect_width(command.rectangle)), 0x4851,
                                ui_text_face_chat(UiTextFace::normal), &prefix);
        name_left = minimum(bounds.right, bounds.left + (measured_lead ? prefix.size.width : lead.bytes * 7.f));
    }
    if (!avatar) bounds.left = name_left;
    UiTextMeasureValue measured{};
    const TextStyleSpan bold{0, name.bytes, text_style_bold};
    const bool have_measure =
        measure_author_text(cache, record->author_id, name, {&bold, 1},
                            maximum(1.f, ui_rect_width(command.rectangle)), 0x4843,
                            ui_text_face_chat(UiTextFace::normal), &measured);
    bounds.right = minimum(bounds.right, name_left + (have_measure ? measured.size.width + 2 : name.bytes * 8.f));
    bounds.bottom = minimum(bounds.bottom, bounds.top + (have_measure ? measured.size.height : 20.f));
    if (!ui_rect_contains(ui_rect_intersection(bounds, command.clip), x, y)) return {};
    return {record->author_id, bounds};
}

// The row whose author line owns the command and holds the point; null for grouped rows and foreign commands.
// The layout clips each part of an author line to the command's clip, so only a command with the point in its clip
// gets a layout. One copy serves the four hit tests.
__declspec(noinline) static const MessageSceneRowWidget* command_row(const MessageScene& scene,
                                                                     const MessageTextCommand& c, float x,
                                                                     float y) noexcept {
    if (!ui_rect_contains(c.clip, x, y)) return nullptr;
    const auto* row = message_scene_resolve(scene, c.owner_handle);
    return row && !row->grouped && c.owner_manager == &scene.widgets &&
           ui_widget_handle_equal(c.owner_handle, row->author) && c.message_id == row->message_id
               ? row
               : nullptr;
}

MessageProfileHit message_author_hit_test(const MessageScene& scene,
                                          const MessageTextPresentation& text,
                                          const ChatStateStore& state,
                                          const UserStore& users,
                                          UiTextMeasureCache* cache, const Theme& theme,
                                          float x, float y) noexcept {
    if (!scene.active || !ui_rect_contains(scene.viewport, x, y)) return {};
    for (u32 i = 0; i < scene.count; ++i) {
        const auto& row = scene.rows[i];
        if (row.grouped || scene.display.compact) continue;
        const auto* avatar = message_scene_layout_node(scene, row.avatar);
        if (!avatar || !ui_rect_contains(ui_rect_intersection(avatar->rectangle, avatar->clip_rectangle), x, y))
            continue;
        if (const auto* record = message_store_resolve(*scene.timeline->store, row.message))
            return {record->author_id, avatar->rectangle};
    }
    for (u32 i = 0; i < text.command_count; ++i) {
        const auto& command = text.commands[i];
        const auto* row = command_row(scene, command, x, y);
        if (!row || command.message_revision != row->message_revision) continue;
        MessageAuthorLayout header;
        if (!message_author_layout(scene, command, state, users, cache, theme, &header) ||
            !ui_rect_contains(ui_rect_intersection(header.name.rectangle, header.name.clip), x, y))
            continue;
        const auto* record = message_store_resolve(*scene.timeline->store, row->message);
        if (record) return {record->author_id, header.name.rectangle};
    }
    if (scene.display.compact)
        for (u32 i = 0; i < text.command_count; ++i)
            if (const auto hit = message_author_compact_hit(scene, text.commands[i], cache, x, y); hit.user_id)
                return hit;
    return {};
}

MessageGuildTagHit message_author_guild_tag_hit_test(const MessageScene& scene, const MessageTextPresentation& text,
                                                     const ChatStateStore& state, const UserStore& users,
                                                     UiTextMeasureCache* cache, const Theme& theme, float x,
                                                     float y) noexcept {
    if (!scene.active || !ui_rect_contains(scene.viewport, x, y)) return {};
    for (u32 i = 0; i < text.command_count; ++i) {
        const auto& command = text.commands[i];
        if (!command_row(scene, command, x, y)) continue;
        MessageAuthorLayout header;
        if (!message_author_layout(scene, command, state, users, cache, theme, &header) || !header.badge.leading ||
            header.badge.accent ||
            !header.badge.label.bytes || !header.appearance || !header.appearance->primary_guild_id ||
            !ui_rect_contains(ui_rect_intersection(header.badge.rectangle, command.clip), x, y))
            continue;
        return {header.appearance->primary_guild_id, header.badge.rectangle};
    }
    return {};
}

MessageAppCheckHit message_author_app_check_hit_test(const MessageScene& scene, const MessageTextPresentation& text,
                                                     const ChatStateStore& state, const UserStore& users,
                                                     UiTextMeasureCache* cache, const Theme& theme, float x,
                                                     float y) noexcept {
    if (!scene.active || !ui_rect_contains(scene.viewport, x, y)) return {};
    for (u32 i = 0; i < text.command_count; ++i) {
        const auto& command = text.commands[i];
        const auto* row = command_row(scene, command, x, y);
        if (!row || command.message_revision != row->message_revision) continue;
        MessageAuthorLayout header;
        if (!message_author_layout(scene, command, state, users, cache, theme, &header)) continue;
        const UiRect check = ui_rect_intersection(ui_app_badge_check(header.badge), command.clip);
        if (ui_rect_contains(check, x, y))
            return {message_text_command_owner(command), row->message_id, row->message_revision, check};
    }
    return {};
}

} // namespace maicord
