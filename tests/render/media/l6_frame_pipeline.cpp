// L6 frame pipeline contracts that need no GPU: one identity media atlas holds avatars and server icons, the
// shared quad index buffer covers each quad exactly once, dirty rectangles merge into one union, and draw runs
// merge consecutive instances under one scissor while staying one shared pipeline bind.
#include "maicord/render/d3d11/draw_submission.hpp"
#include "maicord/render/d3d11/draw_pipeline.hpp"
#include "maicord/render/d3d11/presentation_damage.hpp"
#include "maicord/render/media/atlas.hpp"
#include "maicord/media/core/asset.hpp"

namespace maicord {
namespace {

constexpr bool same_rect(const PresentationDamageRect& a, const PresentationDamageRect& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

void test_identity_atlas_holds_icons_and_avatars(void (*check)(bool, const char*) noexcept) noexcept {
    static MediaAtlasEntry entries[16];
    static u32 buckets[32];
    static GlyphAtlasEntry allocations[16];
    static GlyphAtlasRow rows[16];
    MediaAtlas atlas{};
    const bool initialized =
        media_atlas_initialize(&atlas, kMediaAtlasExtent, kMediaAtlasPageRows, 1, {entries, 16}, {buckets, 32},
                               {allocations, 16}, {rows, 16}) &&
        media_atlas_configure_surface(&atlas, MediaAtlasSurface::identity);
    check(initialized, "identity_atlas_initializes");
    const MediaAssetKey avatar = media_asset_user_avatar(101, 3, false);
    const MediaAssetKey icon = media_asset_guild_icon(202, 5, false);
    const MediaAtlasResult avatar_placed = media_atlas_allocate(&atlas, avatar, 64, 64);
    const MediaAtlasResult icon_placed = media_atlas_allocate(&atlas, icon, 64, 64);
    check(avatar_placed.ok() && icon_placed.ok() && avatar_placed.handle.slot != icon_placed.handle.slot &&
              atlas.entry_count == 2,
          "one_identity_atlas_holds_avatar_and_guild_icon");
    const MediaAtlasResult avatar_found = media_atlas_find(&atlas, avatar);
    const MediaAtlasResult icon_found = media_atlas_find(&atlas, icon);
    check(avatar_found.ok() && icon_found.ok() && avatar_found.x == avatar_placed.x &&
              icon_found.x == icon_placed.x,
          "avatar_and_icon_look_up_in_the_same_atlas");
    check(media_atlas_forget(&atlas, avatar) && media_atlas_find(&atlas, icon).ok() &&
              !media_atlas_find(&atlas, avatar).ok(),
          "forgetting_an_avatar_keeps_the_server_icon");
}

void test_shared_quad_index_buffer(void (*check)(bool, const char*) noexcept) noexcept {
    constexpr u32 count = sizeof(kD3D11QuadIndices) / sizeof(kD3D11QuadIndices[0]);
    bool corners[4]{};
    bool triangles_area = true;
    for (u32 i = 0; i < count; ++i) corners[kD3D11QuadIndices[i]] = true;
    for (u32 i = 0; i + 2 < count; i += 3) {
        const u32 a = kD3D11QuadIndices[i], b = kD3D11QuadIndices[i + 1], c = kD3D11QuadIndices[i + 2];
        triangles_area = triangles_area && a != b && b != c && a != c;
    }
    check(count == 6 && sizeof(kD3D11QuadIndices) == 12 && corners[0] && corners[1] && corners[2] && corners[3] &&
              triangles_area && kD3D11QuadIndices[0] == 0 && kD3D11QuadIndices[1] == 2 &&
              kD3D11QuadIndices[2] == 1 && kD3D11QuadIndices[3] == 1 && kD3D11QuadIndices[4] == 2 &&
              kD3D11QuadIndices[5] == 3,
          "shared_quad_index_buffer_covers_all_four_quad_corners");
    // The two triangles share the 1-2 diagonal and cover the square: {0,2,1} and {1,2,3}.
    check(kD3D11QuadIndices[0] + kD3D11QuadIndices[1] + kD3D11QuadIndices[2] == 3 &&
              kD3D11QuadIndices[3] + kD3D11QuadIndices[4] + kD3D11QuadIndices[5] == 6,
          "shared_quad_index_triangles_cover_the_quad");
}

void test_dirty_rect_merge(void (*check)(bool, const char*) noexcept) noexcept {
    PresentationDamageTracker tracker{};
    presentation_damage_reset(&tracker);
    check(presentation_damage_empty(tracker), "fresh_damage_is_empty");
    const PresentationDamageRect clip{0, 0, 640, 360};
    check(presentation_damage_add(&tracker, {10, 10, 30, 20}, clip) &&
              presentation_damage_add(&tracker, {50, 40, 70, 80}, clip),
          "two_dirty_rects_are_added");
    const PresentationDamage merged = presentation_damage_current(tracker, 640, 360);
    check(merged.valid && !merged.full &&
              same_rect(merged.rectangle, PresentationDamageRect{10, 10, 70, 80}),
          "dirty_rects_merge_into_one_union");
    // A rectangle clipped by its clip and the viewport contributes only its clipped part.
    PresentationDamageTracker clipped{};
    presentation_damage_reset(&clipped);
    check(presentation_damage_add(&clipped, {-20, 10, 100, 400}, {0, 0, 640, 360}),
          "out_of_bounds_rect_is_clipped");
    const PresentationDamage clipped_current = presentation_damage_current(clipped, 320, 180);
    check(clipped_current.valid && !clipped_current.full &&
              same_rect(clipped_current.rectangle, PresentationDamageRect{0, 10, 100, 180}),
          "dirty_rect_union_clips_to_viewport");
    presentation_damage_commit(&tracker);
    check(presentation_damage_empty(tracker), "commit_clears_merged_damage");
    presentation_damage_invalidate_full(&tracker);
    const PresentationDamage full = presentation_damage_current(tracker, 640, 360);
    check(full.valid && full.full && same_rect(full.rectangle, PresentationDamageRect{0, 0, 640, 360}),
          "full_damage_names_the_whole_viewport");
    presentation_damage_commit(&tracker);
    check(presentation_damage_empty(tracker), "commit_clears_full_damage");
}

void test_draw_submission_and_run_merge(void (*check)(bool, const char*) noexcept) noexcept {
    DrawSubmissionState state{};
    check(draw_submission_bind_shared(&state) && !draw_submission_bind_shared(&state),
          "shared_state_binds_once_per_stream");
    check(draw_submission_select(&state, DrawPipeline::paint) &&
              !draw_submission_select(&state, DrawPipeline::paint) &&
              draw_submission_select(&state, DrawPipeline::glyph),
          "pipeline_selection_is_cached");
    check(draw_submission_input(&state, DrawPipeline::paint) &&
              !draw_submission_input(&state, DrawPipeline::paint) &&
              draw_submission_views(&state, DrawPipeline::media) &&
              !draw_submission_views(&state, DrawPipeline::media),
          "input_and_views_bind_only_when_changed");
    const RasterClipRect scissor{0, 0, 640, 360};
    check(draw_submission_scissor(&state, scissor) && !draw_submission_scissor(&state, scissor) &&
              draw_submission_scissor(&state, RasterClipRect{0, 0, 10, 10}),
          "scissor_binds_only_when_changed");
    DrawRun run{scissor, 4, 10};
    check(draw_run_extend(&run, scissor, 10, 6) && run.first == 4 && run.end == 16,
          "consecutive_runs_merge_under_one_scissor");
    check(!draw_run_extend(&run, scissor, 5, 2) && run.end == 16,
          "a_gap_does_not_merge_into_a_run");
    const RasterClipRect other{0, 0, 100, 100};
    check(!draw_run_extend(&run, other, 16, 2) && run.end == 16,
          "a_different_scissor_starts_a_new_run");
    // A new run starts from the pipeline state already bound: no redundant shared bind.
    DrawSubmissionState next{};
    check(draw_submission_bind_shared(&next) && draw_submission_select(&next, DrawPipeline::media) &&
              !draw_submission_bind_shared(&next),
          "a_second_pass_starts_from_its_own_bound_state");
}

} // namespace

void test_l6_frame_pipeline(void (*check)(bool, const char*) noexcept) noexcept {
    test_identity_atlas_holds_icons_and_avatars(check);
    test_shared_quad_index_buffer(check);
    test_dirty_rect_merge(check);
    test_draw_submission_and_run_merge(check);
}

} // namespace maicord
