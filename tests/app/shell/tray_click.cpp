// A click on the notification-area icon (issue #31): the window in use hides to the tray, any other window comes to
// the front (desktop_tray_click). The headless window gives the show state the client's sink reads, and the activation
// events arrive as the sink observes them (src/app/shell/window_state.hpp).
#include "../../support/test_output.hpp"
#include "../../support/window_fixture.hpp"
#include "shell/window_state.hpp"
#include "shell/deep_sleep_wait.hpp"
#include "maicord/app/shell/auto_deep_sleep_policy.hpp"
#include "maicord/platform/window/coverage.hpp"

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

    // Coverage decision seam: the Win32 probe logic (foreground handle and grid point owners) is testable without a
    // desktop, so popup and grid false positives/negatives fail here.
    const auto base_probe = []() noexcept {
        CoverageProbe probe{};
        probe.window_visible = true;
        probe.window_minimized = false;
        probe.window_rect_valid = true;
        probe.window_rect = {100, 100, 500, 400};
        for (auto& owner : probe.points) owner = CoveragePointOwner::other;
        return probe;
    };
    CoverageProbe probe = base_probe();
    check(window_coverage_decision(probe), "coverage: a grid of other windows covers the window");
    probe.foreground_present = true;
    probe.foreground_is_window = true;
    check(!window_coverage_decision(probe), "coverage: the window as foreground is never covered");
    probe = base_probe();
    probe.foreground_present = true;
    probe.foreground_root_valid = true;
    probe.foreground_root_visible = true;
    probe.foreground_root_rect_valid = true;
    probe.foreground_root_rect = {0, 0, 1'000, 1'000};
    check(window_coverage_decision(probe), "coverage: an unowned foreground root covering the rect covers it");
    probe.foreground_root_owned_by_window = true;
    for (auto& owner : probe.points) owner = CoveragePointOwner::self;
    check(!window_coverage_decision(probe),
          "coverage: an owned foreground popup covering the rect is not another window covering it");
    probe = base_probe();
    probe.foreground_present = true;
    probe.foreground_root_valid = true;
    probe.foreground_root_visible = true;
    probe.foreground_root_rect_valid = true;
    probe.foreground_root_rect = {100, 100, 300, 400};
    check(window_coverage_decision(probe), "coverage: a partial foreground rect still falls back to the grid");
    probe.points[0] = CoveragePointOwner::self;
    check(!window_coverage_decision(probe), "coverage: a grid point owned by this window means not covered");
    probe.points[0] = CoveragePointOwner::none;
    check(!window_coverage_decision(probe), "coverage: a grid point no window owns means not covered");
    probe = base_probe();
    probe.window_visible = false;
    check(!window_coverage_decision(probe), "coverage: a hidden window is not covered");
    probe = base_probe();
    probe.window_minimized = true;
    check(!window_coverage_decision(probe), "coverage: a minimized window is not covered");
    probe = base_probe();
    probe.window_rect = {10, 10, 10, 50};
    check(!window_coverage_decision(probe), "coverage: an empty window rectangle is not covered");
    const CoveragePoint top_left = coverage_grid_point({100, 200, 500, 400}, 0);
    const CoveragePoint center = coverage_grid_point({100, 200, 500, 400}, 12);
    const CoveragePoint bottom_right = coverage_grid_point({100, 200, 500, 400}, 24);
    check(top_left.x == 120 && top_left.y == 210 && center.x == 300 && center.y == 300 &&
              bottom_right.x == 480 && bottom_right.y == 390,
          "coverage: the 5x5 grid samples the inset fractions of the window rectangle");
    test_exit(failures, "tray click");
}
