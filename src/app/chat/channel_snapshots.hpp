#pragma once

#include "maicord/app/chat/messages/snapshot_cache.hpp"
#if defined(MAICORD_ACCOUNT_IMAGE)
#include "maicord/app/account/account_image.hpp"
#endif

namespace maicord::app_detail {

// Retains the leaving channel's coherent timeline before the switch reset.
void application_channel_snapshot_capture(u64 channel_id) noexcept;
// Restores the selected channel into the reset timeline; false selects the cold path.
bool application_channel_snapshot_restore(u64 channel_id) noexcept;
// The selection moved: drops every retained snapshot but the selected channel's, before the leaving channel is
// captured, so only the shown channel's history can stay in memory.
void application_channel_snapshots_begin_switch(u64 keep_channel_id) noexcept;
// Releases the temporary RAM snapshot pools after a channel switch; the disk history cache stays so switching back
// restores without a REST refetch.
void application_channel_snapshots_release_ram() noexcept;
// New Gateway session, account release, Clear RAM, Deep Sleep or memory pressure: drop RAM and disk history caches.
void application_channel_snapshots_reset() noexcept;
// A deleted channel's retained RAM and disk history pages go at once, not only at the next channel switch.
void application_channel_snapshots_channel_deleted(u64 channel_id) noexcept;
void application_channel_snapshots_observe(void* context, const GatewayClientEvent& event,
                                           ConstSlice<u8> payload,
                                           MessageContentAvailability availability) noexcept;
#if defined(MAICORD_ACCOUNT_IMAGE)
// The pages image (account_image.hpp): the retained pages with the shown channel's coherent window packed in for
// the file only (it keeps no entry), and at start the pages a loaded image brings back.
bool application_channel_snapshots_image(u8 page, AccountImage* image) noexcept;
bool application_channel_snapshots_restore_image(const AccountImage& image, u8* page) noexcept;
#endif

// A press that waits for its release to open the channel row: request its latest page now.
void application_channel_prefetch_press(u64 channel_id) noexcept;
u64 application_channel_prefetch_next_wake() noexcept;
// Channel whose latest page should be requested now, or 0.
u64 application_channel_prefetch_take(u64 now_ms) noexcept;
void application_channel_prefetch_submitted(u64 channel_id, u64 request_id, u64 now_ms) noexcept;
void application_channel_prefetch_skip() noexcept;
// The selected channel's pending latest-page catch-up takes over the request.
bool application_channel_prefetch_adopt(u64 request_id) noexcept;
bool application_channel_prefetch_response(const RestClientResponse& response, Utf8View body) noexcept;

}
