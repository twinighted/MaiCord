// The Linux desktop client's identity: the host-derived client properties of docs.discord.food/reference (Client
// Properties), read as discord_desktop_core and the web client read them.
#include "maicord/app/account/client_identity_linux.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/utf.hpp"
#include "maicord/protocol/http/client_user_agent.hpp"
#include "maicord/sys/linux/calls.hpp"
#include "maicord/sys/linux/process.hpp"

namespace maicord {
namespace {

// The longest environment-derived text kept of a window manager's two parts: a longer one reads as unset.
constexpr u32 kPartBytes = 120;

Utf8View environment_view(const char* name) noexcept {
    const char* value = environment_get(name);
    return {value, c_string_length(value)};
}

bool environment_nonempty(const char* name) noexcept {
    const char* value = environment_get(name);
    return value && *value;
}

u32 emit(Utf8View text, Slice<char> output) noexcept {
    if (text.bytes >= output.count) return 0;
    if (text.bytes) copy_bytes(output.data, text.data, text.bytes);
    output.data[text.bytes] = 0;
    return text.bytes;
}

// Text that fits `limit` bytes and is valid UTF-8; the values the writer would refuse are treated as absent.
bool usable(Utf8View text, u32 limit) noexcept {
    return text.data && text.bytes <= limit && utf8_validate(text).valid;
}

// The first line of text that starts with `key` and "=", its remainder after the "="; null data when none follows
// `from` (an offset, moved past the line).
Utf8View next_assignment(Utf8View text, Utf8View key, u32* from) noexcept {
    for (u32 line = *from; line < text.bytes;) {
        u32 end = line;
        while (end < text.bytes && text.data[end] != '\n') ++end;
        const u32 length = end - line;
        const u32 next = end + 1;
        if (length > key.bytes && bytes_equal(text.data + line, key.data, key.bytes) &&
            text.data[line + key.bytes] == '=') {
            *from = next;
            return {text.data + line + key.bytes + 1, length - key.bytes - 1};
        }
        line = next;
    }
    *from = text.bytes;
    return {};
}

// os-release's PRETTY_NAME as the client's /^PRETTY_NAME="?([^"\n]+)"?$/m reads it.
Utf8View pretty_name(Utf8View os_release) noexcept {
    u32 from = 0;
    for (;;) {
        const Utf8View rest = next_assignment(os_release, utf8_literal("PRETTY_NAME"), &from);
        if (!rest.data) return {};
        u32 first = rest.bytes && rest.data[0] == '"' ? 1u : 0u;
        u32 last = first;
        while (last < rest.bytes && rest.data[last] != '"') ++last;
        if (last == first) continue;
        const u32 after = last < rest.bytes ? last + 1 : last;
        if (after == rest.bytes) return {rest.data + first, last - first};
    }
}

Utf8View lsb_description(Utf8View lsb_release) noexcept {
    u32 from = 0;
    Utf8View value = ascii_trim(next_assignment(lsb_release, utf8_literal("DISTRIB_DESCRIPTION"), &from));
    if (value.bytes >= 2 && (value.data[0] == '"' || value.data[0] == '\'') &&
        value.data[value.bytes - 1] == value.data[0])
        value = {value.data + 1, value.bytes - 2};
    return value;
}

// The text of a file up to buffer's capacity, null data when it cannot be read.
Utf8View read_text(const char* path, char* buffer, u32 capacity) noexcept {
    const long file = sys_open(path, kOpenReadOnly);
    if (syscall_failed(file)) return {};
    u32 size = 0;
    while (size < capacity) {
        const long got = sys_read(static_cast<int>(file), buffer + size, capacity - size);
        if (syscall_failed(got) || got == 0) break;
        size += static_cast<u32>(got);
    }
    sys_close(static_cast<int>(file));
    return {buffer, size};
}

}

LinuxClientEnvironment linux_client_environment_read(LinuxClientEnvironmentBuffer* buffer) noexcept {
    LinuxClientEnvironment environment{};
    Utsname name{};
    if (!syscall_failed(sys_uname(&name))) {
        u32 bytes = 0;
        while (bytes < sizeof(name.release) - 1 && name.release[bytes]) ++bytes;
        copy_bytes(buffer->kernel_release, name.release, bytes);
        buffer->kernel_release[bytes] = 0;
        environment.kernel_release = {buffer->kernel_release, bytes};
    }
    environment.xdg_current_desktop = environment_view("XDG_CURRENT_DESKTOP");
    environment.gdm_session = environment_view("GDMSESSION");
    environment.xdg_session_type = environment_view("XDG_SESSION_TYPE");
    environment.flatpak = environment_nonempty("FLATPAK_ID");
    environment.snap = environment_nonempty("SNAP") || environment_nonempty("SNAP_NAME");
    environment.appimage = environment_nonempty("APPIMAGE") || environment_nonempty("APPDIR");
    environment.lsb_release = read_text("/etc/lsb-release", buffer->lsb_release, sizeof(buffer->lsb_release));
    environment.os_release = read_text("/etc/os-release", buffer->os_release, sizeof(buffer->os_release));
    return environment;
}

u32 linux_client_system_locale(const LinuxClientEnvironment&, Slice<char> output) noexcept {
    return emit(utf8_literal("en-US"), output);
}

u32 linux_client_window_manager(const LinuxClientEnvironment& environment, Slice<char> output) noexcept {
    const auto part = [](Utf8View value) noexcept {
        return usable(value, kPartBytes) ? value : utf8_literal("unknown");
    };
    const Utf8View desktop = part(environment.xdg_current_desktop);
    const Utf8View session = part(environment.gdm_session);
    if (desktop.bytes + 1 + session.bytes >= output.count) return 0;
    copy_bytes(output.data, desktop.data, desktop.bytes);
    output.data[desktop.bytes] = ',';
    copy_bytes(output.data + desktop.bytes + 1, session.data, session.bytes);
    const u32 bytes = desktop.bytes + 1 + session.bytes;
    output.data[bytes] = 0;
    return bytes;
}

u32 linux_client_distro(const LinuxClientEnvironment& environment, Slice<char> output) noexcept {
    // Missing files read as empty text, which names nothing.
    Utf8View description = ascii_trim(lsb_description(environment.lsb_release));
    if (!description.bytes) description = ascii_trim(pretty_name(environment.os_release));
    if (!description.bytes || !usable(description, kGatewayUserMaximumHostBytes)) return 0;
    return emit(description, output);
}

Utf8View linux_client_runtime_environment(const LinuxClientEnvironment& environment) noexcept {
    if (environment.flatpak) return utf8_literal("flatpak");
    if (environment.snap) return utf8_literal("snap");
    if (environment.appimage) return utf8_literal("appimage");
    return utf8_literal("native");
}

// $XDG_SESSION_TYPE, "unknown" when unset; empty when set and empty.
static Utf8View linux_client_display_server(const LinuxClientEnvironment& environment) noexcept {
    if (!environment.xdg_session_type.data) return utf8_literal("unknown");
    return usable(environment.xdg_session_type, kGatewayUserMaximumRuntimeBytes) ? environment.xdg_session_type
                                                                                 : Utf8View{};
}

UserClientConfigurationResult linux_client_identity_build(const LinuxClientEnvironment& environment,
                                                          UserClientConfigurationStorage* storage,
                                                          GatewayUserProperties* properties) noexcept {
    // The client supports English only: en-US on every host.
    const u32 locale_bytes = client_host_locale({}, {storage->locale, kGatewayUserMaximumLocaleBytes});
    if (!locale_bytes) return {0, UserClientConfigurationError::locale};
    const Utf8View host_locale{storage->locale, locale_bytes};
    storage->discord_locale_bytes =
        client_discord_locale(host_locale, {storage->discord_locale, kGatewayUserMaximumLocaleBytes});
    storage->accept_language_bytes =
        client_accept_language(host_locale, {}, {storage->accept_language, kRestUserAcceptLanguageMaximumBytes});
    storage->timezone_bytes = host_iana_timezone({storage->timezone, sizeof(storage->timezone)});

    // os.release(): the kernel release.
    const Utf8View release = environment.kernel_release;
    if (!release.data || !release.bytes || release.bytes > kGatewayUserMaximumVersionBytes ||
        !utf8_validate(release).valid)
        return {0, UserClientConfigurationError::version};
    emit(release, {storage->os_version, sizeof(storage->os_version)});

    const u32 manager_bytes =
        linux_client_window_manager(environment, {storage->window_manager, sizeof(storage->window_manager)});
    const u32 distro_bytes = linux_client_distro(environment, {storage->distro, sizeof(storage->distro)});
    const u32 display_bytes = emit(linux_client_display_server(environment),
                                   {storage->display_server, sizeof(storage->display_server)});

    *properties = GatewayUserProperties{
        utf8_literal(kClientOperatingSystem),
        utf8_literal(kClientBrowser),
        utf8_literal("stable"),
        utf8_literal(kClientVersion),
        Utf8View{storage->os_version, release.bytes},
        // Discord ships the Linux client for x86-64 only, and MaiCord's Linux build is x86-64.
        utf8_literal("x64"),
        utf8_literal("x64"),
        host_locale,
        {},
        utf8_literal(kClientUserAgent),
        utf8_literal(kClientElectronVersion),
        {},
        kClientBuildNumber,
        kClientNativeBuildNumber,
        {},
        {},
        {},
        true,
        Utf8View{storage->window_manager, manager_bytes},
        Utf8View{storage->distro, distro_bytes},
        linux_client_runtime_environment(environment),
        Utf8View{storage->display_server, display_bytes},
    };
    return {0, UserClientConfigurationError::none};
}

}
