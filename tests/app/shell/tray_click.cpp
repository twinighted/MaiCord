// A click on the notification-area icon (issue #31): the window in use hides to the tray, any other window comes to
// the front (desktop_tray_click). The headless window gives the show state the client's sink reads, and the activation
// events arrive as the sink observes them (src/app/shell/window_state.hpp).
#include "../../support/test_output.hpp"
#include "../../support/window_fixture.hpp"
#include "shell/window_state.hpp"
#include "shell/deep_sleep_wait.hpp"
#include "maicord/app/shell/auto_deep_sleep_policy.hpp"

MAICORD_TEST_ENTRY(maicord_tray_click_entry) {
    using namespace maicord;
    using namespace maicord::app_detail;
    u32 failures = 0;
    const auto check = [&failures](bool valid, const char* label) noexcept { test_check(&failures, valid, label); };

    const Window window = window_test::open();
    window_show(window, ShowMode::show);
    application_window_observe_position(window, window_state(window));
    application_window_observe_activation(true, 1'000);
    check(application_window_tray_click(true, 61'000) == DesktopTrayClick::hide,
          "the shown, active window hides to the tray");
    check(application_window_tray_click(false, 61'000) == DesktopTrayClick::reveal,
          "without the icon the window never hides");

    // Windows: the press on the notification area activates the taskbar before the click arrives.
    application_window_observe_activation(false, 70'000);
    check(application_window_tray_click(true, 70'120) == DesktopTrayClick::hide,
          "a window the click itself deactivated hides");
    check(application_window_tray_click(true, 72'000) == DesktopTrayClick::reveal,
          "a shown window behind other windows comes to the front");

    window_show(window, ShowMode::hide);
    application_window_observe_position(window, window_state(window));
    check(application_window_tray_click(true, 70'120) == DesktopTrayClick::reveal, "a hidden window shows");
    window_test::close();

    // The headless window has no minimized state.
    check(desktop_tray_click(true, true, true, true, 0) == DesktopTrayClick::reveal, "a minimized window is restored");

    // Auto Deep Sleep: hidden starts the timer, input restarts it, shown cancels it; after a wake it waits for a show.
    AutoDeepSleepPolicy sleep{};
    auto_deep_sleep_observe(sleep, true, 5'000);
    check(auto_deep_sleep_deadline(sleep, true, 1, 5'000) == 0, "shown window has no Auto Deep Sleep deadline");
    auto_deep_sleep_observe(sleep, false, 10'000);
    check(auto_deep_sleep_deadline(sleep, true, 1, 10'000) == 70'000 &&
              !auto_deep_sleep_due(sleep, true, 1, 69'999) && auto_deep_sleep_due(sleep, true, 1, 70'000),
          "hiding starts Auto Deep Sleep one minute later");
    auto_deep_sleep_input(sleep, false, 40'000);
    check(auto_deep_sleep_deadline(sleep, true, 1, 40'000) == 100'000 &&
              !auto_deep_sleep_due(sleep, true, 1, 99'999),
          "input while hidden restarts the Auto Deep Sleep timer");
    check(auto_deep_sleep_deadline(sleep, false, 1, 40'000) == 0,
          "Auto Deep Sleep off clears its deadline");
    check(auto_deep_sleep_delay_ms(0) == 60'000 && auto_deep_sleep_delay_ms(99) == 60'000 &&
              auto_deep_sleep_delay_ms(60) == 3'600'000,
          "Auto Deep Sleep minutes clamp to one through sixty");
    auto_deep_sleep_observe(sleep, true, 45'000);
    check(auto_deep_sleep_deadline(sleep, true, 5, 45'000) == 0,
          "showing the window cancels the Auto Deep Sleep timer");
    auto_deep_sleep_wait_shown(sleep);
    auto_deep_sleep_observe(sleep, false, 50'000);
    check(auto_deep_sleep_deadline(sleep, true, 1, 50'000) == 0,
          "after a Deep Sleep wake a still hidden window does not re-sleep before it is shown");
    auto_deep_sleep_observe(sleep, true, 55'000);
    auto_deep_sleep_observe(sleep, false, 60'000);
    check(auto_deep_sleep_deadline(sleep, true, 2, 60'000) == 180'000,
          "after being shown once Auto Deep Sleep arms again with the chosen minutes");

    // Deep Sleep has no periodic timer of its own; only account-owned deadlines shorten its wait. Wake waits for the
    // show, minimize/restore arm it again, and both tray click and an RPC forward share the leave-asleep path.
    check(kDeepSleepWaitTimeoutMs == 0xFFFF'FFFFu,
          "Deep Sleep has no periodic timeout of its own");
    // Windows has no quit descriptor: adding a null handle to MsgWaitForMultipleObjectsEx fails and closed the
    // process as soon as Deep Sleep began. The wait set only takes the signal when the platform has one.
    Waitable deep_sleep_handles[4]{};
    u32 deep_sleep_quit = 0;
    deep_sleep_handles[0] = reinterpret_cast<Waitable>(static_cast<usize>(1));
    check(deep_sleep_add_quit_signal(deep_sleep_handles, 1, &deep_sleep_quit, nullptr) == 1 &&
              deep_sleep_quit == 1,
          "Deep Sleep adds no null quit handle on a platform without a quit signal");
    const Waitable quit_signal = reinterpret_cast<Waitable>(static_cast<usize>(2));
    check(deep_sleep_add_quit_signal(deep_sleep_handles, 1, &deep_sleep_quit, quit_signal) == 2 &&
              deep_sleep_quit == 1 && deep_sleep_handles[1] == quit_signal,
          "Deep Sleep includes the quit signal when the platform has one");
    check(!auto_deep_sleep_due(sleep, true, 1, 119'999) && auto_deep_sleep_due(sleep, true, 1, 120'000),
          "a hidden minimized window sleeps at the chosen deadline");
    auto_deep_sleep_wait_shown(sleep);
    check(auto_deep_sleep_deadline(sleep, true, 1, 200'000) == 0,
          "waking from Deep Sleep disarms the timer until the window shows");
    auto_deep_sleep_observe(sleep, true, 210'000);
    auto_deep_sleep_observe(sleep, false, 220'000);
    check(auto_deep_sleep_deadline(sleep, true, 1, 220'000) == 280'000,
          "minimize/restore re-arms Auto Deep Sleep after the wake");
    check(desktop_tray_click(true, false, false, true, 0) == DesktopTrayClick::reveal,
          "a tray click reveals a hidden window from Deep Sleep");

    // Hidden/minimized frame pacing: at most one changed frame per second; shown windows are never paced here.
    check(hidden_frame_allowed(true, true, 0, 100) && hidden_frame_deadline(true, true, 0, 100) == 0,
          "a shown window keeps normal on-demand frames");
    check(!hidden_frame_allowed(false, false, 0, 100) && hidden_frame_deadline(false, false, 0, 100) == 0,
          "a hidden window with nothing changed skips the redraw");
    check(hidden_frame_allowed(false, true, 0, 100) && hidden_frame_deadline(false, true, 0, 100) == 100 &&
              !hidden_frame_allowed(false, true, 100, 1'099) && hidden_frame_allowed(false, true, 100, 1'100) &&
              hidden_frame_deadline(false, true, 100, 500) == 1'100,
          "a hidden window redraws a change at most once per second");
    test_exit(failures, "tray click");
}
