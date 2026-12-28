#include "maicord/core/win32_process.hpp"
#include "maicord/app/account/user_client_configuration.hpp"
#include "maicord/core/ascii.hpp"
#include "maicord/core/decimal.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/protocol/http/client_user_agent.hpp"

#include "maicord/platform/crypto/random.hpp"
#if defined(_WIN32)
#include "maicord/sys/registry.hpp"
#elif defined(__ANDROID__)
#include "maicord/app/account/client_identity_android.hpp"
#else
#include "maicord/app/account/client_identity_linux.hpp"
#endif

#include "maicord/core/win32_kernel.hpp"

namespace maicord {
namespace {

// Wipes the partly built storage.
inline UserClientConfigurationResult fail(UserClientConfigurationStorage* storage, UserClientConfigurationError error,
                                   u32 native_error = 0) noexcept {
    SecureZeroMemory(storage, sizeof(*storage));
    return UserClientConfigurationResult{native_error, error};
}

SRWLOCK launch_lock = SRWLOCK_INIT;
char launch_id[kGatewayUserLaunchIdBytes + 1]{};
char launch_signature[kGatewayUserLaunchIdBytes + 1]{};

// The launch signature's bits that flag detected client mods, all clear for
// an unmodified client (docs.discord.food, Client Properties).
constexpr u8 kLaunchSignatureModBits[] = {119, 108, 100, 91, 84, 75, 61, 55, 48, 38, 24, 11};

// The client supports English only: every locale it reports is en-US.
constexpr char kEnglishLocale[] = "en-US";
constexpr u32 kEnglishLocaleBytes = sizeof(kEnglishLocale) - 1;

u32 emit(const Utf8View& value, const Slice<char>& output) noexcept {
    if (value.bytes > output.count) return 0;
    copy_bytes(output.data, value.data, value.bytes);
    return value.bytes;
}

} // namespace

u32 client_host_locale(Utf8View, Slice<char> output) noexcept {
    return emit({kEnglishLocale, kEnglishLocaleBytes}, output);
}

u32 client_discord_locale(Utf8View, Slice<char> output) noexcept {
    return emit({kEnglishLocale, kEnglishLocaleBytes}, output);
}

u32 client_accept_language(Utf8View, Utf8View, Slice<char> output) noexcept {
    return emit({kEnglishLocale, kEnglishLocaleBytes}, output);
}

bool user_client_random_uuid(char* output) noexcept {
    u8 uuid[16];
    if (!secure_random_fill(Slice<u8>{uuid, sizeof(uuid)}).ok()) return false;
    uuid4_write(uuid, output);
    output[kGatewayUserLaunchIdBytes] = 0;
    SecureZeroMemory(uuid, sizeof(uuid));
    return true;
}

UserClientConfigurationResult user_client_configuration_initialize(
    UserClientConfigurationStorage* storage) noexcept {
    SecureZeroMemory(storage, sizeof(*storage));

    AcquireSRWLockExclusive(&launch_lock);
    if (!launch_id[0]) {
        u8 uuid[32];
        const SecureRandomResult random = secure_random_fill(Slice<u8>{uuid, sizeof(uuid)});
        if (!random.ok()) {
            SecureZeroMemory(uuid, sizeof(uuid));
            ReleaseSRWLockExclusive(&launch_lock);
            return UserClientConfigurationResult{static_cast<u32>(random.platform_status),
                                                 UserClientConfigurationError::random};
        }
        u8* signature = uuid + 16;
        // Bit n of the big-endian 128-bit value. None is a version or variant bit, which uuid4_write sets.
        for (const u8 bit : kLaunchSignatureModBits)
            signature[15 - bit / 8] = static_cast<u8>(signature[15 - bit / 8] & ~(1u << (bit % 8)));
        // The zero-initialized ids end in their NUL already.
        uuid4_write(uuid, launch_id);
        uuid4_write(signature, launch_signature);
        SecureZeroMemory(uuid, sizeof(uuid));
    }
    copy_bytes(storage->client_launch_id, launch_id, sizeof(launch_id));
    copy_bytes(storage->launch_signature, launch_signature, sizeof(launch_signature));
    ReleaseSRWLockExclusive(&launch_lock);
    // Built in place: the storage is zero, as the configuration's unset fields must be.
    GatewayUserClientConfiguration& configuration = storage->configuration;

#if defined(_WIN32)
    const u32 locale_bytes = client_host_locale({}, {storage->locale, kGatewayUserMaximumLocaleBytes});
    const Utf8View host_locale{storage->locale, locale_bytes};
    storage->discord_locale_bytes =
        client_discord_locale(host_locale, {storage->discord_locale, kGatewayUserMaximumLocaleBytes});
    storage->accept_language_bytes =
        client_accept_language(host_locale, {}, {storage->accept_language, kRestUserAcceptLanguageMaximumBytes});
    storage->timezone_bytes = host_iana_timezone({storage->timezone, sizeof(storage->timezone)});

    // os_version is major.minor.build, and the SDK version is its build.
    const WindowsVersion version = windows_version();
    char* const os_version = storage->os_version;
    u32 sdk_offset = decimal_write(os_version, version.major);
    os_version[sdk_offset++] = '.';
    sdk_offset += decimal_write(os_version + sdk_offset, version.minor);
    os_version[sdk_offset++] = '.';
    const u32 os_version_bytes = sdk_offset + decimal_write(os_version + sdk_offset, version.build);
    os_version[os_version_bytes] = 0;
    configuration.properties = GatewayUserProperties{
        utf8_literal("Windows"),
        utf8_literal(kClientBrowser),
        utf8_literal("stable"),
        utf8_literal(kClientVersion),
        Utf8View{storage->os_version, os_version_bytes},
        utf8_literal("x64"),
        utf8_literal("x64"),
        host_locale,
        Utf8View{storage->client_launch_id, kGatewayUserLaunchIdBytes},
        utf8_literal(kClientUserAgent),
        utf8_literal(kClientElectronVersion),
        Utf8View{storage->os_version + sdk_offset, os_version_bytes - sdk_offset},
        kClientBuildNumber,
        kClientNativeBuildNumber,
        Utf8View{storage->launch_signature, kGatewayUserLaunchIdBytes},
    };
    // os_build_revision: the update build revision (UBR) the desktop client
    // reports as os.buildRevision.
    DWORD revision = 0;
    DWORD revision_bytes = sizeof(revision);
    u32 revision_digits = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR",
                     RRF_RT_REG_DWORD, nullptr, &revision, &revision_bytes) == ERROR_SUCCESS)
        revision_digits = decimal_write(storage->os_build_revision, revision);
    configuration.properties.os_build_revision = Utf8View{storage->os_build_revision, revision_digits};
