// Regressions reported in live use: a hidden loading spinner kept its frame clock armed (the client never went
// idle), and Add Reaction on the hover toolbar opened the picker for another message.
#include "maicord/app/chat/messages/timeline.hpp"
#include "maicord/app/chat/messages/message_log_reveal.hpp"
#include "../../support/test_output.hpp"
#include "../../support/ui_scene_fixtures.hpp"
#include "maicord/model/chat/message_store.hpp"
#include "maicord/model/chat/reaction_preferences.hpp"
#include "maicord/ui/chat/messages/action_bar.hpp"
#include "maicord/ui/chat/messages/presentation.hpp"
#include "maicord/ui/chat/messages/scene.hpp"
#include "maicord/ui/chat/messages/system_text.hpp"
#include "maicord/ui/chat/messages/text_presentation.hpp"
#include "maicord/model/chat/chat_state.hpp"
#include "maicord/ui/shell/navigation_view.hpp"
#include "maicord/ui/core/paint.hpp"
#include "maicord/ui/theme/theme.hpp"
#include "maicord/ui/widgets/spinner.hpp"
#include "../../support/message_timeline_fixture.hpp"

namespace maicord {
namespace {
using Check = void (*)(bool, const char*) noexcept;

void test_spinner_clock(Check check) noexcept {
    UiSpinnerClock clock{};
    // A visible spinner samples a phase and arms the next 32 ms step.
    const bool first = ui_spinner_clock_tick(&clock, 1'000, true, false);
    check(first && clock.visible && clock.phase == ui_spinner_phase(1'000, false) &&
              clock.wake_ms == ui_spinner_next_wake(1'000, true, false) && clock.wake_ms > 1'000 &&
              !ui_spinner_clock_due(clock, clock.wake_ms - 1) && ui_spinner_clock_due(clock, clock.wake_ms),
          "spinner clock: a visible loading spinner arms its next frame and becomes due on time");
    const u64 wake = clock.wake_ms;
    check(ui_spinner_clock_tick(&clock, wake, true, false) && clock.wake_ms > wake,
          "spinner clock: each due frame arms the next");
    check(!ui_spinner_clock_tick(&clock, clock.wake_ms + 5, false, false) && !clock.visible && !clock.wake_ms &&
              !ui_spinner_clock_due(clock, ~u64{0} >> 1),
          "spinner clock: hiding the spinner disarms the clock so nothing polls");
    check(ui_spinner_clock_tick(&clock, 5'000, true, true) && !clock.wake_ms && clock.phase == 0 &&
              !ui_spinner_clock_due(clock, 6'000),
          "spinner clock: reduced motion paints a still spinner without scheduling frames");
}

struct TimelineFixture : MessageTimelineStorage<2, 128> {
    MessageScene scene;
    UiWidget widgets[2 * kMessageSceneWidgetsPerRow + 1];
    UiLayoutNode layout_nodes[2 * kMessageSceneWidgetsPerRow + 1];
    ReactionPreferenceStore preferences;
};

bool timeline_ready(TimelineFixture& f, UiRect viewport) noexcept {
    const u32 units = ui_extent_units(kUiBootstrapMessageRowHeight);
    return f.open_store() &&
           message_store_upsert(&f.store, MessageInput{71, 7, 9, 1'700'000'000'000ull, 0, utf8_literal("first"), 0})
               .ok() &&
           message_store_upsert(&f.store, MessageInput{72, 7, 10, 1'700'000'500'000ull, 0, utf8_literal("second"), 0})
               .ok() &&
           f.open_timeline(2, units, ui_extent_units(360.0f), true) &&
           message_scene_initialize_owned(&f.scene, &f.timeline, kMessageSceneTestRows, 2,
                                          Slice<UiWidget>{f.widgets, 2 * kMessageSceneWidgetsPerRow + 1},
                                          Slice<UiLayoutNode>{f.layout_nodes, 2 * kMessageSceneWidgetsPerRow + 1}) &&
           message_scene_update(&f.scene, viewport).ok() && f.scene.count == 2 &&
           reaction_preferences_initialize(&f.preferences);
}

bool open_bar(TimelineFixture& f, MessageActionBar* bar, u32 row) noexcept {
    const auto& widget = f.scene.rows[row];
    const auto* record = message_store_find_record(f.store, widget.message_id);
    return record && message_action_bar_open(bar, f.scene, {widget.message_id, widget.widget, widget.source_index},
                                             *record, &f.preferences)
                         .ok();
}

// The toolbar of the second message: its Add Reaction button targets that message.
void test_add_reaction_target(Check check) noexcept {
    static TimelineFixture f{};
    static MessageActionBar bar{};
    const UiRect viewport{312.0f, 48.0f, 1040.0f, 700.0f};
    if (!timeline_ready(f, viewport) || !open_bar(f, &bar, 1)) {
        check(false, "add reaction: timeline fixture");
        return;
    }
    u32 add = kMessageActionBarNoItem;
    for (u32 i = 0; i < bar.item_count; ++i)
        if (bar.items[i].action == MessageActionBarAction::add_reaction) add = i;
    const auto cell = add < bar.item_count ? bar.items[add].rectangle : UiRect{};
    const auto hit = message_action_bar_hit_test(bar, (cell.left + cell.right) * .5f, (cell.top + cell.bottom) * .5f);
    check(hit.action == MessageActionBarAction::add_reaction && hit.message_id == f.scene.rows[1].message_id,
          "add reaction: the toolbar button targets its own message");
}
void test_message_log_reveal_presentation(Check check) noexcept {
    static TimelineFixture f{};
    const UiRect viewport{312.0f, 48.0f, 1040.0f, 700.0f};
    const u32 units = ui_extent_units(kUiBootstrapMessageRowHeight);
    message_log_reveal_clear();
    message_log_wipe();
    // Seed the on-disk log the real click handler reads: 71 is deleted after "saved deleted",
    // 72 was edited from "edited original" to "edited new".
    MessageLogRecord log{};
    log.operation = message_log_create;
    log.id = 71;
    log.channel_id = 7;
    log.author_id = 9;
    log.timestamp_ms = 1'700'000'000'000ull;
    log.content = utf8_literal("saved deleted");
    message_log_observe(nullptr, log);
    log.operation = message_log_delete;
    log.content = {};
    message_log_observe(nullptr, log);
    log = {};
    log.operation = message_log_create;
    log.id = 72;
    log.channel_id = 7;
    log.author_id = 10;
    log.timestamp_ms = 1'700'000'500'000ull;
    log.content = utf8_literal("edited original");
    message_log_observe(nullptr, log);
    log.operation = message_log_edit;
    log.edited_timestamp_ms = 1'700'000'900'000ull;
    log.content = utf8_literal("edited new");
    message_log_observe(nullptr, log);
    bool ok = f.open_store() &&
              message_store_upsert(&f.store, MessageInput{71, 7, 9, 1'700'000'000'000ull, 0,
                                                          utf8_literal("saved deleted"), 0,
                                                          MessageContentAvailability::available,
                                                          MessageDeliveryState::retained})
                  .ok() &&
              message_store_upsert(&f.store, MessageInput{72, 7, 10, 1'700'000'500'000ull, 1'700'000'900'000ull,
                                                          utf8_literal("edited new"), 0})
                  .ok() &&
              f.open_timeline(2, units, ui_extent_units(360.0f), true) &&
              message_scene_initialize_owned(&f.scene, &f.timeline, kMessageSceneTestRows, 2,
                                             Slice<UiWidget>{f.widgets, 2 * kMessageSceneWidgetsPerRow + 1},
                                             Slice<UiLayoutNode>{f.layout_nodes, 2 * kMessageSceneWidgetsPerRow + 1}) &&
              message_scene_update(&f.scene, viewport).ok() && f.scene.count == 2;
    check(ok, "message log reveal: timeline fixture builds deleted and edited rows");
    if (!ok) {
        message_log_wipe();
        return;
    }

    static MessageTextPresentation presentation{};
    static MessageTextCommand commands[kMaximumMessageTextCommands];
    static char utf8[kMaximumMessageTextUtf8Bytes];
    static TextStyleSpan styles[kMaximumMessageTextStyleSpans];
    static MessageMarkdownSemantic markdown[kMaximumMessageTextSemantics];
    static MessageTextMeasurement measurements[kMaximumMessageTextMeasurements];
    static MessageTextSpoilerReveal reveals[kMaximumMessageTextSpoilerReveals];
    static u32 byte_styles[kMessageTextByteStyleScratchCapacity];
    message_text_presentation_initialize(
        &presentation, {commands, kMaximumMessageTextCommands}, {utf8, kMaximumMessageTextUtf8Bytes},
        {styles, kMaximumMessageTextStyleSpans}, {markdown, kMaximumMessageTextSemantics},
        {measurements, kMaximumMessageTextMeasurements}, {reveals, kMaximumMessageTextSpoilerReveals},
        {byte_styles, kMessageTextByteStyleScratchCapacity});
    static const ChatStateStore state{};
    static const NavigationView navigation{};
    constexpr u64 now = 1'700'001'000ull;
    const auto same_color = [](const Color& a, const Color& b) noexcept {
        return a.red == b.red && a.green == b.green && a.blue == b.blue && a.alpha == b.alpha;
    };
    const auto command_is = [&](Utf8View text, const Color& color) noexcept {
        for (u32 i = 0; i < presentation.command_count; ++i) {
            const MessageTextCommand& command = presentation.commands[i];
            if (command.text_bytes != text.bytes) continue;
            bool same = true;
            for (u32 j = 0; j < text.bytes; ++j) same = same && command.text_data[j] == text.data[j];
            if (same && same_color(command.color, color)) return true;
        }
        return false;
    };
    const auto command_starts_with = [&](Utf8View text, const Color& color) noexcept {
        for (u32 i = 0; i < presentation.command_count; ++i) {
            const MessageTextCommand& command = presentation.commands[i];
            if (command.text_bytes < text.bytes) continue;
            bool same = true;
            for (u32 j = 0; j < text.bytes; ++j) same = same && command.text_data[j] == text.data[j];
            if (same && same_color(command.color, color)) return true;
        }
        return false;
    };
    const auto build = [&]() noexcept {
        return message_text_presentation_build(&presentation, f.scene, state, nullptr, navigation,
                                               kDefaultTheme, now)
            .ok();
    };
    const Utf8View placeholder = utf8_literal("Message deleted");
    const Utf8View current_edited = utf8_literal("edited new");
    const Utf8View saved_deleted = utf8_literal("saved deleted");
    const Utf8View original_edited = utf8_literal("edited original");
    const Color& red = kDefaultTheme.notification;
    const Color& normal = kDefaultTheme.text_primary;
    const Color& muted = kDefaultTheme.text_secondary;
    char lookup_text[64];
    MessageLogLookup lookup{};
    const bool deleted_saved = message_log_lookup(71, lookup_text, sizeof(lookup_text), &lookup) && lookup.deleted &&
                               !lookup.edited &&
                               utf8_equal(Utf8View{lookup_text, lookup.bytes}, saved_deleted);
    const bool edited_saved = message_log_lookup(72, lookup_text, sizeof(lookup_text), &lookup) && lookup.edited &&
                              !lookup.deleted &&
                              utf8_equal(Utf8View{lookup_text, lookup.bytes}, original_edited);
    check(deleted_saved && edited_saved,
          "message log reveal: the seeded disk log returns the deleted text and the edited original");

    const auto toggle = [&](u64 message_id) noexcept {
        return message_log_reveal_toggle(message_id, [&]() noexcept { return build(); });
    };
    bool built = build();
    check(built && command_is(placeholder, muted) && !command_is(placeholder, red) &&
              command_starts_with(current_edited, normal) && !command_starts_with(current_edited, red),
          "message log reveal: the unrevealed deleted row shows its placeholder and the edited row its new text");

    // A click on the deleted row goes through the shared UI toggle: it reads the saved text from disk,
    // sets the reveal and rebuilds the projection in the refresh callback.
    const bool deleted_revealed = toggle(71);
    check(deleted_revealed && command_is(saved_deleted, red) && !command_is(placeholder, muted),
          "message log reveal: clicking the deleted row renders its saved text in notification red after refresh");

    const bool edited_revealed = toggle(72);
    check(edited_revealed && command_starts_with(original_edited, red) &&
              !command_starts_with(current_edited, normal),
          "message log reveal: clicking the edited row renders its original text in notification red after refresh");

    const bool cleared = toggle(72);
    check(cleared && command_is(placeholder, muted) && command_starts_with(current_edited, normal) &&
              !command_is(saved_deleted, red) && !command_starts_with(original_edited, red),
          "message log reveal: clicking again clears the reveal back to the placeholder and current edited text");

    bool refreshed = false;
    const bool missing = message_log_reveal_toggle(999, [&]() noexcept {
        refreshed = true;
        return true;
    });
    check(!missing && !refreshed, "message log reveal: a message without saved log text changes nothing");
    static PaintStream paint{};
    MessageMediaCommand media_commands[16];
    MessageMediaCommandStream media{{media_commands, 16}, 0};
    const bool painted = built && paint_stream_initialize(&paint) && paint_stream_reset(&paint, 1400.0f, 900.0f) &&
                         message_presentation_build(f.scene, kDefaultTheme, &paint, &media, &presentation);
    check(painted && !paint.rejected, "message log reveal: the message presentation paints without a rejected draw");
    message_log_reveal_clear();
    message_log_wipe();
}
void test_dm_call_message_paints(Check check) noexcept {
    static TimelineFixture f{};
    const UiRect viewport{312.0f, 48.0f, 1040.0f, 700.0f};
    const u32 units = ui_extent_units(kUiBootstrapMessageRowHeight);
    MessageInput call{};
    call.id = 72;
    call.channel_id = 7;
    call.author_id = 10;
    call.timestamp_ms = 1'700'000'500'000ull;
    call.content = utf8_literal("");
    call.type = message_type_call;
    bool ok = f.open_store() &&
              message_store_upsert(&f.store, MessageInput{71, 7, 9, 1'700'000'000'000ull, 0, utf8_literal("first"), 0}).ok() &&
              message_store_upsert(&f.store, call).ok() &&
              f.open_timeline(2, units, ui_extent_units(360.0f), true) &&
              message_scene_initialize_owned(&f.scene, &f.timeline, kMessageSceneTestRows, 2,
                                             Slice<UiWidget>{f.widgets, 2 * kMessageSceneWidgetsPerRow + 1},
                                             Slice<UiLayoutNode>{f.layout_nodes, 2 * kMessageSceneWidgetsPerRow + 1});
    MessageSceneIntro intro{};
    ok = ok && message_scene_intro_compose(&intro, MessageSceneIntroKind::direct_message, 7,
                                           utf8_literal("Bob"), utf8_literal("bob"), 9, false);
    if (ok) message_scene_set_intro(&f.scene, &intro, nullptr);
    ok = ok && message_scene_update(&f.scene, viewport).ok() && f.scene.count == 2 &&
         f.scene.rows[1].message_id == 72;
    check(ok, "DM call message: scene updates");
    static PaintStream paint{};
    const bool ready = paint_stream_initialize(&paint) && paint_stream_reset(&paint, 1400.0f, 900.0f);
    MessageMediaCommand commands[16];
    MessageMediaCommandStream media{{commands, 16}, 0};
    const bool built = ready && message_presentation_build(f.scene, kDefaultTheme, &paint, &media, nullptr);
    check(built && !paint.rejected, "DM call message: presentation builds without a rejected paint");
}
} // namespace

void test_timeline_overlay_regressions(void (*check)(bool, const char*) noexcept) noexcept {
    test_dm_call_message_paints(check);
    test_message_log_reveal_presentation(check);
    test_spinner_clock(check);
    test_add_reaction_target(check);
}
} // namespace maicord

namespace {
maicord::u32 g_timeline_failures;
void check_timeline_overlay(bool valid, const char* label) noexcept {
    maicord::test_check(&g_timeline_failures, valid, label);
}
}

MAICORD_TEST_ENTRY(maicord_timeline_overlay_regressions_entry) {
    using namespace maicord;
    g_timeline_failures = 0;
    test_timeline_overlay_regressions(check_timeline_overlay);
    test_exit(g_timeline_failures, "timeline overlay regressions");
}
