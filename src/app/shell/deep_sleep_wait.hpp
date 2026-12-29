#pragma once

#include "maicord/os/wait.hpp"

namespace maicord::app_detail {

// The Deep Sleep wait set: the account handles, then the platform quit signal when the platform has one.
// Linux uses a descriptor for it; Windows has none (application_platform_quit_signal is null there). A null
// entry in a Windows wait set makes MsgWaitForMultipleObjectsEx fail, which would end the process instead of
// sleeping, so the signal is only added when it exists. `quit_index` is where it landed; compare the returned
// count with it to know whether it is in the set.
inline u32 deep_sleep_add_quit_signal(Waitable* handles, u32 count, u32* quit_index, Waitable quit_signal) noexcept {
    *quit_index = count;
    if (quit_signal) handles[count++] = quit_signal;
    return count;
}

} // namespace maicord::app_detail
