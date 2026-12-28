#pragma once
#include "maicord/gpu/api.hpp"
#include "maicord/platform/window/window.hpp"

namespace maicord::app_detail {
// The start of a session in the log, all under "[start]": a "==== MaiCord <version> start ==== system=<windows|linux>
// backend=<d3d11|gles>" line, then the build, the system and the machine; the display line once the window exists, the
// GPU line (backend, adapter or GL renderer, WARP) once the device does (startup_gpu.cpp) and the install line once the
// window exists. Versions, models, counts and the locale only: no user names, paths, tokens or account ids.
void application_log_start_record() noexcept;
void application_log_start_display(Window window) noexcept;
void application_log_start_gpu(GpuDevice* device) noexcept;
// How this copy is installed ("portable" on Windows, "package" elsewhere).
void application_log_start_install() noexcept;
}
