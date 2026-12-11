#pragma once

// ============================================================================
// vulkan_backend_impl.hpp — PRIVATE header for VulkanBackend::Impl.
// ============================================================================

#ifdef CHRONON3D_ENABLE_VULKAN

#include <chronon3d/backends/vulkan/vulkan_backend.hpp>
#include <chronon3d/effects/effect_params.hpp>
#include <chronon3d/render_graph/compiler/compiled_resource_table.hpp>
#include <chronon3d/core/profiling/profiling.hpp>
#include <chronon3d/core/tracing/tracing.hpp>
#include <chronon3d/runtime/gpu_device_lost_error.hpp>
#include "memory/vulkan_memory_manager.hpp"
#include "debug/vulkan_debug_context.hpp"
#include "vulkan_descriptor_authority.hpp"
#include "vulkan_kernel_store.hpp"
#include "vulkan_submission_authority.hpp"
#include "vulkan_surface_authority.hpp"
#include "vulkan_upload_authority.hpp"
#include "vulkan_stats_authority.hpp"

#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
#include <cuda.h>
#endif

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <spdlog/spdlog.h>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace chronon3d::backends::vulkan {

// Out-of-line definitions live in vulkan_backend_impl_detail.cpp (issue #52).
// The ABI layout structs and their static_asserts deliberately stay defined
// here, in the header that defines the layouts.
bool surface_lifecycle_diag_enabled() noexcept;

void check(VkResult result, const char* operation);

// Single authority for the create-pipeline → register-in-registry →
// destroy-on-reject dance shared by the kernel pipeline init phases
// (definition in vulkan_backend_impl_detail.cpp).
void register_kernel_or_throw(GpuKernelRegistry& registry, VkDevice device,
                              GpuKernelId id, VkPipeline pipeline,
                              const char* pipeline_name);

inline constexpr float kIdentityTint[4] = {1.0f, 1.0f, 1.0f, 1.0f};

struct alignas(16) VulkanGpuGlyphStatic {
    std::uint32_t run_index{0};
    std::uint32_t atlas_page_and_flags{0};
    std::uint32_t atlas_pos{0};
    std::uint32_t atlas_size{0};
    float plane_left{0.0f};
    float plane_top{0.0f};
    float plane_right{0.0f};
    float plane_bottom{0.0f};
    std::uint32_t draw_order{0};
    std::uint32_t pad0{0};
    float origin_x{0.0f};
    float origin_y{0.0f};
};
static_assert(sizeof(VulkanGpuGlyphStatic) == 48,
              "VulkanGpuGlyphStatic must match the tiled text std430 ABI");

// Selector and tracking values are derived from the animated run each frame.
// Keep them out of the static glyph record so the static cache remains valid
// across frame samples.
struct VulkanGpuGlyphDynamic {
    float tracking_prefix{0.0f};
    float selector_weight{1.0f};
    std::uint32_t background_color{0};
    float background_padding_px{0.0f};
    float background_radius_px{0.0f};
    float skew_tan{0.0f};
    float skew_axis_cos{1.0f};
    float skew_axis_sin{0.0f};
    std::uint32_t style_flags{0};
    std::uint32_t reserved{0};
    std::uint32_t gradient_start_color{0};
    std::uint32_t gradient_end_color{0};
    float gradient_angle_degrees{0.0f};
    std::uint32_t reserved2{0};
    std::uint32_t shadow_color{0};
    float shadow_dx{0.0f};
    float shadow_dy{0.0f};
    float shadow_blur{0.0f};
    float shadow_opacity{1.0f};
    std::uint32_t glow_color{0};
    float glow_radius{0.0f};
    float glow_intensity{1.0f};
    std::uint32_t reserved3{0};
    std::uint32_t reserved4{0};
};
static_assert(sizeof(VulkanGpuGlyphDynamic) == 96,
              "VulkanGpuGlyphDynamic must match the tiled text std430 ABI");

struct VulkanBackend::Impl {
    // Device lifetime remains owned by Impl. Surface state and submission
    // state have their own locks in VulkanSurfaceAuthority and
    // VulkanSubmissionAuthority; there is deliberately no backend-wide data
    // plane mutex here. Destruction still assumes the backend lifetime has
    // ended before the Impl is torn down.

    void require_healthy() const;

#include "impl/vulkan_impl_image.hpp"

    // Compatibility names remain inside Impl, but descriptor allocation and
    // descriptor handles now have exactly one owner: VulkanDescriptorAuthority.
    using FrameDescriptorAllocator = chronon3d::backends::vulkan::FrameDescriptorAllocator;
    using VulkanDescriptorArena = VulkanDescriptorAuthority;
    VulkanDescriptorArena descriptor_arena{};

    VkDescriptorSetLayout& descriptor_layout{descriptor_arena.descriptor_layout};
    VkDescriptorSetLayout& particle_emitter_descriptor_layout{
        descriptor_arena.particle_emitter_descriptor_layout};
    VkDescriptorSetLayout& inline_mesh_descriptor_layout{
        descriptor_arena.inline_mesh_descriptor_layout};
    VkDescriptorSetLayout& inline_mesh_bin_descriptor_layout{
        descriptor_arena.inline_mesh_bin_descriptor_layout};
    VkDescriptorSetLayout& text_tile_bin_descriptor_layout{
        descriptor_arena.text_tile_bin_descriptor_layout};
    VkDescriptorSetLayout& text_tile_raster_descriptor_layout{
        descriptor_arena.text_tile_raster_descriptor_layout};
    VkDescriptorPool& descriptor_pool{descriptor_arena.descriptor_pool};
    VkDescriptorSet& descriptor_set{descriptor_arena.descriptor_set};
    std::array<VkDescriptorSet, 6>& glow_descriptor_sets{
        descriptor_arena.glow_descriptor_sets};

    // Submission ownership is likewise externalized. Existing call sites use
    // the historic member names only as references into this authority.
    using VulkanSubmissionRing = VulkanSubmissionAuthority;
    VulkanSubmissionRing submission_ring;
    using FrameBatchState = VulkanSubmissionRing;
    using ReplaySlot = VulkanSubmissionRing::ReplaySlot;
    static constexpr std::size_t kReplaySlotCount = VulkanSubmissionRing::kReplaySlotCount;
    std::array<ReplaySlot, kReplaySlotCount>& replay_slots{submission_ring.replay_slots};
    bool& replay_prepared{submission_ring.replay_prepared};
    std::size_t& replay_next_slot{submission_ring.replay_next_slot};

    VkInstance instance{VK_NULL_HANDLE};
    VkPhysicalDevice physical_device{VK_NULL_HANDLE};
    VkDevice device{VK_NULL_HANDLE};
    VkQueue queue{VK_NULL_HANDLE};
    std::uint32_t queue_family{0};
    VkCommandPool command_pool{VK_NULL_HANDLE};
    bool calibrated_ts_supported{false};
    PFN_vkGetCalibratedTimestampsEXT pfn_get_calibrated_timestamps{nullptr};
    // Device-static dispatch entry and physical-device limit, cached at
    // bootstrap instead of re-queried per frame (sync + geometry paths).
    PFN_vkCmdPipelineBarrier2KHR pfn_cmd_pipeline_barrier2{nullptr};
    VkDeviceSize max_storage_buffer_range{0};
    bool gpu_timestamps_calibrated{false};
    std::uint64_t calibration_gpu_ts{0};
    std::int64_t calibration_cpu_trace_ns{0};
    std::uint64_t calibration_max_deviation{0};
    VulkanStatsAuthority stats{};
    std::uint64_t active_frame_index{0};
    std::vector<VulkanFrameGpuTiming>& completed_frame_timings{
        stats.completed_frame_timings};
    VkCommandBuffer& command_buffer{submission_ring.command_buffer};
    VkFence& fence{submission_ring.fence};
    VkSemaphore& timeline_semaphore{submission_ring.timeline_semaphore};
    VkQueryPool& timestamp_pool{submission_ring.timestamp_pool};
    std::uint64_t& next_timeline_value{submission_ring.next_timeline_value};
    std::uint64_t& pending_timeline_value{submission_ring.pending_timeline_value};

    VulkanKernelStore kernels{};

    using VulkanUploadRing = VulkanUploadAuthority;
    VulkanUploadRing uploads{};
    VulkanBufferAllocation& staging{uploads.staging};

    // Text can contribute several upload passes per visible layer (glyph
    // surface, selector and run metadata). Keep its per-frame ring aligned
    // with the compiled graph's 256-pass budget so documentary sequences with
    // many native text layers do not exhaust the upload slots before graph
    // execution reaches the later composite levels.
    static constexpr std::size_t kGlyphInstancePassesPerSlot = 256;
    static constexpr std::size_t kGlyphInstanceRingSize =
        FrameBatchState::kSlotCount * kGlyphInstancePassesPerSlot;
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> glyph_instance_buffers{};
    std::array<std::uint64_t, kGlyphInstanceRingSize> glyph_instance_hashes{};
    // High-water-mark scratch. Large text batches may grow these once, but
    // never allocate a temporary spill vector on every draw call.
    std::vector<VulkanGpuGlyphStatic> text_glyph_scratch{};
    std::vector<VulkanGpuGlyphDynamic> text_glyph_dynamic_scratch{};
    std::vector<runtime::TextRunDynamic> text_run_scratch{};
    std::array<VkDeviceSize, kGlyphInstanceRingSize> glyph_instance_sizes{};
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> layer_instance_buffers{};
    std::array<std::uint64_t, kGlyphInstanceRingSize> layer_instance_hashes{};
    std::array<VkDeviceSize, kGlyphInstanceRingSize> layer_instance_sizes{};
    static constexpr std::size_t kPathGeometryPassesPerSlot = 256;
    static constexpr std::size_t kPathGeometryRingSize =
        FrameBatchState::kSlotCount * kPathGeometryPassesPerSlot + 1U;
    std::array<VulkanBufferAllocation, kPathGeometryRingSize> path_geometry_buffers{};
    static constexpr std::size_t kInlineMeshStaticIndexSlots = 16;
    struct InlineMeshStaticIndexEntry {
        VulkanBufferAllocation buffer{};
        std::uint64_t hash{0};
        std::size_t bytes{0};
        std::uint64_t last_use{0};
    };
    std::array<InlineMeshStaticIndexEntry, kInlineMeshStaticIndexSlots> inline_mesh_static_indices{};
    std::uint64_t inline_mesh_static_use_seq{0};
    VulkanBufferAllocation inline_mesh_tile_counts_buffer{};
    VulkanBufferAllocation inline_mesh_tile_tris_buffer{};
    VulkanBufferAllocation inline_mesh_dummy_ssbo{};
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> text_run_dynamic_buffers{};
    std::array<std::uint64_t, kGlyphInstanceRingSize> text_run_dynamic_hashes{};
    std::array<VkDeviceSize, kGlyphInstanceRingSize> text_run_dynamic_sizes{};
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> text_glyph_dynamic_buffers{};
    std::array<std::uint64_t, kGlyphInstanceRingSize> text_glyph_dynamic_hashes{};
    std::array<VkDeviceSize, kGlyphInstanceRingSize> text_glyph_dynamic_sizes{};
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> text_tile_count_buffers{};
    std::array<VulkanBufferAllocation, kGlyphInstanceRingSize> text_tile_index_buffers{};

    Image dst{};
    Image src{};
    Image dummy_rg32f_image{};

    // Source-compatibility façade only. All state and binding policy live in
    // VulkanSurfaceAuthority; this nested type keeps the existing out-of-line
    // destroy_all definition and therefore requires no duplicated store state.
#include "impl/vulkan_surface_store.hpp"

    // DEMOLISHED (P1.4): plan_preallocated/plan_canvas_width/plan_canvas_height
    // removed — plan_preallocated was initialized false and only ever written
    // false; the canvas extents were written but never read.

    void destroy_surface_images() noexcept;
    void defer_surface_release(runtime::RenderSurfaceHandle handle);
    [[nodiscard]] bool surface_valid(runtime::RenderSurfaceHandle handle) const noexcept;
    [[nodiscard]] std::size_t surface_physical_count() const noexcept;
    [[nodiscard]] bool surface_is_job_persistent(
        runtime::RenderSurfaceHandle handle) const noexcept;
    Image& bind_surface_to_slot(
        runtime::RenderSurfaceHandle handle, std::size_t slot,
        const runtime::SurfaceDesc& desc,
        std::span<const runtime::RenderSurfaceHandle> planned_occupants = {});
    void prune_surface_slots();
    void reclaim_unused_transient_surface_slots();

    // ── Recording leases (audit N4) ──────────────────────────────────────
    // The pin table is a leaf: it is written while the store lock is held and
    // read while the submission lock is held, and it never acquires either.
    // `second` is a reference count so a batch-wide plan pin and the per-op
    // pins of individual passes can coexist.
    using RecordingLease = decltype(surfaces)::SurfaceLease;

    void pin_recording_leases(
        std::span<const runtime::RenderSurfaceHandle> handles);

    /// Which contention domain(s) a lock site takes. `Dual` is the coupling
    /// the audit N4 measurement is about: two independent domains serialized
    /// by one acquisition.
#include "impl/vulkan_domain_lock.hpp"

    /// Audit N4 measurement: the contention domains, timed.
    ///
    /// Drop-in replacement for the `std::scoped_lock(surfaces.mutex,
    /// submission_ring.mutex)` it displaces — same fixed acquisition order
    /// (surfaces → submission), same single-owner scope, no lambda and no
    /// control-flow change at the call site — plus the wait/hold accounting
    /// the audit asked for. Only sites that genuinely need both use `Dual`;
    /// the recording path is not one of them any more.
    void record_lock_wait(LockDomain domain, std::uint64_t microseconds) noexcept;

    void record_lock_hold(LockDomain domain, std::uint64_t microseconds) noexcept;

    /// Recording mutex MUST be held. Reverse the first `count` valid entries of
    /// `handles` — i.e. drop exactly the references a failed
    /// pin_recording_leases_locked() managed to take, and no more.
    ///
    /// The count is what makes this safe on a list with repeated handles: a
    /// blind release of the whole list could decrement a reference that belongs
    /// to an enclosing plan batch and unpin a slot it still records into.
    void rollback_pins_locked(
        std::span<const runtime::RenderSurfaceHandle> handles,
        std::size_t count);

    /// Store lock MUST be held (the batch transitions already hold it).
    ///
    /// Pin/unpin are list-symmetric: every element of `handles` contributes
    /// exactly one reference count, so a list that repeats a handle (e.g.
    /// composite(h, h)) is balanced by releasing the same list.
    void pin_recording_leases_locked(
        std::span<const runtime::RenderSurfaceHandle> handles);

    void release_recording_leases(
        std::span<const runtime::RenderSurfaceHandle> handles);

    /// Store lock MUST be held. Symmetric counterpart of
    /// pin_recording_leases_locked(handles): one release per list element.
    void release_recording_leases_locked(
        std::span<const runtime::RenderSurfaceHandle> handles);

    /// recording_leases_mutex MUST be held.
    void release_lease_entry_locked(runtime::RenderSurfaceHandle handle);

    void release_all_recording_leases();

    /// Store lock MUST be held. Drops one reference from every entry: used by
    /// the batch end to release the plan-wide lease set.
    void release_all_recording_leases_locked();

    /// True while THIS thread is inside a recording fn() whose surface-store
    /// lock has been released, so resolve_image() must read the lease table
    /// instead of the store map.
    ///
    /// Thread-local on purpose: the decision belongs to one recording op, not
    /// to the backend. Another thread parked in download_surface() still holds
    /// the store lock and must keep reading the store even while plan-wide
    /// leases are pinned.
    [[nodiscard]] static bool& recording_resolve_context() noexcept;

    /// RAII flag for the recording window; nests by saving the previous value.
#include "impl/vulkan_recording_scope.hpp"

    /// Lock-free lease lookup used by resolve_image() while recording.
    [[nodiscard]] Image* leased_image(runtime::RenderSurfaceHandle handle);

    /// Generation-token revalidation, run between the state lookup and the
    /// ring registration. False means a leased slot changed underneath the
    /// op — a pin-enforcement bug that must fail loudly, never record on.
    [[nodiscard]] bool revalidate_recording_leases() const;

    VulkanSubmissionRing& frame_batch;
    bool& command_batch_active{submission_ring.command_batch_active};
    bool& command_batch_started{submission_ring.command_batch_started};
    float timestamp_period_ns{0.0f};
    std::uint32_t timestamp_valid_bits{0};
    VulkanMemoryManager memory_manager{};
    VulkanDebugContext* debug_context{nullptr};
    // Scratch reused by the frame-transient cleanup drains so per-frame
    // release_frame_transient_surfaces()/retire_completed_frame_transient_surfaces()
    // do not re-allocate a handle vector on every call. Impl methods are
    // serialized on the backend instance (single queue/submission thread), so
    // a single member is safe; contents are cleared before each fill.
    std::vector<runtime::RenderSurfaceHandle> transient_release_scratch_;
    // Reused scratch for the plan-wide lease set (one fill per plan batch, so
    // the compiled hot path stays allocation-free after warmup).
    std::vector<runtime::RenderSurfaceHandle> plan_lease_scratch_{};
    // Placement scratch is ephemeral, not a second allocation authority. Both
    // domains are held during begin_plan_batch; retain only CPU capacities.
    std::vector<runtime::RenderSurfaceHandle> plan_protected_handles_scratch_{};
    std::vector<std::size_t> plan_slot_allocation_offsets_scratch_{};
    std::vector<std::size_t> plan_slot_allocation_cursor_scratch_{};
    std::vector<std::size_t> plan_slot_allocations_scratch_{};
    std::vector<std::size_t> plan_slot_map_scratch_{};
    std::vector<std::size_t> plan_carriers_scratch_{};
    std::vector<std::size_t> plan_carrier_slots_scratch_{};
    std::vector<std::size_t> plan_deferred_producers_scratch_{};
    std::vector<std::pair<std::size_t, runtime::RenderSurfaceHandle>> plan_occupants_scratch_{};

    // Recording pin table (audit N4). Guarded by recording_leases_mutex, which
    // is always the innermost lock of any acquisition chain.
    std::unordered_map<runtime::RenderSurfaceHandle,
                       std::pair<RecordingLease, std::size_t>>
        recording_leases{};
    mutable std::mutex recording_leases_mutex{};
    std::atomic<bool> recording_leases_active{false};

    // HOT-PATH TAX (TICKET-HOTPATH-ZERO-ALLOC-P1) — submit() scratch.
    // Rebuilt as four fresh std::vector allocations on EVERY submit() (once
    // per frame, plus CUDA-interop wait-slot entries). Reused here instead:
    // same single-submission-thread serialization contract as
    // transient_release_scratch_ above; contents are cleared before each
    // fill and capacity is retained across frames.
    std::vector<VkSemaphore> submit_wait_semaphores_;
    std::vector<VkPipelineStageFlags> submit_wait_stages_;
    std::vector<VkSemaphore> submit_signal_semaphores_;
    std::vector<std::uint64_t> submit_wait_values_;
    std::vector<std::uint64_t> submit_signal_values_;

    void append_pending_upload_wait();

    Impl(VkInstance inst, VkPhysicalDevice physical, VkDevice logical,
         VkQueue graphics, std::uint32_t family, VkCommandPool pool,
         bool calibrated_timestamps_supported,
         VulkanDebugContext* dbg_ctx = nullptr,
         bool push_descriptor_supported = false);
    ~Impl();

    // Lifecycle init phases (definitions split across the lifecycle_*_private
    // units per issue #51).
    void init_descriptor_layouts();
    void init_core_kernel_pipelines();
    void init_draw_kernel_pipelines();

    void destroy_image(Image& target);
    void destroy_upload_slot(VulkanUploadRing::UploadSlot& slot);
    void make_image(Image& target, std::uint32_t width, std::uint32_t height,
                    bool exportable = false,
                    VkFormat format = VK_FORMAT_R32G32B32A32_SFLOAT);
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
    VkSemaphore make_external_binary_semaphore();
    VkSemaphore make_external_timeline_semaphore();
    void create_cuda_external_surface(runtime::RenderSurfaceHandle handle,
                                      const runtime::SurfaceDesc& desc);
    [[nodiscard]] CudaExternalMemoryInfo export_cuda_external_memory(
        runtime::RenderSurfaceHandle handle) const;
    void prepare_cuda_surface_for_vulkan(runtime::RenderSurfaceHandle handle);
    void copy_surface_to_cuda_encoder(runtime::RenderSurfaceHandle source,
                                      runtime::RenderSurfaceHandle destination,
                                      bool wait_for_completion);
#endif

    void ensure_descriptor_set();
    void bind_descriptors(const Image& destination, const Image& source);
    void write_descriptors(VkDescriptorSet set,
                           const Image& destination, const Image& source);
    void write_lighting_descriptors(VkDescriptorSet set,
                                    const Image& destination,
                                    const Image& source,
                                    const Image& light_wrap);
    void write_dof_descriptors(VkDescriptorSet set, const Image& destination,
                               const Image& source, const Image& depth);
    void write_fill_rect_descriptors(VkDescriptorSet set, const Image& destination,
                                     VkBuffer geometry_buffer = VK_NULL_HANDLE);
    void write_dashed_path_descriptors(VkDescriptorSet set, const Image& destination,
                                       VkBuffer geometry_buffer);
    void bind_fill_rect_descriptors(const Image& destination);
    void write_matte_descriptors(VkDescriptorSet set, const Image& destination,
                                 const Image& target, const Image& matte);
    void write_text_run_descriptors(VkDescriptorSet set, const Image& destination,
                                    const Image& atlas, VkBuffer instance_buffer);
    void write_layer_batch_descriptors(VkDescriptorSet set, const Image& destination,
                                       const Image& source, VkBuffer instance_buffer,
                                       VkDeviceSize buffer_offset = 0,
                                       VkDeviceSize buffer_range = VK_WHOLE_SIZE);
    VkDescriptorSet ensure_glow_descriptor_set(std::size_t index);
    [[nodiscard]] VkCommandBuffer active_command_buffer() const noexcept;
    VkDescriptorSet allocate_pass_descriptor_set();
    VkDescriptorSet allocate_inline_mesh_descriptor_set();
    VkDescriptorSet allocate_inline_mesh_bin_descriptor_set();
    VkDescriptorSet allocate_text_tile_bin_descriptor_set();
    VkDescriptorSet allocate_text_tile_raster_descriptor_set();
    void write_text_tile_bin_descriptors(
        VkDescriptorSet set, VkBuffer glyph_buffer, VkBuffer run_buffer,
        VkBuffer glyph_dynamic_buffer, VkBuffer tile_counts, VkBuffer tile_indices);
    void write_text_tile_raster_descriptors(
        VkDescriptorSet set, const Image& destination, const Image& atlas,
        VkBuffer glyph_buffer, VkBuffer glyph_dynamic_buffer, VkBuffer run_buffer,
        VkBuffer tile_counts, VkBuffer tile_indices);

    // Resolved once at device bootstrap: a per-barrier `vkGetDeviceProcAddr`
    // string lookup has no business on the per-frame path.
    void cmd_pipeline_barrier2(VkCommandBuffer command,
                               const VkDependencyInfoKHR* dependency) const;

    // Single Vulkan synchronization boundary. Image transitions always arrive
    // as canonical ResourceTransition records; all native emission is Sync2.
    void emit_resource_transition(VkCommandBuffer command,
                                  VkImage image,
                                  const runtime::ResourceTransition& transition);
    void emit_plan_pass_transitions(VkCommandBuffer command,
                                    const runtime::CommandPlan& plan,
                                    std::size_t pass_index,
                                    std::array<VkImage, 16>* transitioned_out = nullptr,
                                    std::size_t* transitioned_count_out = nullptr);
    void emit_unplanned_compute_sync(
        VkCommandBuffer command,
        std::initializer_list<const Image*> images,
        std::span<const VkImage> skip_images = {});
    void emit_cuda_surface_ownership_transfer(VkCommandBuffer command,
                                             std::size_t physical_slot,
                                             bool acquire);
    void acquire_cuda_surface_for_recording(VkCommandBuffer command,
                                            std::size_t physical_slot);
    void emit_cuda_surface_releases(VkCommandBuffer command);
    void emit_pass_sync(VkCommandBuffer command,
                        std::initializer_list<const Image*> images,
                        runtime::GpuPassKind pass_kind);
    void emit_image_barriers2(
        VkCommandBuffer command,
        std::span<const VkImageMemoryBarrier2KHR> barriers);
    void emit_buffer_barriers2(
        VkCommandBuffer command,
        std::span<const VkBufferMemoryBarrier2KHR> barriers);
    void emit_command_batch_boundary();
    void transition(VkCommandBuffer command, VkImage image,
                    VkImageLayout old_layout, VkImageLayout new_layout);

    static VkFormat to_vk_format(runtime::PixelFormat fmt) noexcept;

    static std::size_t pixel_format_bytes(runtime::PixelFormat fmt) noexcept;

    static bool surface_compatible(const runtime::SurfaceDesc& a,
                                   const runtime::SurfaceDesc& b);

    // DEMOLISHED (P1.4): preallocate_plan_surfaces removed — the surface
    // authority materializes lazily from the compiled plan.
    bool slot_in_use(std::size_t slot) const;
    void prune_unused_transient_slots(
        std::size_t max_retained = VulkanSurfaceAuthority<Image, Impl>::kMaxRetainedTransientSlots);
    [[nodiscard]] std::size_t bound_slot(runtime::RenderSurfaceHandle handle) const;
    Image& resolve_image(runtime::RenderSurfaceHandle handle);
    bool slot_has_initialized_occupant(std::size_t slot,
                                       runtime::RenderSurfaceHandle self) const;
    Image& bind_handle_to_slot(runtime::RenderSurfaceHandle handle,
                               std::size_t slot,
                               const runtime::SurfaceDesc& desc);
    Image& ensure_surface(runtime::RenderSurfaceHandle handle,
                          const runtime::SurfaceDesc& desc);
    void wait_upload_slot(VulkanUploadRing::UploadSlot& slot);
    VulkanUploadRing::UploadSlot& acquire_upload_slot(bool wait_for_completion);
    void ensure_upload_slot(VulkanUploadRing::UploadSlot& slot, VkDeviceSize bytes);
    void release_surface_now(runtime::RenderSurfaceHandle handle);
    void flush_deferred_surface_releases();
    void record_slot_transient_surface(std::size_t slot,
                                       runtime::RenderSurfaceHandle handle);
    void retire_frame_slot_transient_surfaces(std::size_t slot);
    // Frame-batch slots that must not be released or retired yet: those with a
    // submission in flight, plus the slot currently being recorded.
    std::array<bool, FrameBatchState::kSlotCount> frame_slot_busy_flags() const;
    // Shared frame-transient drain used by both cleanup paths; the caller
    // performs its own pre-drain (blocking wait vs non-blocking fence poll).
    void release_frame_transient_handles(
        bool log_lifecycle,
        std::span<const runtime::RenderSurfaceHandle> protected_handles = {});
    void retire_unbound_job_persistent_surfaces();
    // Drops the per-job CUDA/NVENC handoff bookkeeping (see
    // VulkanSurfaceAuthority::clear_cuda_interop_state). Must run after the
    // GPU drain and with the external consumer closed.
    void reset_cuda_interop_job_state();
    void release_frame_transient_surfaces() noexcept;
    void retire_completed_frame_transient_surfaces(
        std::span<const runtime::RenderSurfaceHandle> protected_handles = {}) noexcept;
    std::uint64_t submit_upload(VulkanUploadRing::UploadSlot& slot,
                                bool wait_for_completion);
    std::uint64_t upload(runtime::RenderSurfaceHandle handle,
                         const runtime::SurfaceDesc& desc,
                         std::span<const float> rgba,
                         bool wait_for_completion);
    std::uint64_t upload_region(runtime::RenderSurfaceHandle handle,
                                const runtime::SurfaceDesc& desc,
                                std::int32_t x, std::int32_t y,
                                std::uint32_t width, std::uint32_t height,
                                std::span<const float> rgba,
                                bool wait_for_completion);
    std::uint64_t upload_regions(
        runtime::RenderSurfaceHandle handle,
        const runtime::SurfaceDesc& desc,
        std::span<const graph::SurfaceRegionUpload> regions,
        bool wait_for_completion);
    std::uint64_t upload_rows(runtime::RenderSurfaceHandle handle,
                              const runtime::SurfaceDesc& desc,
                              const raster::BBox& clip,
                              const graph::RenderBackend::UploadRows& rows,
                              bool wait_for_completion);
    void clear_uninitialized_upload_target(VkCommandBuffer command,
                                           Image& image);
    void wait_upload_ticket(std::uint64_t ticket);
    void download(runtime::RenderSurfaceHandle handle, std::span<float> rgba);

    void record_composite(VkCommandBuffer command, VkDescriptorSet descriptors,
                          const Image& destination, const Image& source,
                          std::int32_t blend_mode, float source_scale,
                          const float tint[4],
                          const std::optional<raster::BBox>& clip = std::nullopt,
                          bool premultiplied_source_over = false);
    void record_transform(VkCommandBuffer command, VkDescriptorSet descriptors,
                          const Image& destination, const Image& source,
                          int offset_x, int offset_y, float opacity);
    void record_transform_affine(VkCommandBuffer command, VkDescriptorSet descriptors,
                                 const Image& destination, const Image& source,
                                 runtime::SurfaceAffineTransform transform);
    void record_blur(VkCommandBuffer command, VkDescriptorSet descriptors,
                     const Image& destination, const Image& source,
                     float radius, bool horizontal, bool box_kernel = false,
                     bool glow_kernel = false,
                     const int* dispatch_roi = nullptr);
    void record_directional_blur(VkCommandBuffer command, VkDescriptorSet descriptors,
                                 const Image& destination, const Image& source,
                                 float dir_x, float dir_y, float length, int tap_count);
    // Push-constant layouts mirror dof_depth_stamp.comp / dof_blur.comp.
    struct DofDepthStampPush {
        float depth;
        float radius;
        std::int32_t clip_x0, clip_y0, clip_x1, clip_y1;
        std::int32_t origin_x, origin_y;
        std::int32_t reset;
        std::int32_t include_transparent;
    };
    struct DofBlurPush {
        std::int32_t vertical;
        std::int32_t roi_x0, roi_y0, roi_x1, roi_y1;
        float max_radius;
        std::int32_t normalize_opaque;
        float highlight_gain;
        std::int32_t iris_blades;
    };
    // Mirrors sdf_bevel.comp: six std430 vec4 groups (96 bytes).
    struct SdfBevelPush {
        float rim_r, rim_g, rim_b, rim_a;
        float shadow_r, shadow_g, shadow_b, shadow_a;
        float light_x, light_y, light_z, light_pad;
        float bevel_width, bevel_height, rim_width, rim_intensity;
        float highlight, shade, shadow_distance, shadow_softness;
        float shadow_opacity, width, height, mode;
    };
    static_assert(sizeof(SdfBevelPush) == 96, "SdfBevel push must be 96 bytes");
    void record_dof_depth_stamp(VkCommandBuffer command, VkDescriptorSet descriptors,
                                const Image& depth, const Image& layer,
                                const DofDepthStampPush& push);
    void record_dof_blur(VkCommandBuffer command, VkDescriptorSet descriptors,
                         const Image& destination, const Image& source,
                         const Image& depth, const DofBlurPush& push);
    void record_occlusion_tag(VkCommandBuffer command, VkDescriptorSet descriptors,
                              const Image& mask, const Image& layer_depth,
                              const Image& frame_depth, std::int32_t merge);
    void record_radial_blur(VkCommandBuffer command, VkDescriptorSet descriptors,
                            const Image& destination, const Image& source,
                            float center_x_px, float center_y_px,
                            float amount, int tap_count);
    void record_camera_ring(VkCommandBuffer command, VkDescriptorSet descriptors,
                            const Image& destination, const Image& source,
                            const CameraRingParams& params);
    void record_sdf_bevel(VkCommandBuffer command, VkDescriptorSet descriptors,
                          const Image& destination, const Image& source,
                          const SdfBevelPush& push);
    void record_warp_bulk(VkCommandBuffer command, VkDescriptorSet descriptors,
                          const Image& destination, const Image& source,
                          const graph::WarpBulkParams& params);
    void record_generate_bulk(VkCommandBuffer command, VkDescriptorSet descriptors,
                              const Image& destination, const Image& source,
                              const graph::GenerateBulkParams& params);
    void record_lut_bulk(VkCommandBuffer command, VkDescriptorSet descriptors,
                         const Image& destination, const Image& source,
                         const graph::LutBulkParams& params);
    void record_sharpen_combine(VkCommandBuffer command, VkDescriptorSet descriptors,
                                const Image& destination, const Image& source,
                                const Image& blurred, float amount, float threshold);
    void record_glow_prepare_advanced(VkCommandBuffer command, VkDescriptorSet descriptors,
                                      const Image& destination, const Image& source,
                                      const GlowAdvancedParams& params);
    void record_halation_prepare(VkCommandBuffer command, VkDescriptorSet descriptors,
                                 const Image& destination, const Image& source,
                                 const HalationParams& params, int mode);
    void record_bloom_threshold(VkCommandBuffer command, VkDescriptorSet descriptors,
                                const Image& destination, const Image& source,
                                float threshold);
    void record_bloom_prefilter(VkCommandBuffer command, VkDescriptorSet descriptors,
                                const Image& destination, const Image& source,
                                float threshold, float soft_knee);
    void record_bloom_downsample(VkCommandBuffer command, VkDescriptorSet descriptors,
                                 const Image& destination, const Image& source);
    void record_bloom_upsample(VkCommandBuffer command, VkDescriptorSet descriptors,
                               const Image& destination, const Image& source,
                               float filter_radius, float intensity, bool additive);
    void record_bloom_composite(VkCommandBuffer command, VkDescriptorSet descriptors,
                                const Image& destination, const Image& source,
                                float intensity);
    void record_glow_prepare(VkCommandBuffer command, VkDescriptorSet descriptors,
                             const Image& destination, const Image& source,
                             float intensity, const Color& tint);
    void record_color_adjust(VkCommandBuffer command, VkDescriptorSet descriptors,
                             const Image& destination, const Image& source,
                             float brightness, float contrast,
                             const Color& tint, float tint_amount);
    void record_color_transform(VkCommandBuffer command, VkDescriptorSet descriptors,
        const Image& destination, const Image& source,
        const graph::NativeColorTransform& transform);
    void record_chromatic_transform(VkCommandBuffer command, VkDescriptorSet descriptors,
        const Image& destination, const Image& source,
        const ChromaticAberrationParams& params);
    void record_lighting(VkCommandBuffer command, VkDescriptorSet descriptors,
                         const Image& destination, const Image& source,
                         const Color& multiplier, Vec3 normal, float layer_z,
                         int origin_x, int origin_y, float diffuse,
                         std::uint32_t light_count, VkBuffer light_buffer,
                         VkDeviceSize light_buffer_bytes,
                         const Vec4& relight_params,
                         const Vec4& relight_specular,
                         const Image& light_wrap,
                         const Vec4& light_wrap_params,
                         const Vec4& light_wrap_raster);
    void record_matte(VkCommandBuffer command, VkDescriptorSet descriptors,
                      const Image& destination, const Image& target,
                      const Image& matte, bool luma, bool inverted,
                      int matte_origin_x, int matte_origin_y);
    void record_fill_rect(VkCommandBuffer command, VkDescriptorSet descriptors,
                          const Image& destination,
                          std::int32_t x0, std::int32_t y0,
                          std::int32_t x1, std::int32_t y1,
                          const Color& color,
                          const Vec4& shape = Vec4{0.0f},
                          const Vec4& line = Vec4{0.0f},
                          const std::array<Vec2, 8>& vertices = {});
    void record_text_run(VkCommandBuffer command, VkDescriptorSet descriptors,
                         const Image& destination, std::int32_t glyph_count,
                         VkBuffer instance_buffer, bool instance_updated,
                         float current_frame, const Color& highlight_color,
                         bool highlight_enabled,
                         std::int32_t dispatch_origin_x,
                         std::int32_t dispatch_origin_y,
                         std::int32_t dispatch_end_x,
                         std::int32_t dispatch_end_y);
    void record_layer_batch(VkCommandBuffer command, VkDescriptorSet descriptors,
                            const Image& destination, std::int32_t instance_count,
                            VkBuffer instance_buffer, bool instance_updated,
                            std::int32_t dispatch_origin_x,
                            std::int32_t dispatch_origin_y,
                            std::int32_t dispatch_end_x,
                            std::int32_t dispatch_end_y);
    void record_text_tile_bin(VkCommandBuffer command, VkDescriptorSet descriptors,
                              std::int32_t glyph_count, std::int32_t tiles_x,
                              std::int32_t tiles_y, std::int32_t max_glyphs_per_tile,
                              std::int32_t dst_width, std::int32_t dst_height);
    void record_text_tile_raster(VkCommandBuffer command, VkDescriptorSet descriptors,
                                 std::int32_t tiles_x, std::int32_t tiles_y,
                                 std::int32_t max_glyphs_per_tile,
                                 const Image& destination, const Image& atlas,
                                 bool simple_variant = false);
    void read_gpu_timestamps(std::size_t slot);
    void submit_batch();
    void ensure_replay_params_capacity(ReplaySlot& slot, VkDeviceSize bytes);
    VkCommandBuffer begin_replay_recording(std::size_t slot_index);
    void end_replay_recording(std::size_t slot_index);
    void replay_submit(std::size_t slot_index,
                       const void* params, VkDeviceSize params_size);

    void composite(runtime::RenderSurfaceHandle destination,
                   runtime::RenderSurfaceHandle source, BlendMode mode,
                   const std::optional<raster::BBox>& clip = std::nullopt,
                   bool replace = false, float source_scale = 1.0f,
                   bool weighted_source_over = false,
                   bool participates_in_command_plan = true,
                   bool gel_transmission = false);
    void fill_rect(runtime::RenderSurfaceHandle destination,
                   std::int32_t x0, std::int32_t y0,
                   std::int32_t x1, std::int32_t y1,
                   const Color& color);
    void initialize_transparent_surface(runtime::RenderSurfaceHandle destination);
    void fill_solid_shape(runtime::RenderSurfaceHandle destination,
                          std::int32_t x0, std::int32_t y0,
                          std::int32_t x1, std::int32_t y1,
                          const Vec4& shape, const Vec4& line,
                          const Color& color,
                          const std::array<Vec2, 8>& vertices = {},
                          std::span<const std::uint32_t> mask_words = {});
    /// Stroke runs plus the closed fill polygon that clips the stroke to its
    /// outside. Both travel through the path geometry storage buffer, so a
    /// stroked path is not capped at the eight push-constant fill vertices.
    /// `fill_contours` holds the vertex count of each closed ring of
    /// `fill_polygon`; an empty list means one ring, and a polygon shorter
    /// than three vertices means the path has no fill.
    void fill_dashed_path(runtime::RenderSurfaceHandle destination,
                          std::int32_t x0, std::int32_t y0,
                          std::int32_t x1, std::int32_t y1,
                          float width, const Color& color,
                          std::span<const Vec2> points,
                          std::span<const std::uint32_t> run_lengths,
                          std::span<const Vec2> fill_polygon,
                          std::span<const std::uint32_t> fill_contours,
                          bool round_cap = false);
    void fill_path(runtime::RenderSurfaceHandle destination,
                   std::span<const Vec2> vertices, const Color& color);
    /// Arbitrary-vertex even-odd polygon fill over the half-open destination
    /// rectangle [x0,x1) x [y0,y1). Vertices travel through the path geometry
    /// storage buffer, so authored territory rings are not capped at the
    /// eight push-constant vertices; the analytic ramp keeps the edge
    /// anti-aliased without tessellating the polygon into seam-prone pieces.
    /// `contours` holds the vertex count of each closed ring of `vertices`
    /// (an empty list means one ring covering everything): islands and holes
    /// stay in a single dispatch while each ring keeps its own edges.
    /// `ramp <= 0` selects binary coverage instead of the analytic edge ramp,
    /// which is what a stroked path's interior needs to match the CPU fill.
    void fill_polygon(runtime::RenderSurfaceHandle destination,
                      std::int32_t x0, std::int32_t y0,
                      std::int32_t x1, std::int32_t y1,
                      std::span<const Vec2> vertices,
                      std::span<const std::uint32_t> contours,
                      const Color& color, float ramp = 1.0f);
    void fill_grid(runtime::RenderSurfaceHandle destination,
                   std::int32_t x0, std::int32_t y0,
                   std::int32_t x1, std::int32_t y1,
                   const Color& line_color,
                   const Vec4& shape, const Vec4& line,
                   const std::array<Vec2, 8>& vertices);
    void transform(runtime::RenderSurfaceHandle destination,
                   runtime::RenderSurfaceHandle source,
                   int offset_x, int offset_y, float opacity);
    void transform_affine(runtime::RenderSurfaceHandle destination,
                          runtime::RenderSurfaceHandle source,
                          const runtime::SurfaceAffineTransform& transform);
    void blur(runtime::RenderSurfaceHandle destination,
              runtime::RenderSurfaceHandle source, float radius, bool horizontal,
              bool box_kernel = false, const int* dispatch_roi = nullptr);
    void directional_blur(runtime::RenderSurfaceHandle destination,
                          runtime::RenderSurfaceHandle source,
                          float dir_x, float dir_y, float length, int tap_count);
    void dof_depth_stamp(runtime::RenderSurfaceHandle depth,
                         runtime::RenderSurfaceHandle layer,
                         const DofDepthStampPush& push);
    void dof_blur(runtime::RenderSurfaceHandle destination,
                  runtime::RenderSurfaceHandle source,
                  runtime::RenderSurfaceHandle depth,
                  const DofBlurPush& push);
    // Per-pixel cross-layer occlusion tag: writes the visibility mask for one
    // layer and (optionally) merges its depth into the frame accumulator.
    void occlusion_tag(runtime::RenderSurfaceHandle mask,
                       runtime::RenderSurfaceHandle layer_depth,
                       runtime::RenderSurfaceHandle frame_depth,
                       bool merge);
    void radial_blur(runtime::RenderSurfaceHandle destination,
                     runtime::RenderSurfaceHandle source,
                     float center_x_px, float center_y_px,
                     float amount, int tap_count);
    void camera_ring(runtime::RenderSurfaceHandle destination,
                     runtime::RenderSurfaceHandle source,
                     const CameraRingParams& params);
    void sdf_bevel(runtime::RenderSurfaceHandle destination,
                   runtime::RenderSurfaceHandle source,
                   runtime::RenderSurfaceHandle scratch_a,
                   runtime::RenderSurfaceHandle scratch_b,
                   runtime::RenderSurfaceHandle scratch_c,
                   const SdfBevelParams& params, float time_seconds);
    void warp_bulk(runtime::RenderSurfaceHandle destination,
                   runtime::RenderSurfaceHandle source,
                   runtime::RenderSurfaceHandle aux,
                   const graph::WarpBulkParams& params);
    void generate_bulk(runtime::RenderSurfaceHandle destination,
                       runtime::RenderSurfaceHandle source,
                       const graph::GenerateBulkParams& params);
    void lut_bulk(runtime::RenderSurfaceHandle destination,
                  runtime::RenderSurfaceHandle source,
                  runtime::RenderSurfaceHandle aux,
                  const graph::LutBulkParams& params);
    void sharpen_combine(runtime::RenderSurfaceHandle destination,
                         runtime::RenderSurfaceHandle source,
                         runtime::RenderSurfaceHandle blurred,
                         float amount, float threshold);
    void glow(runtime::RenderSurfaceHandle destination,
              runtime::RenderSurfaceHandle source,
              runtime::RenderSurfaceHandle scratch_horizontal,
              runtime::RenderSurfaceHandle scratch_vertical,
              float radius, float intensity, const Color& tint);
    void glow_advanced(runtime::RenderSurfaceHandle destination,
                       runtime::RenderSurfaceHandle source,
                       runtime::RenderSurfaceHandle scratch_horizontal,
                       runtime::RenderSurfaceHandle scratch_vertical,
                       const GlowAdvancedParams& params);
    void halation(runtime::RenderSurfaceHandle destination,
                  runtime::RenderSurfaceHandle source,
                  runtime::RenderSurfaceHandle scratch_horizontal,
                  runtime::RenderSurfaceHandle scratch_vertical,
                  const HalationParams& params);
    void inner_glow_composite(runtime::RenderSurfaceHandle destination,
                              runtime::RenderSurfaceHandle source,
                              const Color& tint, float intensity);
    void bloom(runtime::RenderSurfaceHandle destination,
               runtime::RenderSurfaceHandle source,
               runtime::RenderSurfaceHandle scratch_horizontal,
               runtime::RenderSurfaceHandle scratch_vertical,
               float threshold, float radius, float intensity);
    void bloom_pyramid(runtime::RenderSurfaceHandle destination,
                       runtime::RenderSurfaceHandle source,
                       runtime::RenderSurfaceHandle scratch_full,
                       std::span<const runtime::RenderSurfaceHandle> mips,
                       float threshold, float radius, float intensity);
    void color_adjust(runtime::RenderSurfaceHandle destination,
                      runtime::RenderSurfaceHandle source,
                      float brightness, float contrast,
                      const Color& tint, float tint_amount);
    void color_transform(runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle source,
        const graph::NativeColorTransform& transform);
    void chromatic_transform(runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle source,
        const ChromaticAberrationParams& params);
    void lighting(runtime::RenderSurfaceHandle destination,
                  runtime::RenderSurfaceHandle source,
                  const Color& multiplier);
    void lighting_points(runtime::RenderSurfaceHandle destination,
                         runtime::RenderSurfaceHandle source,
                         const Color& scene_multiplier,
                         std::span<const float> packed_lights,
                         std::uint32_t light_count,
                         Vec3 normal, float layer_z,
                         int origin_x, int origin_y, float diffuse,
                         const Vec4& relight_params,
                         const Vec4& relight_specular,
                         runtime::RenderSurfaceHandle light_wrap,
                         const Vec4& light_wrap_params,
                         const Vec4& light_wrap_raster);
    void matte(runtime::RenderSurfaceHandle destination,
               runtime::RenderSurfaceHandle target,
               runtime::RenderSurfaceHandle matte_surface,
               bool luma, bool inverted,
               int matte_origin_x, int matte_origin_y);
    /// Rasterizes a rounded-rectangle coverage surface with the analytic
    /// polygon kernel and multiplies the source by it. Both passes stay on the
    /// device: no host round trip is involved.
    void mask_rounded_rect(runtime::RenderSurfaceHandle destination,
                           runtime::RenderSurfaceHandle source,
                           runtime::RenderSurfaceHandle coverage,
                           float center_x, float center_y,
                           float half_width, float half_height,
                           float radius, float feather, bool inverted);
    void text_run_surface(runtime::RenderSurfaceHandle destination,
                          runtime::RenderSurfaceHandle atlas,
                          std::span<const runtime::GlyphInstance> glyphs,
                          float current_frame = 0.0f,
                          const Color& highlight_color = Color{},
                          bool highlight_enabled = false);
    void draw_text_batch(runtime::RenderSurfaceHandle destination,
                         std::span<const runtime::GlyphStatic> glyphs,
                         std::span<const runtime::TextRunDynamic> runs,
                         std::span<const runtime::RenderSurfaceHandle> atlas_pages,
                         std::span<const runtime::GlyphPaint> paints);
    void execute_layer_batch(runtime::RenderSurfaceHandle destination,
                             std::span<const runtime::LayerInstance> instances,
                             std::span<const runtime::RenderSurfaceHandle> resources,
                             std::span<const float> transforms,
                             std::span<const float> paints);
    void execute_gpu_particle_batch(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle transparent_source,
        const ParticleEmitterParams& emitter, double seconds,
        const Mat4& transform, float opacity,
        const std::optional<raster::BBox>& clip);
    void draw_inline_mesh(runtime::RenderSurfaceHandle destination,
                          runtime::RenderSurfaceHandle texture,
                              std::span<const float> projected_lit_vertices,
                          std::span<const std::uint32_t> indices,
                          std::int32_t x0, std::int32_t y0,
                          std::int32_t x1, std::int32_t y1,
                          const Color& tint,
                          std::optional<float> alpha_cutoff,
                          runtime::RenderSurfaceHandle depth_destination =
                              runtime::kInvalidRenderSurfaceHandle,
                          float depth_marker = 1.0f,
                          const graph::InlineMeshShadingParams& shading = {});
    void shadow_caster(runtime::RenderSurfaceHandle depth_map,
                       std::span<const float> light_space_vertices,
                       std::span<const std::uint32_t> indices,
                       std::int32_t x0, std::int32_t y0,
                       std::int32_t x1, std::int32_t y1);
    void shadow_apply(runtime::RenderSurfaceHandle destination,
                      runtime::RenderSurfaceHandle source,
                      runtime::RenderSurfaceHandle depth_map,
                      const rendering::ShadowApplyParams& params);
    void record_shadow_caster(VkCommandBuffer command,
                              VkDescriptorSet descriptors,
                              const Image& depth_map,
                              std::int32_t vertex_count,
                              std::int32_t index_count,
                              std::int32_t x0, std::int32_t y0,
                              std::int32_t x1, std::int32_t y1);
    void record_shadow_apply(VkCommandBuffer command,
                             VkDescriptorSet descriptors,
                             const Image& destination,
                             const Image& source,
                             const Image& depth_map,
                             const rendering::ShadowApplyParams& params);
    void ensure_images(std::uint32_t width, std::uint32_t height);
    void ensure_staging(VkDeviceSize bytes);
    void ensure_glyph_instance_buffer(VkDeviceSize bytes, std::size_t index);
    void ensure_layer_instance_buffer(VkDeviceSize bytes, std::size_t index);
    void ensure_path_geometry_buffer(VkDeviceSize bytes, std::size_t index);
    void ensure_text_run_dynamic_buffer(VkDeviceSize bytes, std::size_t index);
    void ensure_text_glyph_dynamic_buffer(VkDeviceSize bytes, std::size_t index);
    void ensure_text_tile_buffer(VkDeviceSize bytes, std::size_t index,
                                 bool indices);
    void begin_command_buffer();
    void wait_for_standalone();
    void wait_for_pending();
    // P1 (TICKET-PERF-P1-NVDEC-VULKAN-IMPORT-SLOT-DRAIN-20261117): wait only
    // the frame-batch slots that referenced `handle`, never the whole ring.
    void wait_for_surface_idle(runtime::RenderSurfaceHandle handle);
    // P3 (TICKET-PERF-P3-VULKAN-DEFERRED-SURFACE-RELEASE-OVERFLOW-DRAIN-20261117):
    // retire the single oldest in-flight slot instead of draining the ring.
    void wait_for_oldest_in_flight_slot();
    std::uint64_t submit(bool wait_for_completion = true);
};

extern template class VulkanSurfaceAuthority<
    VulkanBackend::Impl::Image, VulkanBackend::Impl>;

} // namespace chronon3d::backends::vulkan

#endif // CHRONON3D_ENABLE_VULKAN

