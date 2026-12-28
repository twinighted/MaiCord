// Loading a channel commits pages in the history decode pools and in the encoded media cache. A channel switch
// must return them: every decode pool is decommitted, and the encoded cache frees its entries and decommits the
// storage it reserved. Leased bytes stay until the codec lane returns its lease.
#include "chat/messages/history_decode.hpp"
#include "maicord/core/arena.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/virtual_memory.hpp"
#include "maicord/media/core/asset.hpp"
#include "maicord/media/core/encoded_cache.hpp"

namespace maicord {
namespace {

constexpr u32 kCacheEntries = 64;
constexpr u32 kCachePages = 64;
constexpr u32 kCacheBuckets = 256;

u32 committed_pool_bytes(const app_detail::HistoryDecodeStorage& storage) noexcept {
    u32 total = 0;
    for (u32 pool = 0; pool < app_detail::kHistoryDecodePoolCount; ++pool) total += storage.committed[pool];
    return total;
}

} // namespace

void test_channel_switch_memory(void (*check)(bool, const char*) noexcept) noexcept {
    using namespace app_detail;
    // --- Encoded media cache: loading pictures commits cache storage; Cache Clear / switching frees it. ---
    alignas(16) static EncodedMediaCacheEntry entries[kCacheEntries];
    static u16 page_owners[kCachePages];
    static u32 index_buckets[kCacheBuckets];
    constexpr u32 kStorageBytes = kCachePages * kEncodedMediaCachePageBytes;
    u8* storage = static_cast<u8*>(pages_reserve(kStorageBytes));
    check(storage != nullptr, "the encoded cache storage reservation exists");
    if (storage) {
        EncodedMediaCache cache{};
        encoded_media_cache_initialize(&cache, {entries, kCacheEntries}, {page_owners, kCachePages},
                                       {storage, kStorageBytes}, {index_buckets, kCacheBuckets}, true);
        static u8 picture[12'000];
        for (u32 i = 0; i < sizeof(picture); ++i) picture[i] = static_cast<u8>(i * 7u + 3u);
        const MediaAssetKey left_key = media_asset_guild_icon(1, 1, false);
        const MediaAssetKey right_key = media_asset_user_avatar(2, 1, false);
        const EncodedMediaCachePolicy policy{{reinterpret_cast<const u8*>("\"etag\""), 6}, 2'000, true, false};
        const auto stored = encoded_media_cache_store(&cache, left_key, {picture, sizeof(picture)}, policy);
        const auto stored_right = encoded_media_cache_store(&cache, right_key, {picture, sizeof(picture)}, policy);
        check(stored.stored() && stored_right.stored() && cache.entry_count == 2 && cache.committed_pages >= 6,
              "loading message pictures commits encoded media cache pages");
        EncodedMediaCacheLease lease = encoded_media_cache_acquire(&cache, right_key, 1'000);
        check(lease.acquired, "a decode lane holds a lease on the loaded picture");
        const u32 freed = encoded_media_cache_clear(&cache);
        check(freed == 1 && cache.entry_count == 1 && cache.committed_pages != 0 &&
                  !encoded_media_cache_find(&cache, left_key, 1'000).found() &&
                  !encoded_media_cache_find(&cache, right_key, 1'000).found(),
              "clearing the cache frees unleased pictures and hides leased ones");
        encoded_media_cache_release(&cache, &lease);
        check(cache.entry_count == 0, "the leased picture is freed when its lane returns the lease");
        encoded_media_cache_clear(&cache);
        check(cache.entry_count == 0 && cache.committed_pages == 0,
              "an idle cleared cache decommits all of its committed storage pages");
        // The next channel commits and stores again on the same reservation.
        const auto again = encoded_media_cache_store(&cache, left_key, {picture, sizeof(picture)}, policy);
        check(again.stored() && cache.entry_count == 1 && cache.committed_pages >= 3,
              "the next channel loads pictures into the same cache reservation");
        encoded_media_cache_clear(&cache);
        check(cache.entry_count == 0 && cache.committed_pages == 0, "a second clear returns the storage again");
        pages_release(storage, kStorageBytes);
    }

    // --- History decode pools: loading messages commits them; switching channels decommits all pools. ---
    static AccountUiRuntime ui;
    const ArenaAccount before = arena_account(ArenaTag::storage);
    check(app_detail::application_history_decode_storage_initialize(ui), "the decode scratch storage reserves");
    app_detail::HistoryDecodeStorage& decode = ui.history_decode_storage;
    const u32 messages_reserved = app_detail::history_decode_pool_reserve(
        decode, static_cast<u32>(app_detail::HistoryDecodePool::messages), kMessageHistoryRequestLimit);
    const u32 structurals_reserved = app_detail::history_decode_pool_reserve(
        decode, static_cast<u32>(app_detail::HistoryDecodePool::structurals), 40'000);
    const u32 text_reserved = app_detail::history_decode_pool_reserve(
        decode, static_cast<u32>(app_detail::HistoryDecodePool::text), 300'000);
    const u32 loaded_bytes = committed_pool_bytes(decode);
    check(messages_reserved != 0 && structurals_reserved != 0 && text_reserved != 0 &&
              loaded_bytes >= 300'000 + 160'000 &&
              arena_account(ArenaTag::storage).committed >= before.committed + loaded_bytes,
          "loading a page commits message, structural and text pages");
    app_detail::application_history_decode_storage_trim(ui);
    check(committed_pool_bytes(decode) == 0 && arena_account(ArenaTag::storage).committed == before.committed,
          "switching channels decommits every decode pool back to the baseline");
    // Decoding after the switch commits again, and a second switch returns the pages again.
    const u32 reloaded = app_detail::history_decode_pool_reserve(
        decode, static_cast<u32>(app_detail::HistoryDecodePool::text), 120'000);
    check(reloaded != 0 && committed_pool_bytes(decode) >= 120'000, "the next channel commits its own decode pages");
    app_detail::application_history_decode_storage_trim(ui);
    check(committed_pool_bytes(decode) == 0 && arena_account(ArenaTag::storage).committed == before.committed,
          "a repeated channel switch leaves no decode pages committed");
    app_detail::application_history_decode_storage_release(ui);
    const ArenaAccount after = arena_account(ArenaTag::storage);
    check(decode.base == nullptr && after.committed == before.committed && after.reserved == before.reserved &&
              after.arenas == before.arenas,
          "releasing the decode storage returns its reservation");
}

} // namespace maicord