#elif defined(__ANDROID__)
    AndroidClientDevice device;
    android_client_device_read(&device);
    char vendor_id[kGatewayUserLaunchIdBytes + 1];
    if (!android_client_vendor_id(vendor_id)) return fail(storage, UserClientConfigurationError::random);
    const UserClientConfigurationResult host =
        android_client_identity_build(device, {vendor_id, kGatewayUserLaunchIdBytes}, storage,
                                      &configuration.properties);
    if (!host.ok()) return fail(storage, host.error, host.native_error);
    configuration.properties.client_launch_id = Utf8View{storage->client_launch_id, kGatewayUserLaunchIdBytes};
    configuration.properties.launch_signature = Utf8View{storage->launch_signature, kGatewayUserLaunchIdBytes};
#else
    LinuxClientEnvironmentBuffer environment_buffer;
    const LinuxClientEnvironment environment = linux_client_environment_read(&environment_buffer);
    const UserClientConfigurationResult host =
        linux_client_identity_build(environment, storage, &configuration.properties);
    if (!host.ok()) return fail(storage, host.error, host.native_error);
    configuration.properties.client_launch_id = Utf8View{storage->client_launch_id, kGatewayUserLaunchIdBytes};
    configuration.properties.launch_signature = Utf8View{storage->launch_signature, kGatewayUserLaunchIdBytes};
#endif
    configuration.status = GatewayUserStatus::online;
    // The writer only writes the scratch, which is wiped either way.
    u8 validation[kGatewayUserMaximumCommandBytes];
    const auto valid = gateway_write_user_identify({utf8_literal("metadata"), configuration.properties,
                                                    configuration.since_ms, configuration.status,
                                                    configuration.has_since, configuration.afk},
                                                   {validation, sizeof(validation)});
    SecureZeroMemory(validation, sizeof(validation));
    if (!valid.ok()) return fail(storage, UserClientConfigurationError::validation);
    return UserClientConfigurationResult{0, UserClientConfigurationError::none};
}

} // namespace maicord
