#include "cpu_stats.hpp"
#include "state.hpp"
#include "window_state.hpp"

#include "maicord/core/log_event.hpp"
#include "maicord/core/time.hpp"
#if defined(_WIN32)
#include "maicord/core/win32_kernel.hpp"
#include "maicord/core/win32_process.hpp"
#else
#include "maicord/sys/linux/libc.hpp"
#endif

namespace maicord::app_detail {
namespace {

constexpr u64 kCpuStatsIntervalMs = 1'000;

u64 g_last_tick_ms;
u64 g_last_cpu_us;
u64 g_frames_interval;
u64 g_frames_total;

u64 process_cpu_microseconds() noexcept {
#if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(current_process(), &created, &exited, &kernel, &user)) return 0;
    const u64 kernel_ticks = static_cast<u64>(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime;
    const u64 user_ticks = static_cast<u64>(user.dwHighDateTime) << 32 | user.dwLowDateTime;
    return (kernel_ticks + user_ticks) / 10;
#else
    TimeSpec time{};
    if (clock_gettime(kClockProcessCpu, &time) != 0) return 0;
    return static_cast<u64>(time.seconds) * 1'000'000ull + static_cast<u64>(time.nanoseconds) / 1'000ull;
#endif
}

const char* window_state_name() noexcept {
    if (!g_window_state.visible || g_window_state.minimized) return "hidden";
    if (g_window_state.covered) return "covered";
    return "presenting";
}

}

void application_cpu_stats_frame_presented() noexcept {
    ++g_frames_interval;
    ++g_frames_total;
}

void application_cpu_stats_tick(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active) return;
    if (!g_last_tick_ms) {
        g_last_tick_ms = now_ms ? now_ms : 1;
        g_last_cpu_us = process_cpu_microseconds();
        g_frames_interval = 0;
        return;
    }
    if (now_ms < g_last_tick_ms || now_ms - g_last_tick_ms < kCpuStatsIntervalMs) return;
    const u64 cpu_now = process_cpu_microseconds();
    const u64 elapsed_ms = now_ms - g_last_tick_ms;
    const u64 cpu_us = cpu_now >= g_last_cpu_us ? cpu_now - g_last_cpu_us : 0;
    const u64 frames = g_frames_interval;
    const u64 millipercent = elapsed_ms ? cpu_us * 100 / elapsed_ms : 0;
    const u64 values[]{frames, g_frames_total, elapsed_ms, cpu_us, frames ? cpu_us / frames : 0, millipercent};
    LogEvent("cpu_stats")
        .field("state", window_state_name())
        .fields("frames\0frames_total\0interval_ms\0cpu_us\0cpu_us_per_frame\0cpu_milli_percent", values)
        .write(LogLevel::info, "cpu");
    g_last_tick_ms = now_ms ? now_ms : 1;
    g_last_cpu_us = cpu_now;
    g_frames_interval = 0;
}

u64 application_cpu_stats_next_wake(u64 now_ms) noexcept {
    if (g_app.deep_sleep_active || !g_last_tick_ms) return 0;
    return g_last_tick_ms + kCpuStatsIntervalMs > now_ms ? g_last_tick_ms + kCpuStatsIntervalMs : now_ms;
}

}
