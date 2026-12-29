#include "page_common.hpp"
#include "maicord/core/scratch_pages.hpp"

namespace maicord::app_detail::server_settings {

void release_uri(u8** uri, u32* bytes) noexcept {
    if (*uri) pages_release(*uri);
    *uri = nullptr;
    *bytes = 0;
}

bool file_uri(const Picked& picked, u8** uri, u32* bytes) noexcept {
    if (*uri) return true;
    const auto kind = picked.info.source_kind;
    const u32 size = guild_image_data_uri_bytes(kind, picked.bytes);
    auto* made = size ? static_cast<u8*>(commit_pages(size)) : nullptr;
    if (!made || guild_image_write_data_uri(kind, {picked.data, picked.bytes}, {made, size}) != size) {
        if (made) pages_release(made);
        return false;
    }
    *uri = made;
    *bytes = size;
    return true;
}

bool image_uri(GuildImageProfile profile, const Picked& picked, u8** uri, u32* bytes) noexcept {
    if (*uri) return true;
    const u32 size = guild_image_data_uri_bytes(picked.info.kind, picked.info.bytes);
    auto* made = size ? static_cast<u8*>(commit_pages(size)) : nullptr;
    GuildImageInfo info{};
    if (!made || !application_guild_image_probe(profile, {picked.data, picked.bytes}, &info, {made, size})) {
        if (made) pages_release(made);
        return false;
    }
    *uri = made;
    *bytes = size;
    return true;
}

} // namespace maicord::app_detail::server_settings
