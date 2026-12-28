#pragma once

#include "maicord/core/base.hpp"
#include "maicord/core/slice.hpp"

namespace maicord::app_detail {

// Build identity written into the linked image by the build's =stamp_identity step: the installed version number
// and the source commit. Images without a stamp read version 0 and no commit.
inline constexpr u32 kBuildCommitChars = 7;

// "major.minor.patch" or "major.minor.patch-dev.N", followed by "+<commit>" when the commit is known.
u32 application_build_version_text(Slice<char> output) noexcept;
// The first kBuildCommitChars digits of the stamped commit, or empty without one.
Utf8View application_build_commit() noexcept;
// How this copy is installed ("portable" on Windows, "package" elsewhere).
const char* application_install_kind() noexcept;

} // namespace maicord::app_detail
