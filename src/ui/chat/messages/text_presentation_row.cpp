#include "text_presentation_internal.hpp"
#include "maicord/ui/chat/messages/unread_divider.hpp"
#include "maicord/core/time.hpp"
#include "maicord/ui/text/timestamp_format.hpp"
#include "maicord/ui/chat/messages/reaction_presentation.hpp"
#include "maicord/ui/chat/messages/component_layout.hpp"
#include "maicord/model/chat/message_poll_store.hpp"
#include "maicord/core/hash.hpp"
#include "maicord/model/guild/member_store.hpp"
#include "maicord/model/user/store.hpp"
#include "maicord/ui/shell/navigation_view.hpp"
#include "maicord/ui/text/measure_cache.hpp"

// Not machine-outlined: see text_presentation.cpp.
#pragma clang attribute push([[clang::no_outline]], apply_to = function)

namespace maicord {
using namespace text_presentation_detail;

namespace text_presentation_detail {
namespace {
constexpr CommandLook kLookStartThemed{.themed = true,
                                       .wrapping = TextWrapping::no_wrap,
                                       .overflow = TextOverflow::ellipsis};
constexpr CommandLook kLookStamp{.themed = true, .wrapping = TextWrapping::no_wrap, .slot = 1};
constexpr CommandLook kLookMiddleSecond{.vertical = UiTextAlignment::center,
                                        .wrapping = TextWrapping::no_wrap,
                                        .slot = 1,
                                        .overflow = TextOverflow::ellipsis};
constexpr CommandLook kLookMiddleClipped{.vertical = UiTextAlignment::center, .wrapping = TextWrapping::no_wrap};
// A touch thread card's "See Thread ›": the third command of the card, at its line's end.
constexpr CommandLook kLookThreadLink{.horizontal = UiTextAlignment::end,
                                      .vertical = UiTextAlignment::center,
                                      .wrapping = TextWrapping::no_wrap,
                                      .slot = 2};
// The unread divider's label sits in a fixed 24-DIP band with a fixed width: the interface's size.
constexpr CommandLook kLookDividerLabel{.horizontal = UiTextAlignment::end,
                                        .vertical = UiTextAlignment::center,
                                        .wrapping = TextWrapping::no_wrap,
                                        .overflow = TextOverflow::ellipsis,
                                        .interface_text = true};
bool append_rich_line(MessageTextPresentation* presentation, Utf8View text, UiTextFlowLayout* flow,
                      const Color& color, const UiWidgetReference& owner, const MessageRecord& record,
                      u16 measurement_index, MessageTextMeasurementKind measurement_kind) noexcept {
    if (text.bytes == 0) return true;
    UiRect rectangle{};
    if (!begin_item(presentation, flow, 0.0f, 0.0f, &rectangle)) return false;
    if (!append_command(presentation, text, kNoStyles, kNoSemantics, owner, rectangle, flow->clip_rectangle,
                        color, &record, measurement_index,
                        {.kind = measurement_kind, .minimum_height = 16.0f, .gap_after = 3.0f}))
        return false;
    return commit_last_command(presentation, flow);
}

// The name colour as Accessibility's Role Colors shows it: the role colour `rgb` (at the user-colour saturation) on
// names, else the fallback (the role colour is a dot before the name, or not shown).
Color role_name_color(const MessageSceneDisplay& display, u32 rgb, const Color& fallback) noexcept {
    return rgb && display.role_style == kMessageRoleColorsOnNames
               ? message_user_color(color_from_rgb24(rgb), display.user_color_desaturation)
               : fallback;
}

struct RetainedAuthorHeader {
    Utf8View text;
    ConstSlice<TextStyleSpan> styles;
};

RetainedAuthorHeader retain_author_header(MessageTextPresentation* presentation, Utf8View name,
                                          u64 timestamp_ms, u64 now_unix_seconds) noexcept {
    if (name.bytes == 0) return RetainedAuthorHeader{};
    char timestamp_storage[kMessageMarkdownTimestampMaximumBytes];
    // Discord mobile's header: the time alone today, "Yesterday at" and the time, else the date and the time; the
    // text is made again when the day changes.
    TimestampFormatResult timestamp{};
    if (timestamp_ms != 0 && kMessageTouchDisplay) {
        timestamp = format_timestamp_calendar(timestamp_ms / 1'000u, now_unix_seconds,
                                              Slice<char>{timestamp_storage, sizeof(timestamp_storage)});
        if (timestamp.ok && timestamp.next_update_unix_seconds != 0 &&
            (presentation->next_timestamp_update_unix_seconds == 0 ||
             timestamp.next_update_unix_seconds < presentation->next_timestamp_update_unix_seconds))
            presentation->next_timestamp_update_unix_seconds = timestamp.next_update_unix_seconds;
        if (timestamp.ok && timestamp.bytes > 9 && bytes_equal(timestamp_storage, "Today at ", 9)) {
            timestamp.bytes -= 9;
            for (u32 i = 0; i < timestamp.bytes; ++i) timestamp_storage[i] = timestamp_storage[i + 9];
        }
    } else if (timestamp_ms != 0) {
        timestamp = format_timestamp_local(timestamp_ms / 1'000u, 't', now_unix_seconds,
                                           Slice<char>{timestamp_storage, sizeof(timestamp_storage)});
    }
    const u32 separator = timestamp.ok && timestamp.bytes != 0 ? 1u : 0u;
    const u32 timestamp_bytes = separator != 0 ? timestamp.bytes : 0u;
    if (name.bytes + separator + timestamp_bytes > presentation->utf8.count - presentation->utf8_count ||
        1u + (timestamp_bytes != 0 ? 1u : 0u) > presentation->styles.count - presentation->style_count)
        return RetainedAuthorHeader{};
    const u32 text_begin = presentation->utf8_count;
    const u32 style_begin = presentation->style_count;
    copy_bytes(presentation->utf8.data + presentation->utf8_count, name.data, name.bytes);
    presentation->utf8_count += name.bytes;
    presentation->styles[presentation->style_count++] = TextStyleSpan{0, name.bytes, text_style_bold};
    if (separator != 0) {
        presentation->utf8.data[presentation->utf8_count++] = ' ';
        for (u32 index = 0; index < timestamp_bytes; ++index)
            presentation->utf8.data[presentation->utf8_count++] = timestamp_storage[index];
        presentation->styles[presentation->style_count++] =
            TextStyleSpan{name.bytes + separator, timestamp_bytes, text_style_subtext};
    }
    return RetainedAuthorHeader{
        Utf8View{presentation->utf8.data + text_begin, presentation->utf8_count - text_begin},
        ConstSlice<TextStyleSpan>{presentation->styles.data + style_begin,
                                  presentation->style_count - style_begin}};
}

RetainedAuthorHeader retain_styled_text(MessageTextPresentation* presentation, const Utf8View& text, u32 flags) noexcept {
    if (text.bytes == 0 ||
        text.bytes > presentation->utf8.count - presentation->utf8_count ||
        presentation->style_count >= presentation->styles.count)
        return RetainedAuthorHeader{};
    const u32 text_begin = presentation->utf8_count;
    copy_bytes(presentation->utf8.data + text_begin, text.data, text.bytes);
    presentation->utf8_count += text.bytes;
    presentation->styles[presentation->style_count] = TextStyleSpan{0, text.bytes, flags};
    return RetainedAuthorHeader{Utf8View{presentation->utf8.data + text_begin, text.bytes},
                                ConstSlice<TextStyleSpan>{presentation->styles.data + presentation->style_count++, 1}};
}
float result_card_text_width(const MessageScene& scene, const MessageRecord& record, const Utf8View& text, u32 flags,
                             u16 item, float constraint) noexcept {
    UiTextMeasureCache* cache = scene.polls ? scene.polls->measure : nullptr;
    const TextStyleSpan span{0, text.bytes, flags};
    UiTextMeasureValue value{};
    u64 signature = hash64_words(kHash64Seed, text.data, text.bytes);
    signature = hash64_mix(signature, flags);
    if (cache && constraint > 0.0f &&
        ui_text_measure_cache_measure(cache,
                                      {{record.id, signature, record.revision, item, scene.polls->backend_revision},
                                       text,
                                       ConstSlice<TextStyleSpan>{&span, 1},
                                       {constraint, kMaximumUiCoordinate},
                                       true},
                                      &value)
            .ok() &&
        ui_coordinate_valid(value.size.width) && value.size.width > 0.0f)
        return value.size.width;
    // Without a measurer, a generous per-byte estimate keeps the timestamp whole.
    return static_cast<float>(text.bytes) * ((flags & text_style_subtext) != 0 ? 7.0f : 9.0f);
}
// Search result cards have no day dividers, so the header carries the calendar
// timestamp ("Today at", "Yesterday at", or the short date) beside the name.
// Name and timestamp are separate commands laid out from measured widths: the
// timestamp always fits and follows the name, and a long name truncates first.
bool append_result_card_header(MessageTextPresentation* presentation, const MessageScene& scene,
                               const MessageSceneRowWidget& row, const UiRect& author, const UiRect& clip, const Color& color,
                               const MessageRecord& record, Utf8View name, u64 now_unix_seconds) noexcept {
    char storage[kMessageMarkdownTimestampMaximumBytes];
    const TimestampFormatResult stamp =
        record.timestamp_ms != 0
            ? format_timestamp_calendar(record.timestamp_ms / 1'000u, now_unix_seconds,
                                        Slice<char>{storage, sizeof(storage)})
            : TimestampFormatResult{};
    if (stamp.ok && stamp.next_update_unix_seconds != 0 &&
        (presentation->next_timestamp_update_unix_seconds == 0 ||
         stamp.next_update_unix_seconds < presentation->next_timestamp_update_unix_seconds))
        presentation->next_timestamp_update_unix_seconds = stamp.next_update_unix_seconds;
    const RetainedAuthorHeader retained_name = retain_styled_text(presentation, name, text_style_bold);
    const RetainedAuthorHeader retained_stamp =
        stamp.ok && stamp.bytes ? retain_styled_text(presentation, Utf8View{storage, stamp.bytes}, text_style_subtext)
                                : RetainedAuthorHeader{};
    if (retained_name.text.bytes == 0 || (stamp.ok && stamp.bytes && retained_stamp.text.bytes == 0))
        return fail(presentation, MessageTextPresentationError::capacity);
    const float width = ui_rect_width(author);
    const float stamp_width =
        retained_stamp.text.bytes
            ? result_card_text_width(scene, record, retained_stamp.text, text_style_subtext, 0x7473u, width)
            : 0.0f;
    const float name_width = result_card_text_width(scene, record, retained_name.text, text_style_bold, 0x6e6du, width);
    auto layout = message_result_card_header_layout(author.left, author.right, name_width, stamp_width);
    layout.name.top = layout.timestamp.top = author.top;
    layout.name.bottom = layout.timestamp.bottom = author.bottom;
    const UiWidgetReference owner{&scene.widgets, row.author};
    if (!append_command(presentation, retained_name.text, retained_name.styles, kNoSemantics,
                        owner, layout.name, clip, color, &record,
                        kInvalidMessageTextMeasurement, kLookStartThemed))
        return false;
    return !ui_rect_has_area(layout.timestamp) ||
           append_command(presentation, retained_stamp.text, retained_stamp.styles,
                          kNoSemantics, owner, layout.timestamp, clip, color, &record,
                          kInvalidMessageTextMeasurement, kLookStamp);
}

} // namespace
bool append_row(MessageTextPresentation* presentation, const MessageScene& scene,
                const MessageSceneRowWidget& row, const ChatStateStore& state,
                const UserStore* users, const NavigationView& navigation, const Theme& theme,
                u64 now_unix_seconds, bool forwarded, MessageTextPresentationStage skip) noexcept {
    if (row.redacted || scene.content_gated) return true;
    const MessageStore* const store = scene.timeline ? scene.timeline->store : nullptr;
    const MessageRecord* record = store ? message_store_resolve(*store, row.message) : nullptr;
    if (!record || record->id != row.message_id)
        return fail(presentation, MessageTextPresentationError::model);
    presentation->failure_message_id = record->id;
    presentation->failure_source_index = row.source_index;
    set_failure_context(presentation, MessageTextPresentationStage::row,
                        MessageTextPresentationOperation::resolve_layout);
    if (presentation->measurement_count >= presentation->measurements.count)
        return fail(presentation, MessageTextPresentationError::capacity);
    const UiLayoutNode* row_layout = message_scene_layout_node(scene, row.widget);
    const UiLayoutNode* reply = message_scene_layout_node(scene, row.reply);
    const UiLayoutNode* author = message_scene_layout_node(scene, row.author);
    const UiLayoutNode* content_layout = message_scene_layout_node(scene, row.content);
    // Rich groups exist only for rows that have such items (the item nodes
    // carry their own checks); the notice group is always present.
    const UiLayoutNode* notice = message_scene_layout_node(scene, row.notice);
    if (!row_layout || !reply || (!forwarded && !author) || !content_layout || !notice)
        return fail(presentation, MessageTextPresentationError::layout);

    // Rows clip to their own rectangle, never the viewport: overscan rows are
    // measured before they scroll in, and a scrolled projection stays exact.
    // The renderer limits paint to the viewport.
    const UiRect row_clip = row_layout->rectangle;
    const float text_left = content_layout->content_rectangle.left;
    const float text_width = ui_rect_width(content_layout->content_rectangle);
    // Transient zero-area rows are valid retained states. They must not poison
    // every other message by failing the atomic build.
    if (!ui_rect_has_area(row_clip) || text_width <= 0.0f) return true;
#if defined(MAICORD_TOUCH_SHELL)
    if (const UiRect date = message_scene_date_divider_rectangle(scene, row); ui_rect_has_area(date)) {
        const u32 start = presentation->utf8_count;
        const TimestampFormatResult label =
            format_long_date(record->timestamp_ms / 1'000u,
                             {presentation->utf8.data + start, presentation->utf8.count - start});
        constexpr CommandLook kLookDate{.horizontal = UiTextAlignment::center,
                                        .vertical = UiTextAlignment::center,
                                        .wrapping = TextWrapping::no_wrap,
                                        .overflow = TextOverflow::ellipsis,
                                        .interface_text = true};
        presentation->utf8_count += label.bytes;
        if (label.bytes &&
            !append_command(presentation, {presentation->utf8.data + start, label.bytes}, kNoStyles, kNoSemantics,
                            UiWidgetReference{&scene.widgets, row.widget}, date, row_clip,
                            ui_background_muted_text_color(theme), nullptr, kInvalidMessageTextMeasurement,
                            kLookDate))
            return false;
    }
#endif
    const auto divider = message_scene_unread_divider_rectangle(scene, row);
    if (ui_rect_has_area(divider)) {
        const auto geometry = ui_unread_divider_geometry(divider);
        if (!append_command(presentation, kUiUnreadDividerLabel, kNoStyles, kNoSemantics,
                            UiWidgetReference{&scene.widgets, row.widget}, geometry.label, row_clip,
                            ui_unread_divider_text_color(theme), nullptr, kInvalidMessageTextMeasurement,
                            kLookDividerLabel))
            return false;
    }

    Utf8View content{};
    Color content_color = theme.text_primary;
    const MessageLogReveal& log_reveal = message_log_reveal();
    const bool revealed = log_reveal.active && log_reveal.message_id == record->id && log_reveal.bytes;
    if (record->delivery == MessageDeliveryState::retained) {
        // A kept deleted row: a clear mark, with the saved text read from disk only after a click. The
        // revealed saved text is shown in the error red so it stands apart from live messages.
        content = revealed ? Utf8View{log_reveal.text, log_reveal.bytes} : utf8_literal("Message deleted");
        content_color = revealed ? theme.notification : ui_background_muted_text_color(theme);
    } else if (record->content_availability == MessageContentAvailability::available) {
        if (revealed && record->edited_timestamp_ms) {
            content = Utf8View{log_reveal.text, log_reveal.bytes};
            content_color = theme.notification;
        } else {
            content = message_store_content(*store, row.message);
        }
    } else if (record->content_availability == MessageContentAvailability::restricted) {
        content = utf8_literal("Message content is unavailable");
        content_color = ui_background_muted_text_color(theme);
    } else {
        content = utf8_literal("Loading…");
        content_color = ui_background_muted_text_color(theme);
    }
    if (record->delivery == MessageDeliveryState::pending) {
        content_color = ui_background_muted_text_color(theme);
    } else if (record->delivery == MessageDeliveryState::failed) {
        content_color = theme.notification;
    }
    const u16 measurement_index = static_cast<u16>(presentation->measurement_count++);
    MessageTextMeasurement& row_measurement = presentation->measurements[measurement_index];
    row_measurement.message_id = record->id;
    row_measurement.message_revision = record->revision;
    row_measurement.source_index = row.source_index;
    row_measurement.reply_height = 0.0f;
    row_measurement.content_height = 0.0f;
    row_measurement.forwarded = forwarded;
    row_measurement.rich_layout = row.rich_layout;
    row_measurement.items = &const_cast<MessageSceneRowWidget&>(row).rich_item_layout; // see append_row_isolated
    row_measurement.content_present = content.bytes != 0;
    for (u32 index = 0; index < kGatewayMessageReactionMaximum; ++index)
        row_measurement.reaction_widths[index] = row.reaction_widths[index];

    const MessageRichStore* rich_store = scene.timeline->rich_store;
    const MessageRichRecord* rich = rich_store
                                        ? (forwarded ? message_rich_store_snapshot(*rich_store, record->id)
                                                     : message_rich_store_find(*rich_store, record->id))
                                        : nullptr;
    if (rich && rich->message_revision != record->revision) rich = nullptr;
    const MessageMediaPolicyResult media_policy =
        rich ? message_scene_media_policy(
                   scene,
                   message_media_owner(*record, forwarded ? message_rich_store_find(*rich_store, record->id) : rich))
             : MessageMediaPolicyResult{MessageExplicitFilter::show, true};
    if (forwarded) {
        if (!rich) return fail(presentation, MessageTextPresentationError::model);
        content = message_rich_store_string(*rich_store, rich->snapshot.content);
        content_color = theme.text_primary;
        row_measurement.content_present = content.bytes != 0;
        UiRect label_rectangle = reply->content_rectangle;
        label_rectangle.left = minimum(label_rectangle.right - 1.0f, label_rectangle.left + 22.0f);
        if (!append_command(presentation, utf8_literal("Forwarded"), kNoStyles, kNoSemantics,
                            UiWidgetReference{&scene.widgets, row.reply}, label_rectangle, row_clip,
                            theme.text_secondary, record,
                            kInvalidMessageTextMeasurement, kLookMiddleClipped))
            return false;
    }
    if (rich && record->content_availability == MessageContentAvailability::available &&
        message_rich_embed_suppresses_content(*rich_store, *rich, content)) {
        reset_value<Utf8View>(&content);
        row_measurement.content_present = false;
    }
    if (!forwarded && rich && message_rich_has_header(*rich) && skip != MessageTextPresentationStage::reply) {
        set_failure_context(presentation, MessageTextPresentationStage::reply,
                            MessageTextPresentationOperation::initialize_flow);
        UiTextFlowLayout flow{};
        const float reply_indent = message_scene_reply_indent(scene);
        if (!initialize_flow(presentation, *reply, text_left + reply_indent, maximum(1.0f, text_width - reply_indent),
                             row_clip, &flow))
            return false;
        Utf8View label{};
        const bool interaction_header = rich->reference.state == GatewayMessageReferenceState::none;
        if (interaction_header) {
            label = member_nickname(*presentation, state, record->channel_id, rich->interaction.user_id);
            if (label.bytes == 0)
                label = message_rich_store_string(*rich_store, rich->interaction.user_name);
            if (label.bytes == 0) label = utf8_literal("Unknown user");
        } else if (rich->reference.state == GatewayMessageReferenceState::available) {
            label = member_nickname(*presentation, state, record->channel_id, rich->reference.author_id);
            if (label.bytes == 0)
                label = message_rich_store_string(*rich_store, rich->reference.author_name);
            if (label.bytes == 0 && users) {
                const auto* user = user_store_find(*users, rich->reference.author_id);
                if (user) label = user_store_name(*users, *user);
            }
            if (label.bytes == 0) label = utf8_literal("Reply");
        } else if (rich->reference.state == GatewayMessageReferenceState::deleted) {
            label = utf8_literal("The original message is deleted");
        } else {
            label = utf8_literal("The message did not load");
        }
        const bool reference_available = rich->reference.state == GatewayMessageReferenceState::available;
        const Utf8View reference_content = message_rich_store_string(*rich_store, rich->reference.content);
        // A resident poll keeps its question in the poll store, not the quote.
        Utf8View poll_question{};
        if (reference_available && !interaction_header && reference_content.bytes == 0 && scene.polls)
            if (const auto* poll = message_poll_store_find(*scene.polls->store, rich->reference.message_id))
                poll_question = message_poll_store_string(*scene.polls->store, poll->question);
        BuildContext reply_context{presentation, &state, users, &navigation, record, now_unix_seconds};
        // A quoted join, app-premium or poll-result notice reads as its system line, without an author name.
        const MessageReplyLeading leading = interaction_header ? MessageReplyLeading::avatar
                                                               : message_rich_reply_leading(rich->reference);
        RetainedReplySummary summary{};
        if (leading != MessageReplyLeading::avatar)
            summary = retain_quoted_system(presentation, rich->reference.message_id, label, reference_content,
                                           rich->reference.message_type);
        // A reply that points into a clip quotes the clip's title and the moment instead of the text.
        const bool media_mention = reference_available && !interaction_header &&
                                   (rich->reference.quote_flags & gateway_quote_media_mention) != 0;
        if (summary.text.bytes == 0 && media_mention)
            summary = retain_reply_media_mention(presentation, label,
                                                 (rich->reference.content_flags & gateway_reference_mentions_author) != 0,
                                                 reference_content);
        if (summary.text.bytes == 0)
            summary = interaction_header
                          ? retain_interaction_header(
                                presentation, label,
                                message_rich_store_string(*rich_store, rich->interaction.command_name),
                                message_interaction_chip(record->type))
                      : reference_available
                          ? retain_reply_summary(presentation, &reply_context, label, reference_content,
                                                 rich->reference.content_flags, rich->reference.message_type,
                                                 poll_question, rich->reference.quote_flags,
                                                 scene.display.reply_timestamps
                                                     ? ((rich->reference.message_id >> 22) + kSnowflakeEpochMilliseconds) / 1000u
                                                     : 0u)
                          : retain_reply_placeholder(presentation, label);
        const MessageReplyIcon reply_icon =
            reference_available && !interaction_header && leading == MessageReplyLeading::avatar && !media_mention
                ? message_rich_reply_icon(rich->reference.content_flags, rich->reference.message_type,
                                          reference_content.bytes == 0,
                                          poll_question.bytes != 0 ||
                                              (rich->reference.content_flags & gateway_reference_summary))
                : MessageReplyIcon::none;
        const UiWidgetReference owner{&scene.widgets, row.reply};
        // Role colours are server data and pass through every theme unchanged. The quoted author's name is muted;
        // the interaction header mutes its name when it lays the line out. Only names show the colour.
        const GuildMemberRecord* quoted =
            scene.display.role_style == kMessageRoleColorsOnNames
                ? channel_member(*presentation, state, record->channel_id, message_rich_header_user(*rich))
                : nullptr;
        const Color reply_author_color =
            role_name_color(scene.display, quoted ? quoted->role_color : 0u, theme.text_primary);
        const Color reply_name_color =
            interaction_header ? reply_author_color
                               : ui_theme_color_alpha(reply_author_color, kMessageReplyAuthorOpacity);
        if (summary.text.bytes == 0 ||
            !append_reply_line(presentation, summary.text, summary.styles, &flow, theme.text_primary,
                               reply_name_color, owner, *record, measurement_index,
                               TextOverflow::ellipsis,
                               reply_icon != MessageReplyIcon::none ? kMessageReplyIconGap + kMessageReplyIcon
                                                                    : 0.0f,
                               message_reply_leading_small(leading) ? kMessageReplyLeadingIconInset
                                                                    : kMessageReplyTextInset,
                               summary.semantics, message_scene_reply_line_height(scene))) {
            return false;
        }
        {
            const MessageTextCommand& line = presentation->commands[presentation->command_count - 1];
            row_measurement.items->reply_width =
                reply_icon != MessageReplyIcon::none
                    ? minimum(line.measured_width, ui_rect_width(line.rectangle))
                    : 0.0f;
        }
        if (!finish_flow(presentation, flow, &row_measurement.reply_height)) return false;
        saturating_accumulate(presentation->rich.replies);
    }

    // Compact rows: timestamp in the hanging-indent gutter, then the role dot ("Next to names") and the name
    // inline. Author avatars are removed.
    Utf8View compact_name{};
    Color compact_color{};
    u64 compact_avatar = 0;
    u32 compact_dot = 0;
    if (!forwarded && (!row.grouped || scene.display.compact) && users && record->author_id != 0 &&
        skip != MessageTextPresentationStage::author) {
        set_failure_context(presentation, MessageTextPresentationStage::author,
                            MessageTextPresentationOperation::append_command);
        const UserRecord* user = user_store_find(*users, record->author_id);
        const GuildMemberRecord* member =
            channel_member(*presentation, state, record->channel_id, record->author_id);
        Utf8View name = member ? guild_member_store_nickname(*member) : Utf8View{};
        if (name.bytes == 0 && user) name = user_store_name(*users, *user);
        if (name.bytes == 0 && record->delivery != MessageDeliveryState::authoritative)
            name = utf8_literal("You");
        Color author_color = record->delivery == MessageDeliveryState::failed ? theme.notification
                             : record->delivery == MessageDeliveryState::pending
                                 ? ui_background_muted_text_color(theme)
                                 : theme.text_primary;
        author_color = ui_foreground_color(theme, author_color);
        // Role colours are server data and pass through every theme unchanged.
        const u32 role_rgb =
            member && record->delivery == MessageDeliveryState::authoritative ? member->role_color : 0u;
        author_color = role_name_color(scene.display, role_rgb, author_color);
        // "Next to names": the role colour rides on the header as its inline role colour (a compact row's as a dot
        // cell); either way the dot comes before the name.
        const u32 dot_rgb = scene.display.role_style == kMessageRoleColorsDot ? role_rgb : 0u;
        if (scene.display.compact) {
            compact_name = name;
            compact_color = author_color;
            compact_avatar = 0;
            compact_dot = dot_rgb;
            if (!append_compact_timestamp(presentation, scene, row, row_clip, theme, *record, now_unix_seconds))
                return false;
        }
        const bool result_card_header = scene.result_cards && !scene.display.compact && name.bytes != 0;
        if (result_card_header && !append_result_card_header(presentation, scene, row, author->content_rectangle,
                                                             row_clip, author_color, *record, name,
                                                             now_unix_seconds))
            return false;
        const RetainedAuthorHeader header = scene.display.compact || result_card_header
                                                ? RetainedAuthorHeader{}
                                                : retain_author_header(presentation, name, record->timestamp_ms,
                                                                       now_unix_seconds);
        if (name.bytes != 0 && !scene.display.compact && !result_card_header &&
            (header.text.bytes == 0 ||
             !append_command_role(presentation, header.text, header.styles,
                                  kNoSemantics,
                                  UiWidgetReference{&scene.widgets, row.author}, author->content_rectangle,
                                  row_clip, author_color, record,
                                  kInvalidMessageTextMeasurement,
                                  kLookStartThemed,
                                  dot_rgb ? message_user_color(color_from_rgb24(dot_rgb), scene.display.user_color_desaturation)
                                          : kNoRoleColor))) {
            return false;
        }
    }

    Utf8View display_content = content;
    ConstSlice<TextStyleSpan> styles{};
    ConstSlice<MessageMarkdownSemantic> semantics{};
    set_failure_context(presentation, MessageTextPresentationStage::content,
                        MessageTextPresentationOperation::append_command);
    BuildContext context{presentation, &state, users, &navigation, record, now_unix_seconds};
    context.rich_store = rich_store;
    context.rich = rich;
    context.forwarded = forwarded;
    context.skip = skip;
    context.source_id = forwarded ? kRichTextSource | kForwardedTextSource | kRichTextBody : 0;
    const bool parse = (forwarded || record->content_availability == MessageContentAvailability::available) &&
                       content.bytes != 0;
    const bool system_row = !forwarded && message_type_is_system(record->type) &&
                            record->content_availability == MessageContentAvailability::available;
    const bool thinking = !forwarded && (record->flags & kMessageFlagLoading) != 0 && content.bytes == 0;
    // A local command message shows its status text as is ("Sending command...", the refusal), after a status icon.
    const bool command_status = !forwarded && !thinking && content.bytes != 0 &&
                                (record->type == 20 || record->type == 23) &&
                                record->delivery != MessageDeliveryState::authoritative;
    if (system_row) {
        if (!retain_system_text(presentation, state, users, *record, rich_store, rich, content, now_unix_seconds,
                                &display_content, &styles, &semantics))
            return false;
        content_color = ui_background_muted_text_color(theme);
        row_measurement.content_present = true;
    } else if (thinking || command_status) {
        // Deferred interaction response: the app "is thinking..." until 15 minutes after the message id, then
        // "The application did not respond" in the critical colour.
        bool failed = record->delivery == MessageDeliveryState::failed;
        Utf8View name{}, suffix = content;
        if (thinking) {
            constexpr u64 kInteractionResponseWindowSeconds = 15 * 60;
            const u64 expires = snowflake_timestamp_ms(record->id) / 1000 + kInteractionResponseWindowSeconds;
            failed = now_unix_seconds >= expires;
            if (!failed && (presentation->next_timestamp_update_unix_seconds == 0 ||
                            expires < presentation->next_timestamp_update_unix_seconds))
                presentation->next_timestamp_update_unix_seconds = expires;
            const UserRecord* app_user = users ? user_store_find(*users, record->author_id) : nullptr;
            name = failed ? Utf8View{} : app_user ? user_store_name(*users, *app_user) : utf8_literal("The app");
            suffix = failed ? utf8_literal("The app sent no reply") : utf8_literal(" is working...");
        }
        // An icon cell of EM SPACEs (one for the failure icon, two for the
        // three dots), a 4 DIP gap and a joiner, as link chips do.
        const Utf8View cell = failed ? utf8_literal("\xE2\x80\x83\xE2\x80\x85\xE2\x80\x8D")
                                     : utf8_literal("\xE2\x80\x83\xE2\x80\x83\xE2\x80\x85\xE2\x80\x8D");
        const u32 bytes = cell.bytes + name.bytes + suffix.bytes;
        if (bytes > presentation->utf8.count - presentation->utf8_count ||
            presentation->semantic_count >= presentation->semantics.count)
            return fail(presentation, MessageTextPresentationError::capacity);
        char* retained = presentation->utf8.data + presentation->utf8_count;
        copy_bytes(retained, cell.data, cell.bytes);
        copy_bytes(retained + cell.bytes, name.data, name.bytes);
        copy_bytes(retained + cell.bytes + name.bytes, suffix.data, suffix.bytes);
        presentation->utf8_count += bytes;
        display_content = {retained, bytes};
        auto& icon = presentation->semantics[presentation->semantic_count++];
        icon = MessageMarkdownSemantic{
            static_cast<u64>(failed ? MessageMarkdownChipIcon::failed : MessageMarkdownChipIcon::pending_dots), 0,
            failed ? 3u : 6u, 0, 0, MessageMarkdownSemanticKind::chip_icon, 0};
        semantics = {&icon, 1};
        if (failed) content_color = theme.notification;
        else presentation->status_dots = true;
        row_measurement.content_present = true;
    } else if (compact_name.bytes) {
        if (!compact_content(presentation, &context, compact_name, parse ? content : Utf8View{}, &display_content,
                             &styles, &semantics, compact_avatar, compact_dot))
            return false;
    } else if (parse && !parse_content(presentation, &context, content, &display_content, &styles, &semantics)) {
        return false;
    }
    // The edit label follows a message's text; one without text keeps it on a line below its accessories.
    const bool edited = !forwarded && !thinking && !command_status && !system_row &&
                        record->edited_timestamp_ms >= 1'000u &&
                        record->content_availability == MessageContentAvailability::available &&
                        record->delivery == MessageDeliveryState::authoritative;
    const bool edited_tail = edited && row.edited.slot != kInvalidUiWidgetSlot;
    const u64 edited_inline = edited && !edited_tail ? record->edited_timestamp_ms / 1'000u : 0u;
    if (edited_inline) row_measurement.content_present = true;
    if (!append_content_segments(presentation, scene, row, display_content, styles, semantics,
                                 parse && !system_row && !thinking && !command_status,
                                 content_layout->content_rectangle.top, text_left, text_width, row_clip, content_color,
                                 record, measurement_index, context.source_id,
                                 compact_name.bytes ? compact_color : kNoRoleColor, edited_inline))
        return false;

    if (!forwarded && (row.poll_unavailable || row.poll_content_revision) &&
        !append_poll_text(presentation, scene, row, theme, row_clip, record))
        return false;
    if (!forwarded && row.invite_item_count &&
        !append_invite_cards(presentation, scene, row, *record, state, theme, row_clip, measurement_index,
                             now_unix_seconds))
        return false;
    row_measurement.rich_layout.edited = row_measurement.items->edited_height = 0.0f;
    if (edited_tail && !append_edited_tail(presentation, scene, row, row_clip, theme, *record, measurement_index))
        return false;
    if (!rich) {
        return append_annotations(presentation, scene, row, *record, theme, row_clip, measurement_index, forwarded,
                                  0.0f);
    }
    if (!append_rich_media_text(context, scene, row, theme, row_clip, measurement_index, text_width,
                                media_policy))
        return false;

    MessageReactionTextItem reaction_items[kGatewayMessageReactionMaximum]; // the build writes the first item_count
    set_failure_context(presentation, MessageTextPresentationStage::reaction,
                        MessageTextPresentationOperation::build_reactions);
    const MessageReactionPresentationResult reaction_result =
        !message_rich_display().reactions || skip == MessageTextPresentationStage::reaction
            ? MessageReactionPresentationResult{}
            : message_reaction_presentation_build(
        scene, row, *rich_store, *rich,
        Slice<char>{presentation->utf8.data + presentation->utf8_count,
                    presentation->utf8.count - presentation->utf8_count},
        Slice<MessageReactionTextItem>{reaction_items, kGatewayMessageReactionMaximum});
    if (!reaction_result.ok()) {
        const MessageTextPresentationError reaction_error =
            reaction_result.error == MessageReactionPresentationError::capacity
                ? MessageTextPresentationError::capacity
            : reaction_result.error == MessageReactionPresentationError::layout
                ? MessageTextPresentationError::layout
                : MessageTextPresentationError::model;
        return fail(presentation, reaction_error);
    }
    presentation->utf8_count += reaction_result.utf8_bytes;
    for (u32 index = 0; index < reaction_result.item_count; ++index) {
        const MessageReactionTextItem& item = reaction_items[index];
        if (!append_command(
                presentation, item.text, kNoStyles, kNoSemantics,
                UiWidgetReference{&scene.widgets, item.widget}, item.content_rectangle, row_clip,
                item.selected ? theme.text_primary : ui_background_muted_text_color(theme), record,
                measurement_index,
                {.kind = MessageTextMeasurementKind::reaction,
                 .vertical = UiTextAlignment::center,
                 .wrapping = TextWrapping::no_wrap,
                 .slot = static_cast<u8>(index)})) {
            return false;
        }
        saturating_accumulate(presentation->rich.reactions);
    }

    if (row.rich_layout.thread > 0.0f && rich->thread.id) {
        const auto* node = message_scene_layout_node(scene, row.thread);
        if (!node) return fail(presentation, MessageTextPresentationError::layout);
        const UiRect card = message_thread_card_rectangle(node->rectangle);
        const float left = card.left + kMessageThreadCardPaddingDips + 30.0f;
        const float right = maximum(left + 1.0f, card.right - kMessageThreadCardPaddingDips);
        const UiWidgetReference owner{&scene.widgets, row.thread};
        Utf8View name = message_rich_store_string(*rich_store, rich->thread.name);
        if (!name.bytes) name = utf8_literal("Thread");
        if (kMessageTouchDisplay) {
            // Discord mobile's card: the name from the card's padding, "See Thread ›" at the line's end in the link
            // colour, and under them, body-sm, the counts, or "There are no messages in this thread yet." in italics
            // while it has none.
            constexpr Utf8View kSee = utf8_literal("See Thread \xE2\x80\xBA");
            constexpr float kSeeWidth = 100.0f;
            const float start = card.left + kMessageThreadCardPaddingDips,
                        end = maximum(start + 1.0f, card.right - kMessageThreadCardPaddingDips),
                        see = maximum(start, end - kSeeWidth);
            char counts[96];
            const u32 count_bytes =
                rich->thread.message_count ? message_thread_card_detail(rich->thread, {counts, sizeof(counts)}) : 0;
            Utf8View line = utf8_literal("No messages in this thread.");
            if (count_bytes && !retain_text(presentation, {counts, count_bytes}, &line)) return false;
            if (!append_marked(presentation, name, TextStyleSpan{0, name.bytes, text_style_bold}, nullptr, owner,
                               {start, card.top + 8.0f, maximum(start + 1.0f, see - 8.0f), card.top + 26.0f},
                               row_clip, theme.text_primary, record, kInvalidMessageTextMeasurement, kLookMiddle) ||
                !append_marked(presentation, kSee, TextStyleSpan{0, kSee.bytes, text_style_bold}, nullptr, owner,
                               {see, card.top + 8.0f, end, card.top + 26.0f}, row_clip, theme.tokens.text.link,
                               record, kInvalidMessageTextMeasurement, kLookThreadLink) ||
                !append_marked(presentation, line,
                               TextStyleSpan{0, line.bytes, kTextStyleSizeCodeSm | (count_bytes ? 0u : text_style_italic)},
                               nullptr, owner, {start, card.top + 27.0f, end, card.top + 43.0f}, row_clip,
                               theme.text_secondary, record, kInvalidMessageTextMeasurement, kLookMiddleSecond))
                return false;
        } else {
            char detail[96];
            const u32 detail_bytes = message_thread_card_detail(rich->thread, {detail, sizeof(detail)});
            const Utf8View meta = detail_bytes ? Utf8View{detail, detail_bytes} : utf8_literal("Open thread");
            const bool single = !detail_bytes && !rich->thread.name.bytes;
            Utf8View retained{};
            if (!single && !retain_text(presentation, meta, &retained)) return false;
            if (!append_marked(presentation, name, TextStyleSpan{0, name.bytes, text_style_bold}, nullptr, owner,
                               {left, card.top + (single ? 16.0f : 8.0f), right, card.top + (single ? 34.0f : 26.0f)},
                               row_clip, theme.text_primary, record, kInvalidMessageTextMeasurement, kLookMiddle) ||
                (!single &&
                 !append_command(presentation, retained, kNoStyles, kNoSemantics, owner,
                                 {left, card.top + 27.0f, right, card.top + 43.0f}, row_clip, theme.text_secondary,
                                 record, kInvalidMessageTextMeasurement, kLookMiddleSecond)))
                return false;
        }
    }
    if (rich->truncations != 0 && skip != MessageTextPresentationStage::notice) {
        set_failure_context(presentation, MessageTextPresentationStage::notice,
                            MessageTextPresentationOperation::resolve_layout, 0);
        const UiWidgetHandle item_widget =
            message_scene_rich_item_widget(row, MessageSceneRichItemKind::notice, 0);
        const UiLayoutNode* item_layout = message_scene_layout_node(scene, item_widget);
        UiTextFlowLayout flow{};
        if (!item_layout ||
            !initialize_flow(presentation, *item_layout, item_layout->content_rectangle.left,
                             ui_rect_width(item_layout->content_rectangle), row_clip, &flow) ||
            !ui_text_flow_advance(&flow, 4.0f) ||
            !append_rich_line(presentation, utf8_literal("Some content can't be shown"), &flow,
                              ui_background_muted_text_color(theme),
                              UiWidgetReference{&scene.widgets, item_widget}, *record,
                              measurement_index, MessageTextMeasurementKind::notice) ||
            !finish_flow(presentation, flow, &row_measurement.items->heights[kMessageRichNoticeItemOffset])) {
            return false;
        }
        row_measurement.rich_layout.notice = row_measurement.items->heights[kMessageRichNoticeItemOffset];
    }
    return append_annotations(presentation, scene, row, *record, theme, row_clip, measurement_index, forwarded,
                              rich->truncations != 0
                                  ? row_measurement.items->heights[kMessageRichNoticeItemOffset]
                                  : 0.0f);
}
} // namespace text_presentation_detail
} // namespace maicord
#pragma clang attribute pop
