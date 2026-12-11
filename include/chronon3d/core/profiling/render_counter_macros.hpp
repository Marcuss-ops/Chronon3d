#pragma once

// ============================================================================
// render_counter_macros.hpp — Domain-grouped counter X-macros
// ============================================================================
//
// Houses the X(name)-emission macros that define each counter field of
// RenderCounters / RenderCountersRaw.  Split out of counters.hpp (FASE 21)
// so that the umbrella entry (counters.hpp) can be navigated quickly while
// the macro vocabulary lives in its own dedicated header.
//
// Each CHRONON_COUNTERS_<DOMAIN>(X) macro emits X(name) for every counter
// of a given domain.  Consumers needing only a subset include this header
// and use the per-domain macro directly; consumers needing the full set
// include the combined umbrella CHRONON_RENDER_COUNTERS(X).
//
// SYSTEM + SETUP are intentionally EXCLUDED from the umbrella: they are
// written by a separate sampler (low-frequency, OS/syscall driven) and
// must not contribute to per-frame hot-loop counter writes.
// ============================================================================

namespace chronon3d {

#define CHRONON_COUNTERS_CORE(X) \
    X(pixels_touched) \
    X(producer_surface_pixels) \
    X(producer_canvas_pixels) \
    X(tight_surface_count) \
    X(full_canvas_overlay_count) \
    X(producer_tight_text_count) \
    X(producer_tight_image_count) \
    X(producer_full_frame_text_count) \
    X(producer_full_frame_image_count) \
    X(nodes_executed) \
    X(layers_rendered) \
    X(images_sampled) \
    X(blur_pixels) \
    X(simd_lerp_calls) \
    X(logical_resource_count) \
    X(physical_resource_slot_count) \
    X(logical_resource_bytes) \
    X(physical_resource_bytes) \
    X(alias_saved_bytes) \
    X(alias_reuse_count) \
    X(new_resource_slot_count) \
    X(arena_peak_bytes) \
    X(frame_arena_upstream_allocations) \
    X(frame_slot_pool_acquire_events) \
    X(fallback_session_constructions)  /**< TICKET-COMPAT-FALLBACK-SESSION-OBSERVABILITY: compatibility JobSession built because no frame lease/software renderer was supplied; must stay 0 on production frames */

#define CHRONON_COUNTERS_CACHE(X) \
    X(cache_hits) \
    X(cache_misses) \
    X(node_cache_hash_collisions) \
    X(node_cache_hits) \
    X(node_cache_misses) \
    X(node_cache_lookup_wall_us) \
    X(image_cache_hits) \
    X(image_cache_misses) \
    X(font_cache_hits) \
    X(font_cache_misses) \
    X(glyph_cache_hits) \
    X(glyph_cache_misses) \
    X(gpu_asset_cache_hits) \
    X(gpu_asset_cache_misses) \
    X(gpu_asset_cache_initial_uploads) \
    X(gpu_asset_cache_initial_upload_bytes) \
    X(gpu_asset_cache_evictions) \
    X(gpu_asset_cache_evicted_bytes) \
    X(gpu_asset_cache_resident_bytes) \
    X(glow_cache_hits) \
    X(glow_cache_misses) \
    X(converted_frame_cache_hits) \
    X(converted_frame_cache_misses) \
    X(program_cache_hits) \
    X(program_cache_misses) \
    X(program_cache_evictions)

#define CHRONON_COUNTERS_IMAGE(X) \
    X(image_resolve_wall_us) \
    X(image_decode_wall_us) \
    X(image_convert_wall_us) \
    X(image_upload_wall_us) \
    X(image_draw_wall_us) \
    X(image_decode_count) \
    X(image_post_decode_downscale_count) \
    X(image_upload_count) \
    X(image_draw_count)

#define CHRONON_COUNTERS_TEXT(X) \
    X(text_prepare_per_frame_wall_us) \
    X(text_glyphs_rasterized) \
    X(text_legacy_placement_runs)  /**< TICKET-TEXT-QUALITY-V2 P0-2 census: TextRunDynamic records produced through the compatibility bitmap-origin placement (GlyphStatic::flags bit 0 == 0 AND TextRunDynamic::flags bit 0 == 0). The MTSDF plane path never contributes. Host-side exit criterion before demolishing the legacy `round()` branch: this must be 0 on the production corpus. */ \
    X(text_legacy_placement_glyphs)  /**< glyph instances carried by text_legacy_placement_runs */ \
    X(mtsdf_glyphs_generated) \
    X(mtsdf_lock_wait_us) \
    X(mtsdf_lock_hold_wall_us) \
    X(text_cache_hits) \
    X(text_cache_misses) \
    X(text_layout_wall_ms) \
    X(text_rasterization_wall_ms) \
    X(text_shaping_calls) \
    X(text_shaping_wall_ms) \
    X(text_bidi_wall_ms) \
    X(font_resolve_wall_us) \
    X(glyph_cache_lookup_wall_us) \
    X(glyph_atlas_upload_wall_us) \
    X(text_draw_wall_us) \
    X(text_shadow_cache_hits) \
    X(text_shadow_cache_misses) \
    X(text_glow_cache_hits) \
    X(text_glow_cache_misses) \
    X(glyph_atlas_hits) \
    X(glyph_atlas_misses) \
    X(glyph_atlas_stored) \
    /* Retained as zero-valued telemetry compatibility fields; the packed
       text producer and cache have been removed. */ \
    X(gpu_text_atlas_repack_count) \
    X(gpu_text_atlas_upload_count) \
    X(gpu_text_atlas_repack_bytes) \
    X(gpu_text_atlas_upload_bytes) \
    X(gpu_text_atlas_cache_hits) \
    X(gpu_text_atlas_cache_misses) \
    X(gpu_text_atlas_key_bytes_hashed) \
    X(gpu_text_styled_cache_hits) \
    X(gpu_text_styled_cache_misses) \
    X(gpu_text_glyphs_built) \
    X(gpu_text_fast_path_success) \
    X(text_run_zero_visible_frames) \
    X(gpu_text_mtsdf_fallback_count) \
    X(gpu_text_fallback_count) \
    X(gpu_text_route_native_mtsdf_count) \
    X(gpu_text_route_software_count) \
    X(gpu_text_route_reject_count) \
    X(gpu_text_instance_upload_count) \
    X(gpu_text_instance_upload_bytes) \
    X(gpu_text_styled_glyph_build_wall_us) \
    X(gpu_text_atlas_pack_wall_us) \
    X(gpu_text_atlas_pixel_copy_wall_us) \
    X(gpu_text_atlas_sha256_wall_us) \
    X(gpu_text_atlas_cache_acquire_wall_us) \
    X(gpu_text_prepared_batch_build_count) \
    X(gpu_text_prepared_batch_reuse_count) \
    X(gpu_text_font_resolve_failures)  /**< font handle resolution threw while preparing a GPU text run; distinguishes a real failure from an unsupported feature set */ \
    X(text_bbox_contract_violations)  /**< TICKET-TEXT-CLIP-PREDICTED-BBOX: incremented when predicted_bbox() returns empty or non-finite */

#define CHRONON_COUNTERS_TILE(X) \
    X(tiles_total) \
    X(tiles_hit) \
    X(tiles_miss) \
    X(tiles_partial) \
    X(tile_dirty_count) \
    X(tile_clean_count) \
    X(tile_pixels_rendered) \
    X(tile_pixels_skipped) \
    X(tile_full_fallbacks) \
    X(tile_regions_executed) \
    X(tile_region_pixels) \
    X(tile_execution_wall_ms)

#define CHRONON_COUNTERS_COMPOSITE(X) \
    X(clear_skipped_calls) \
    X(clear_skipped_pixels) \
    X(clear_calls) \
    X(clear_pixels) \
    X(clearnode_copy_pixels) \
    X(composite_copy_pixels) \
    X(clearnode_bytes_avoided) \
    X(clearnode_memcpy_bytes) \
    X(clearnode_memcpy_calls) \
    X(clearnode_detach_shared_count) \
    X(clearnode_partial_clip_copy_count) \
    X(clearnode_full_clip_skip_count) \
    X(prev_fb_use_count_sum) \
    X(prev_fb_use_count_samples) \
    X(prev_fb_use_count_peak) \
    X(composite_calls) \
    X(composite_pixels) \
    X(clearnode_wall_ms) \
    X(clearnode_memcpy_wall_ms) \
    X(clearnode_restore_wall_ms) \
    X(clearnode_acquire_wall_ms) \
    X(clearnode_clear_wall_ms) \
    X(clearnode_restore_rect_count) \
    X(clearnode_restore_pixels) \
    X(clearnode_restore_bytes) \
    X(clearnode_restore_full_frame_count) \
    X(clearnode_restore_dirty_rect_count) \
    X(clearnode_restore_noop_count) \
    X(compositenode_blend_wall_ms) \
    X(compositenode_setup_wall_ms) \
    X(compositenode_copy_wall_ms) \
    X(compositenode_row_wall_ms) \
    X(compositenode_dispatch_wall_ms) \
    X(compositenode_acquire_wall_ms) \
    X(compositenode_overhead_wall_ms) \
    X(compositenode_internal_wall_us)

#define CHRONON_COUNTERS_TRANSFORM(X) \
    X(transform_calls) \
    X(transform_pixels) \
    X(projected_winding_flips)

#define CHRONON_COUNTERS_EFFECTS(X) \
    X(effect_stack_calls) \
    X(effect_pixels) \
    X(effect_stack_total_wall_ms) \
    X(dof_roi_analysis_wall_us) \
    X(dof_blur_radius_generation_wall_us) \
    X(dof_scratch_allocation_wall_us) \
    X(dof_copy_to_hpass_wall_us) \
    X(dof_horizontal_pass_wall_us) \
    X(dof_hpass_to_output_wall_us) \
    X(dof_vertical_pass_wall_us) \
    X(dof_writeback_wall_us) \
    X(dof_roi_pixels) \
    X(dof_blur_source_pixels) \
    X(dof_max_radius_milli) \
    X(dof_scratch_bytes) \
    X(dof_estimated_bytes_read) \
    X(dof_estimated_bytes_written) \
    X(effect_focus_in_ladder_precompute_wall_ms) \
    X(effect_focus_in_ladder_crossfade_wall_ms)

#define CHRONON_COUNTERS_FRAMEBUFFER(X) \
    X(framebuffer_allocations) \
    X(framebuffer_alloc_text) \
    X(framebuffer_alloc_effect) \
    X(framebuffer_alloc_glow) \
    X(framebuffer_alloc_video) \
    X(framebuffer_alloc_graph) \
    X(framebuffer_alloc_scratch) \
    X(framebuffer_alloc_unknown) \
    X(framebuffer_reuses) \
    X(framebuffer_bytes_allocated) \
    X(framebuffer_bytes_peak) \
    X(framebuffer_pool_clear_wall_ms) \
    X(framebuffer_enqueue_wall_ms) \
    X(framebuffer_pool_empty_alloc) \
    X(framebuffer_pool_best_fit_reuse) \
    X(framebuffer_pool_exact_hit) \
    X(framebuffer_buffer_returned_to_pool_count) \
    X(framebuffer_prealloc_created) \
    X(framebuffer_copy_wall_ms) \
    X(framebuffer_copy_parallel_calls) \
    X(unaligned_memory_copies) \
    X(framebuffer_pool_budget_bytes) \
    X(framebuffer_pool_retained_bytes) \
    X(framebuffer_pool_evicted_count) \
    X(framebuffer_pool_evicted_bytes) \
    X(framebuffer_pool_pressure_count) \
    X(framebuffer_pool_size_class_count) \
    X(unexpected_pool_release_policy_count)

#define CHRONON_COUNTERS_DIRTY(X) \
    X(dirty_rect_count) \
    X(dirty_pixels) \
    X(dirty_union_area_pixels) \
    X(dirty_full_fallbacks) \
    X(scroll_opt_copy_wall_ms)

#define CHRONON_COUNTERS_LAYER(X) \
    X(layer_culling_tests) \
    X(layers_culled) \
    X(layers_visible)

// Native rounded-mask observability (ticket 10): the mask used to be applied
// on device with no counter and no always-on log, so a successful render and a
// dropped mask were indistinguishable from the job document. applied = frames
// masked on the device; failed = native attempts that errored; cpu_fallback =
// frames that then took the CPU contract.
#define CHRONON_COUNTERS_GRAPH(X) \
    X(graph_cache_hits) \
    X(graph_cache_misses) \
    X(graph_resolve_layers_wall_ms) \
    X(graph_dirty_rect_wall_ms) \
    X(graph_build_wall_ms) \
    X(graph_execute_wall_ms) \
    X(graph_total_wall_ms) \
    X(timeline_eval_wall_ms) \
    X(graph_resolve_layers_wall_us) \
    X(graph_dirty_rect_wall_us) \
    X(graph_build_wall_us) \
    X(graph_execute_wall_us) \
    X(graph_total_wall_us) \
    X(timeline_eval_wall_us) \
    X(program_sample_wall_us) \
    X(scene_materialize_wall_us) \
    X(scene_materialize_count) \
    X(scene_materialize_cache_hit_count) \
    X(scene_path_update_count) \
    X(silent_cpu_fallback_count) \
    X(pixel_fusion_passes_before) \
    X(pixel_fusion_passes_after) \
    X(pixel_fusion_bytes_saved) \
    X(full_frame_passes) \
    X(full_frame_copies) \
    X(compiled_graph_refresh_wall_ms) \
    X(graph_cache_refresh_fallback_total) \
    X(graph_cache_restore_failures)  /**< CachedGraphLease could not restore a checked-out compiled graph (fatal path is made observable) */ \
    X(cache_eval_wall_ms) \
    X(dirty_eval_wall_ms) \
    X(cache_eval_wall_ns) \
    X(dirty_eval_wall_ns) \
    X(input_resolve_wall_ms) \
    X(framebuffer_lifetime_wall_ms) \
    X(node_schedule_wall_ms) \
    X(node_dispatch_wall_ms) \
    X(node_execute_actual_wall_ms) \
    X(node_overhead_wall_ms) \
    X(compiled_graph_refresh_wall_us) \
    X(cache_eval_wall_us) \
    X(dirty_eval_wall_us) \
    X(input_resolve_wall_us) \
    X(framebuffer_lifetime_wall_us) \
    X(node_schedule_wall_us) \
    X(node_dispatch_wall_us) \
    X(node_execute_actual_wall_us) \
    X(node_overhead_wall_us) \
    X(level_parallel_count) \
    X(level_sequential_count) \
    X(telemetry_emit_wall_ms) \
    X(predicted_bbox_wall_ms) \
    X(clone_context_wall_ms) \
    X(state_assign_wall_ms) \
    X(telemetry_emit_wall_us) \
    X(predicted_bbox_wall_us) \
    X(clone_context_wall_us) \
    X(state_assign_wall_us) \
    X(bypass_not_cacheable_count) \
    X(nodes_skipped) \
    X(framebuffer_acquire_wall_ms) \
    X(framebuffer_clear_wall_ms) \
    X(framebuffer_acquire_wall_us) \
    X(framebuffer_clear_wall_us) \
    X(graph_reused_frames) \
    X(graph_refresh_scratch_node_builds) \
    X(graph_refresh_scratch_node_reuses) \
    X(fast_path_reused_frames) \
    X(mask_native_applied_frames) \
    X(mask_cpu_fallback_frames) \
    X(mask_native_failed_frames) \
    X(graph_executed_frames) \
    X(graph_skipped_frames) \
    X(graph_executed_wall_ms_sum) \
    X(graph_skipped_wall_ms_sum) \
    X(node_memory_lock_acquires) \
    X(node_memory_lock_wait_us) \
    X(node_memory_lock_max_wait_us) \
    X(node_memory_lock_hold_wall_us)

#define CHRONON_COUNTERS_VIDEO(X) \
    X(video_decode_frames) \
    X(video_decode_hw_frames) \
    X(video_decode_native_surface_frames) \
    X(cuda_import_surface_reuses) \
    X(video_decode_hw_transfer_frames) \
    X(video_decode_software_frames) \
    X(video_decode_native_fallback_frames) \
    X(video_source_requested_frames) \
    X(video_source_inactive_frames) \
    X(video_source_repeated_frames) \
    X(video_decode_hw_transfer_wall_ms) \
    X(video_decode_cache_hits) \
    X(video_decode_cache_misses) \
    X(video_prefetch_hits) \
    X(video_prefetch_misses) \
    X(video_prefetch_wait_us) \
    X(video_prefetch_queue_clear_count) \
    X(video_prefetch_queue_depth_peak) \
    X(video_decode_wall_ms) \
    X(video_decode_sws_wall_ms) \
    X(video_decode_framebuffer_wall_ms) \
    X(video_surface_upload_count) \
    X(video_surface_upload_bytes) \
    X(video_surface_upload_wall_ms) \
    X(native_surface_promotion_count) \
    X(native_surface_promotion_bytes) \
    X(native_surface_promotion_wall_us) \
    X(native_surface_empty_create_count) \
    X(native_surface_reuse_count) \
    X(frame_conversion_copy_wall_ms) \
    X(video_graph_eval_wall_ms) \
    X(video_conversion_wall_ms) \
    X(video_pipe_write_wall_ms) \
    X(video_ffmpeg_wait_ms) \
    X(io_queue_push_wait_ms) \
    X(io_queue_pop_wait_ms) \
    X(io_writer_idle_wait_ms) \
    X(io_queue_peak_depth) \
    X(io_queue_peak_bytes) \
    X(ffmpeg_pipe_write_wall_ms) \
    X(ffmpeg_flush_wall_ms) \
    X(native_av_convert_wall_ms) \
    X(native_av_receive_packet_wall_ms) \
    X(native_av_mux_write_wall_ms) \
    X(native_av_convert_skipped_wall_ms) \
    X(video_sink_type_id) \
    X(video_frames_submitted) \
    X(video_frames_converted) \
    X(video_frames_written_counter) \
    X(video_frames_dropped) \
    X(video_convert_only_wall_ms) \
    X(video_pipe_write_only_wall_ms) \
    X(video_writer_wait_ms) \
    X(conversion_bytes_written) \
    X(encoder_staging_copy_bytes) \
    X(encoder_slots_allocated) /* gauge: current pool capacity */ \
    X(encoder_slot_reuses) /* gauge: cumulative pool reuse events */ \
    X(frame_conversion_wall_ms) \
    X(frame_submit_wall_ms) \
    X(color_pipeline_batches) \
    X(color_pipeline_effects) \
    X(encoder_submit_cpu_ms) \
    X(encoder_backpressure_wait_ms) \
    X(encoder_flush_wall_ms) \
    X(mux_finalize_wall_ms) \
    X(pixel_format_convert_wall_ms) \
    X(color_space_convert_wall_ms) \
    X(pipe_write_cpu_ms) \
    X(pipe_write_wall_ms) \
    X(pipe_write_cpu_wall_us) \
    X(pipe_backpressure_wait_wall_us) \
    X(gpu_native_surface_frames) \
    X(gpu_native_encode_frames) \
    X(nv12_to_rgba_frames) \
    X(rgba_to_nv12_frames) \
    X(nv12_partial_handoff_frames)  /**< RGBA surface -> NV12 boundary frames converted as a SUB-region (delta-temporal handoff). Only frames whose destination continuity is proven per pooled buffer (nv12_frame_continuity.hpp) are counted; unproven requests are widened to whole-frame conversions by nv12_region_policy.hpp. */ \
    X(gpu_surface_copy_frames) \
    X(cpu_pixel_readback_count) \
    X(cpu_pixel_readback_bytes) \
    X(video_pipe_fallback_frames) \
    X(video_native_fallback_frames) \
    X(gpu_surface_create_failures) \
    X(gpu_encode_failures) \
    X(frame_slot_wait_count) \
    X(frame_slot_wait_us) \
    X(vulkan_cuda_export_fence_wait_count) \
    X(vulkan_cuda_export_fence_wait_us) \
    X(cuda_vulkan_wait_count) \
    X(cuda_vulkan_wait_submit_us) \
    X(cuda_vulkan_signal_count) \
    X(cuda_vulkan_signal_submit_us) \
    X(cuda_composite_frames) \
    X(cuda_composite_wall_us) \
    X(cuda_encode_queue_peak) \
    X(cuda_encode_event_wait_count) \
    X(cuda_encode_event_wait_us) \
    X(native_surface_yuv_frames) \
    X(native_surface_yuv_bytes) \
    X(native_batch_yuv_frames) \
    X(native_batch_yuv_bytes) \
    X(simo_variant_submits) \
    X(hwframe_transfer_to_cpu_frames) \
    X(software_color_convert_frames) \
    X(cpu_full_surface_upload_bytes) \
    X(gpu_readback_bytes) \
    X(nvenc_frames) \
    X(software_encode_frames) \
    X(bitstream_copy_frames) \
    X(duplicate_frame_emissions) \
    X(identity_fallback_frames) \
    X(vulkan_frames) \
    X(cpu_readback_frames) \
    X(decode_submit_ms) \
    X(decode_wait_ms) \
    X(hwframe_transfer_ms) \
    X(swscale_ms) \
    X(cpu_pixel_conversion_ms) \
    X(full_surface_upload_ms) \
    X(video_composite_ms) \
    X(encode_submit_ms) \
    X(encode_wait_ms) \
    X(video_runtime_created) \
    X(video_runtime_reused) \
    X(cuda_hwdevice_created) \
    X(cuda_hwdevice_reused) \
    X(cuda_frames_cache_hit) \
    X(cuda_frames_cache_miss) \
    X(cuda_image_cache_hit) \
    X(cuda_image_cache_miss) \
    X(cuda_host_upload_bytes) \
    X(scene_eval_wall_ms_total) \
    X(compositor_wall_ms_total) \
    X(encode_wall_ms_total) \
    X(gop_byte_identical_hits) \
    X(gop_total_encoded)

#define CHRONON_COUNTERS_FRAME_WALL(X) \
    X(timeline_patch_wall_us) \
    X(scene_clone_wall_us) \
    X(graph_refresh_wall_us) \
    X(parameter_patch_wall_us) \
    X(instance_patch_wall_us) \
    X(frame_slot_acquire_wall_us) \
    X(fence_wait_wall_us) \
    X(ssbo_write_wall_us) \
    X(descriptor_update_wall_us) \
    X(command_record_wall_us) \
    X(queue_submit_cpu_wall_us) \
    X(gpu_timestamp_wall_us) \
    X(output_wrap_wall_us) \
    X(texture_upload_bytes) \
    X(texture_upload_count) \
    X(layer_ssbo_bytes) \
    X(transform_bytes) \
    X(resource_table_bytes)

// ── Combined umbrella (backward-compatible) ─────────────────────────────────

#define CHRONON_RENDER_COUNTERS(X) \
    CHRONON_COUNTERS_CORE(X) \
    CHRONON_COUNTERS_CACHE(X) \
    CHRONON_COUNTERS_IMAGE(X) \
    CHRONON_COUNTERS_TEXT(X) \
    CHRONON_COUNTERS_TILE(X) \
    CHRONON_COUNTERS_COMPOSITE(X) \
    CHRONON_COUNTERS_TRANSFORM(X) \
    CHRONON_COUNTERS_EFFECTS(X) \
    CHRONON_COUNTERS_FRAMEBUFFER(X) \
    CHRONON_COUNTERS_DIRTY(X) \
    CHRONON_COUNTERS_LAYER(X) \
    CHRONON_COUNTERS_GRAPH(X) \
    CHRONON_COUNTERS_VIDEO(X) \
    CHRONON_COUNTERS_FRAME_WALL(X)

#define CHRONON_RENDER_COUNTERS_SYSTEM(X) \
    X(process_context_switches_voluntary) \
    X(process_context_switches_involuntary) \
    X(os_page_faults_major) \
    X(os_page_faults_minor) \
    X(ffmpeg_cpu_user_pct) \
    X(ffmpeg_cpu_sys_pct) \
    X(llc_references) \
    X(llc_misses) \
    X(system_logical_cores) \
    X(system_ram_total_mb) \
    X(system_ram_available_min_mb) \
    X(process_cpu_user_ms) \
    X(process_cpu_sys_ms) \
    X(process_rss_peak_mb) \
    X(tbb_arena_max_concurrency) \
    X(tbb_active_workers_peak) \
    X(tbb_active_workers_avg_sum) \
    X(tbb_active_workers_avg_count) \
    X(parallel_regions_count) \
    X(parallel_regions_skipped_small_level) \
    X(parallel_idle_worker_entry_sum) \
    X(parallel_idle_worker_samples) \
    X(sequential_level_execute_wall_ms) \
    X(used_parallel_clear) \
    X(skipped_clear_small) \
    X(used_parallel_transform) \
    X(skipped_transform_small) \
    X(used_parallel_composite) \
    X(skipped_composite_small) \
    X(skipped_encoder_backpressure)

#define CHRONON_RENDER_COUNTERS_SETUP(X) \
    X(setup_graph_parsing_wall_ms) \
    X(setup_asset_io_load_wall_ms) \
    X(setup_pool_preallocation_wall_ms) \
    X(image_decode_wall_ms)

} // namespace chronon3d
