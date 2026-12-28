#include "maicord/ui/chat/messages/interaction.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/model/chat/message_rich_store.hpp"
#include "maicord/ui/chat/messages/rich_layout.hpp"
#include "maicord/ui/text/measure_cache.hpp"

namespace maicord {

namespace {
// The quoted author's avatar left of a reply line; none in the compact display (a reply badge instead).
UiRect reply_avatar(const MessageScene& scene, const UiRect& line) noexcept {
    if (scene.display.compact) return {};
    const float left = line.left - kMessageReplyTextInset, cy = (line.top + line.bottom) * .5f;
    return {left, cy - kMessageInteractionAvatar * .5f, left + kMessageInteractionAvatar,
            cy + kMessageInteractionAvatar * .5f};
}
} // namespace

// Application interaction headers are removed: no layout, paint, hit or anchor.
bool message_interaction_layout(const MessageScene&, const MessageTextCommand&, const UserStore&,
                                UiTextMeasureCache*, const Theme&, MessageInteractionLayout* out) noexcept {
    if (out) reset_value(out);
    return false;
}

bool message_interaction_paint(const MessageInteractionLayout&, const MessageTextCommand&, const Theme&,
                               PaintStream*) noexcept {
    return false;
}

MessageInteractionHit message_interaction_hit_test(const MessageScene&, const MessageTextPresentation&,
                                                   const UserStore&, UiTextMeasureCache*, const Theme&, float,
                                                   float) noexcept {
    return {};
}

bool message_interaction_command_anchor(const MessageScene&, const MessageTextPresentation&, const UserStore&,
                                        UiTextMeasureCache*, const Theme&, u64, UiRect* anchor) noexcept {
    if (anchor) reset_value(anchor);
    return false;
}

MessageInteractionHit message_reply_author_hit_test(const MessageScene& scene,
                                                    const MessageTextPresentation& text,
                                                    UiTextMeasureCache* cache, float x, float y) noexcept {
    if (!scene.active || !scene.timeline->rich_store || !ui_rect_contains(scene.viewport, x, y)) return {};
    for (u32 i = 0; i < text.command_count; ++i) {
        const auto& command = text.commands[i];
        if (command.measurement_kind != MessageTextMeasurementKind::reply || !command.styles_count ||
            command.styles_data[0].byte_offset || !(command.styles_data[0].flags & text_style_inline_role_color) ||
            command.styles_data[0].byte_count > command.text_bytes || command.owner_manager != &scene.widgets ||
            !ui_rect_contains(ui_rect_intersection(command.clip, scene.viewport), x, y))
            continue;
        const auto* row = message_scene_resolve(scene, command.owner_handle);
        if (!row || !ui_widget_handle_equal(command.owner_handle, row->reply) ||
            command.message_id != row->message_id ||
            command.message_revision != row->message_revision)
            continue;
        const auto* record = message_store_resolve(*scene.timeline->store, row->message);
        const auto* rich = record ? message_rich_store_find(*scene.timeline->rich_store, record->id) : nullptr;
        if (!rich || rich->message_revision != record->revision || !rich->reference.author_id ||
            rich->reference.state != GatewayMessageReferenceState::available ||
            message_rich_reply_leading(rich->reference) != MessageReplyLeading::avatar)
            continue;
        const Utf8View name{command.text_data, command.styles_data[0].byte_count};
        const TextStyleSpan span{0, name.bytes, text_style_bold};
        UiTextMeasureValue value{};
        const bool measured =
            cache && ui_text_measure_cache_measure(
                         cache,
                         {{rich->reference.author_id, hash64_words(kHash64Seed, name.data, name.bytes), 0, 0x4952, 0},
                          name,
                          {&span, 1},
                          {maximum(1.f, ui_rect_width(command.rectangle)), 64},
                          true,
                          ui_text_face_chat(UiTextFace::normal)},
                         &value)
                         .ok();
        const UiRect avatar = reply_avatar(scene, command.rectangle);
        const UiRect name_rectangle{command.rectangle.left, command.rectangle.top,
                                    minimum(command.rectangle.right,
                                            command.rectangle.left + (measured ? value.size.width + 2.0f : name.bytes * 8.0f)),
                                    command.rectangle.bottom};
        const UiRect hit_rectangle = ui_rect_contains(avatar, x, y) ? avatar : name_rectangle;
        if (ui_rect_contains(ui_rect_intersection(hit_rectangle, command.clip), x, y))
            return {ui_rect_contains(avatar, x, y) ? MessageInteractionTarget::avatar : MessageInteractionTarget::name,
                    rich->reference.author_id, 0, record->id, record->channel_id, hit_rectangle};
    }
    return {};
}
} // namespace maicord
