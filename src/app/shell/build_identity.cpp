#include "build_identity.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/memory.hpp"

// The installed version and the commit change with every commit: they are not compiled in but written into the
// linked image (kBuildIdentity), so a new commit relinks nothing.

namespace maicord::app_detail {
namespace {
// The linker's =stamp_identity step writes the version and 40 commit bytes after the 24-byte marker.
constexpr u32 kBuildIdentityCommitBytes = 40;
struct BuildIdentity {
    char marker[24];
    u64 version;
    char commit[kBuildIdentityCommitBytes];
};
static_assert(sizeof(BuildIdentity) == 24 + sizeof(u64) + kBuildIdentityCommitBytes,
              "=stamp_identity writes the version and 40 commit bytes after the 24-byte marker");
static_assert(kBuildCommitChars <= kBuildIdentityCommitBytes);
constexpr BuildIdentity kBuildIdentity{"MaiCord build identity:", 0, {}};
const BuildIdentity& build_identity() noexcept {
    const BuildIdentity* identity = &kBuildIdentity;
    __asm__("" : "+r"(identity));
    return *identity;
}
u32 append(char* text, u32 used, u32 capacity, const char* bytes, u32 count) noexcept {
    const u32 n = minimum(count, capacity - used);
    copy_bytes(text + used, bytes, n);
    return used + n;
}
u32 append_number(char* text, u32 used, u32 capacity, u64 value) noexcept {
    char digits[20];
    const u32 n = decimal_write(digits, value);
    return append(text, used, capacity, digits, n);
}
} // namespace

u32 application_build_version_text(Slice<char> output) noexcept {
    const BuildIdentity& identity = build_identity();
    char text[64];
    u32 used = 0;
    const u64 sequence = identity.version % 1000, base = identity.version / 1000;
    used = append_number(text, used, sizeof(text), base / 1000000);
    used = append(text, used, sizeof(text), ".", 1);
    used = append_number(text, used, sizeof(text), base / 1000 % 1000);
    used = append(text, used, sizeof(text), ".", 1);
    used = append_number(text, used, sizeof(text), base % 1000);
    if (sequence != 999) {
        used = append(text, used, sizeof(text), "-dev.", 5);
        used = append_number(text, used, sizeof(text), sequence);
    }
    const Utf8View commit = application_build_commit();
    if (commit.bytes) {
        used = append(text, used, sizeof(text), "+", 1);
        used = append(text, used, sizeof(text), commit.data, commit.bytes);
    }
    if (!output.data || used > output.count) return 0;
    copy_bytes(output.data, text, used);
    return used;
}

Utf8View application_build_commit() noexcept {
    const BuildIdentity& identity = build_identity();
    return {identity.commit, identity.commit[0] ? kBuildCommitChars : 0u};
}

const char* application_install_kind() noexcept {
#if defined(_WIN32)
    return "portable";
#else
    return "package";
#endif
}

} // namespace maicord::app_detail
