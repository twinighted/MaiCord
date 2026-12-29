#pragma once

#include "maicord/core/base.hpp"

namespace maicord::app_detail {

// Per-second CPU/frame/window-state logging: "[cpu] cpu_stats state=presenting frames=N frames_total=N
// interval_ms=N cpu_us=N cpu_us_per_frame=N cpu_milli_percent=N". Deep Sleep stops the cadence.
void application_cpu_stats_frame_presented() noexcept;
void application_cpu_stats_tick(u64 now_ms) noexcept;
u64 application_cpu_stats_next_wake(u64 now_ms) noexcept;

}
