#pragma once

#include <chronon3d/rendering/shadow_map.hpp>

#include <chronon3d/render_graph/render_backend.hpp>
#include <chronon3d/backends/vulkan/gpu_kernel_registry.hpp>
#include <chronon3d/runtime/gpu_command_plan.hpp>
#include <chronon3d/core/profiling/profiling.hpp>

#ifdef CHRONON3D_ENABLE_VULKAN
#include <vulkan/vulkan.h>
#endif
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
struct CUctx_st;
typedef struct CUctx_st *CUcontext;
#endif

#include <memory>
#include <atomic>
#include <array>
#include <chrono>
#include <deque>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace chronon3d {
struct ParticleEmitterParams;
}

namespace chronon3d::backends::vulkan {

class VulkanDebugContext;

struct VulkanBackendStats {
    static constexpr std::size_t kUploadProducerCount =
        static_cast<std::size_t>(profiling::GpuUploadProducer::Count);
    std::string device_name{};
    bool discrete_gpu{false};
    std::uint64_t staging_allocations{0};
    std::uint64_t surface_creations{0};
    std::uint64_t surface_releases{0};
    std::uint64_t upload_calls{0};
    std::uint64_t upload_bytes{0};
    std::uint64_t upload_full_surface_bytes{0};
    std::uint64_t upload_region_bytes{0};
    std::array<std::uint64_t, kUploadProducerCount> upload_producer_bytes{};
    std::array<std::uint64_t, kUploadProducerCount> upload_producer_full_count{};
    std::array<std::uint64_t, kUploadProducerCount> upload_producer_region_count{};
    std::array<std::uint64_t, kUploadProducerCount> upload_producer_initial_count{};
    std::array<std::uint64_t, kUploadProducerCount> upload_producer_initial_bytes{};
    std::uint64_t readback_calls{0};
    std::uint64_t readback_bytes{0};
    std::uint64_t physical_surfaces_live{0};
    std::uint64_t surface_bindings_live{0};
    std::uint64_t deferred_surface_release_count{0};
    std::uint64_t pending_release_high_water{0};
    std::uint64_t retained_bindings_high_water{0};
    std::uint64_t release_delay_frames{0};
    std::uint64_t release_delay_frames_high_water{0};
    std::uint64_t overflow_wait_count{0};
    std::uint64_t deferred_release_flush_count{0};
    std::uint64_t deferred_release_drain_wait_us{0};
    std::uint64_t physical_surfaces_peak{0};
    std::uint64_t submissions{0};
    /// Cumulative number of GPU command-plan passes executed. Incremented
    /// per recorded pass (not per vkQueueSubmit), so it stays correct even
    /// when N overlays coalesce into a single command-batch submission.
    std::uint64_t passes_executed{0};
    /// Cumulative frames that took the silent CPU/canvas fallback instead of a
    /// native GPU path. Always-on: incremented from note_cpu_fallback() even
    /// when no thread-local profiling context is installed, so a per-job delta
    /// can attribute the fallback on the render thread too.
    std::uint64_t software_fallback_frames{0};
    // ── CPU-side GPU timing (microseconds) ────────────────────────────
    // `gpu_submit_cpu_us` is the CPU cost of vkQueueSubmit (recording is NOT
    // included); `gpu_wait_cpu_us` is CPU blocked on GPU fences — the
    // CPU→GPU synchronization point; `readback_us` is the map/memcpy/unmap
    // cost of a surface download (GPU→CPU transfer). These are CPU-wall
    // metrics and are deliberately distinct from GPU-elapsed timestamps.
    std::uint64_t gpu_submit_cpu_us{0};
    std::uint64_t gpu_wait_cpu_us{0};
    std::uint64_t standalone_wait_count{0};
    std::uint64_t standalone_wait_us{0};
    std::uint64_t frame_batch_drain_wait_count{0};
    std::uint64_t frame_batch_drain_wait_us{0};
    std::uint64_t frame_slot_wait_count{0};
    std::uint64_t frame_slot_wait_us{0};
    // ── Contention-domain measurement (audit N4) ──────────────────────
    // The audit asked for these numbers before touching the remaining
    // coupling. The recording path no longer takes the surface store together
    // with the submission ring, so it reports the two domains separately;
    // `dual_*` measures the sites that still need both (surface
    // lifecycle/transfer ingress and the batch transitions). Microseconds,
    // matching frame_slot_wait_us above.
    std::uint64_t surface_lock_acquires{0};
    std::uint64_t surface_lock_wait_us{0};
    std::uint64_t surface_lock_hold_us{0};
    std::uint64_t submission_lock_acquires{0};
    std::uint64_t submission_lock_wait_us{0};
    std::uint64_t submission_lock_hold_us{0};
    std::uint64_t dual_lock_acquires{0};
    std::uint64_t dual_lock_wait_us{0};
    std::uint64_t dual_lock_hold_us{0};
    std::uint64_t readback_us{0};
    // GPU-elapsed duration measured with Vulkan timestamp queries (0 when
    // the device exposes no timestamp support). This is the GPU execution
    // time, distinct from the CPU-side submit/wait metrics above.
    std::uint64_t gpu_execute_us{0};
    // Per-pass-kind GPU execution time (microseconds) and completed pass
    // count, indexed by runtime::GpuPassKind. Populated from the compiled
    // per-pass timestamp queries; value 10 is reserved and stays zero.
    std::array<std::uint64_t, runtime::kGpuPassKindCount> gpu_pass_us{};
    std::array<std::uint64_t, runtime::kGpuPassKindCount> gpu_pass_count{};
    // Detailed native Vulkan execution metrics
    std::uint64_t vk_cmd_dispatch_count{0};
    std::uint64_t vk_cmd_draw_count{0};
    std::uint64_t descriptor_allocations{0};
    std::uint64_t barriers_emitted{0};
    std::uint64_t layer_batch_calls{0};
    std::uint64_t layer_instances_processed{0};
    std::uint64_t text_batch_calls{0};
    std::uint64_t glyphs_processed{0};
    // VMA Memory Telemetry
    std::uint64_t vma_allocation_bytes{0};
    std::uint64_t vma_block_bytes{0};
    std::uint64_t vma_allocation_count{0};
    std::uint64_t vma_block_count{0};
    std::uint64_t vma_budget_bytes{0};
    std::uint64_t vma_usage_bytes{0};
    std::uint64_t gpu_asset_cache_hits{0};
    std::uint64_t gpu_asset_cache_misses{0};
    std::uint64_t gpu_asset_cache_initial_uploads{0};
    std::uint64_t gpu_asset_cache_initial_upload_bytes{0};
    std::uint64_t gpu_asset_cache_evictions{0};
    std::uint64_t gpu_asset_cache_evicted_bytes{0};
    std::uint64_t gpu_asset_cache_resident_bytes{0};
    bool command_batch_active{false};
    bool command_batch_started{false};
};

/// Exact GPU timestamp result for one submitted frame-batch slot. The result
/// is delivered only after the slot fence has completed, so consumers can
/// associate device execution with the originating render frame without
/// blocking the render loop or reading pixels back to the CPU.
struct VulkanFrameGpuTiming {
    std::uint64_t frame_index{0};
    std::uint32_t frame_batch_slot{0};
    bool timestamp_valid{false};
    double execute_ms{0.0};
    double device_span_ms{0.0};
    double queue_wait_ms{0.0};
    std::int64_t device_start_trace_ns{0};
    std::int64_t device_end_trace_ns{0};
    // Exact device-elapsed time per compiled pass kind. A frame with no
    // compiled per-pass queries leaves these zero (never fabricated).
    std::array<double, runtime::kGpuPassKindCount> pass_execute_ms{};
    std::array<std::uint32_t, runtime::kGpuPassKindCount> pass_counts{};
};

/// Hardware descriptors returned by the backend-owned physical-device
/// enumeration. Indices are stable for the lifetime of the Vulkan instance
/// and are the only IDs accepted by VulkanBackend's device selector.
struct VulkanDeviceInfo {
    std::uint32_t index{0};
    std::string name{};
    bool discrete{false};
    std::uint64_t device_memory_bytes{0};
    // Stable physical identity.  Vulkan enumeration indices are only local
    // ordering and must never be used to infer a CUDA ordinal.
    std::array<std::uint8_t, 16> device_uuid{};
    bool has_device_uuid{false};
    std::uint32_t pci_domain{0};
    std::uint32_t pci_bus{0};
    std::uint32_t pci_device{0};
    std::uint32_t pci_function{0};
    bool has_pci_identity{false};
};

/// Single host-side authority for the two Vulkan↔CUDA timeline values.
/// The semaphore handles may be exported/imported more than once during a
/// surface lifetime; the generation object survives bridge recreation.
struct InteropGeneration {
    std::atomic<std::uint64_t> vulkan_to_cuda_value{0};
    std::atomic<std::uint64_t> cuda_to_vulkan_value{0};
    std::mutex vulkan_wait_mutex{};
    std::deque<std::uint64_t> pending_vulkan_to_cuda_waits{};

    [[nodiscard]] std::uint64_t next_vulkan_to_cuda() noexcept {
        return vulkan_to_cuda_value.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    [[nodiscard]] std::uint64_t next_cuda_to_vulkan() noexcept {
        return cuda_to_vulkan_value.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    [[nodiscard]] std::uint64_t reserve_vulkan_to_cuda_signal() {
        std::lock_guard lock(vulkan_wait_mutex);
        const auto value =
            vulkan_to_cuda_value.fetch_add(1, std::memory_order_relaxed) + 1;
        pending_vulkan_to_cuda_waits.push_back(value);
        return value;
    }
    [[nodiscard]] std::optional<std::uint64_t>
    take_next_vulkan_to_cuda_wait() {
        std::lock_guard lock(vulkan_wait_mutex);
        if (pending_vulkan_to_cuda_waits.empty()) return std::nullopt;
        const auto value = pending_vulkan_to_cuda_waits.front();
        pending_vulkan_to_cuda_waits.pop_front();
        return value;
    }
    [[nodiscard]] std::uint64_t vulkan_to_cuda() const noexcept {
        return vulkan_to_cuda_value.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t cuda_to_vulkan() const noexcept {
        return cuda_to_vulkan_value.load(std::memory_order_relaxed);
    }
};

#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
// POSIX external objects are file descriptors; on Windows the same handoff
// uses opaque NT handles exported by VK_KHR_external_*_win32.
#ifdef _WIN32
using CudaInteropNativeHandle = void*;
inline constexpr CudaInteropNativeHandle kInvalidCudaInteropNativeHandle = nullptr;
#else
using CudaInteropNativeHandle = int;
inline constexpr CudaInteropNativeHandle kInvalidCudaInteropNativeHandle = -1;
#endif

struct CudaExternalMemoryInfo {
    CudaInteropNativeHandle memory_handle{kInvalidCudaInteropNativeHandle};
    CudaInteropNativeHandle cuda_to_vulkan_semaphore_handle{kInvalidCudaInteropNativeHandle};
    CudaInteropNativeHandle vulkan_to_cuda_semaphore_handle{kInvalidCudaInteropNativeHandle};
    std::uint64_t allocation_size{0};
    std::uint32_t width{0};
    std::uint32_t height{0};
    // 1 = float4 (Chronon render surface), 2 = uchar4 (NVENC BGR0 surface).
    std::uint32_t cuda_array_format{1};
    // True when the two exported opaque FDs refer to timeline semaphores.
    // CUDA imports these with TIMELINE_SEMAPHORE_FD; false keeps the binary
    // semaphore compatibility bridge.
    bool timeline_semaphores{false};
    std::shared_ptr<InteropGeneration> generation{};
    // Host-side wait for the Vulkan frame-batch slot that signaled this
    // surface. CUDA enqueues its external-semaphore wait only after this
    // narrow fence confirms the export submit completed.
    std::function<std::uint64_t()> wait_vulkan_fence{};
};
#endif

/// Analytic grid-background fill parameters (native GPU rasterization of
/// GridBackgroundShape). Colors are authoring-domain values; the backend
/// converts them to linear and folds `opacity` into the alphas exactly like
/// the software render_grid_background_kernel before recording the fill.
struct NativeGridFillParams {
    Vec2 size{};                // logical grid canvas (origin anchor basis)
    Vec2 offset{};              // extra cell-phase offset in pixels
    Color bg_color{0.0f, 0.0f, 0.0f, 1.0f};
    Color grid_color{0.25f, 0.52f, 1.0f, 0.05f};
    float spacing{140.0f};
    float minor_thickness{1.25f};
    float major_thickness{2.75f};
    int major_every{4};
    bool centered{true};
    float edge_fade{0.0f};
    float major_glow{0.0f};
    std::uint32_t style{0};
    float opacity{1.0f};
};

/// Persistent headless Vulkan backend foundation. It owns the device and
/// queue for the runtime lifetime; graph surface execution is added on top of
/// this boundary and never exposes Vulkan handles to graph nodes.
class VulkanBackend final : public graph::RenderBackend {
public:
    explicit VulkanBackend(std::uint32_t device_index = UINT32_MAX);
    ~VulkanBackend() override;

    [[nodiscard]] std::string lane_name() const override {
        return "vulkan_native";
    }

    [[nodiscard]] bool supports_native_video_surface() const noexcept override {
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
        return true;
#else
        return false;
#endif
    }
    [[nodiscard]] bool supports_native_surfaces() const noexcept override {
        return true;
    }
    graph::RenderOpResult create_video_encode_surface(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&) override;
    graph::RenderOpResult copy_surface_to_video_encode(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle) override;

    VulkanBackend(const VulkanBackend&) = delete;
    VulkanBackend& operator=(const VulkanBackend&) = delete;
    VulkanBackend(VulkanBackend&&) noexcept;
    VulkanBackend& operator=(VulkanBackend&&) noexcept;

    [[nodiscard]] static std::vector<VulkanDeviceInfo> enumerate_devices();

    [[nodiscard]] graph::RenderCapabilities capabilities() const noexcept override;
    [[nodiscard]] std::shared_ptr<const renderer::ProcessorRegistrySnapshot>
    processor_snapshot() const noexcept override;
    [[nodiscard]] bool requires_processor_snapshot() const noexcept override;
    std::shared_ptr<cache::FramebufferPool> framebuffer_pool() override;
    /// Compatibility lane policy. Strict/certified jobs disable this for the
    /// current job; unsupported operations then fail with a typed capability
    /// error instead of reading pixels back through the CPU. A warm renderer
    /// may keep the fallback backend attached so a later permissive job can
    /// re-enable it.
    void set_cpu_fallback_allowed(bool allowed) noexcept {
        m_cpu_fallback_allowed = allowed;
    }
    [[nodiscard]] bool cpu_fallback_allowed() const noexcept {
        return m_cpu_fallback_allowed;
    }
    void attach_fallback_backend(std::shared_ptr<graph::RenderBackend> fallback) noexcept {
        if (m_cpu_fallback_allowed) m_fallback_backend = std::move(fallback);
    }
    [[nodiscard]] VulkanBackendStats stats() const noexcept;
    [[nodiscard]] const GpuKernelRegistry& kernel_registry() const noexcept;

    /// Associates the next frame-batch submission with a render-frame index.
    /// This is metadata only; it never waits for or changes GPU execution.
    void set_active_frame_index(std::uint64_t frame_index) noexcept;

    /// Returns timestamp results observed since the previous call. Results
    /// are produced by non-blocking retirement or explicit submission drain.
    [[nodiscard]] std::vector<VulkanFrameGpuTiming>
    consume_completed_frame_timings();

    /// Feeds the backend's GPU counters into the telemetry run record as
    /// name/value pairs (`gpu_submissions`, `passes_executed`,
    /// `gpu_submit_cpu_us`, `gpu_wait_cpu_us`, `frame_slot_wait_count`,
    /// `frame_slot_wait_us`, `readback_us`,
    /// `gpu_upload_bytes`, `gpu_readback_bytes`, `physical_surfaces_peak`,
    /// `cpu_gpu_sync_us`, `gpu_execute_us`).
    void export_gpu_telemetry_counters(
        std::vector<std::pair<std::string, std::uint64_t>>& out) const override;

    /// Number of distinct physical VkImages currently backing the surface
    /// bindings.  Plan-driven aliasing binds several logical handles to one
    /// physical slot, so this is the observable proof that lifetime-disjoint
    /// surfaces share device memory instead of allocating one image per
    /// handle.  Test-observable; not part of the base backend contract.
    [[nodiscard]] std::size_t physical_surface_count() const noexcept;

    /// Frame-batching lifecycle overrides.  While a frame batch is active
    /// every surface operation (composite, transform, blur, matte, glow,
    /// color adjust) records into a single command buffer and defers
    /// submission to end_frame_batch(), producing one vkQueueSubmit per
    /// frame.  Outside a batch the operations keep their immediate
    /// submit+wait semantics, preserving single-pass test compatibility.
    void begin_frame_batch() override;
    void end_frame_batch() override;
    void synchronize_native_dependencies() override;

    /// Plan-driven frame-batch entry point for the command-plan executor.
    /// Every planned pass consumes the canonical ResourceTransition stream
    /// already resolved by the runtime and translates it directly to Vulkan
    /// Synchronization2. Direct/unplanned surfaces use the explicit backend
    /// boundary rather than a second compiled barrier plan. The caller must
    /// invoke the surface operations in plan.passes order; pass_count doubles
    /// as the plan pass index. The backend also consumes plan.resources: each
    /// allocation's handle is resolved against its planned physical slot.
    /// Lifetime-disjoint surfaces alias when safe; the Vulkan backend may
    /// split content-carrying occupants into separate images when merging
    /// them would overwrite resident bytes.
    void begin_plan_batch(const runtime::CommandPlan& plan) override;

    /// Open a replay slot.  The returned command buffer is ready for
    /// recording (VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT).  The caller
    /// records every pass for one compiled frame into it, then calls
    /// end_replay_recording().  Must be called from prepare().
#ifdef CHRONON3D_ENABLE_VULKAN
    [[nodiscard]] VkCommandBuffer begin_replay_recording(std::size_t slot_index);
#endif
    /// Close the replay slot's command buffer so it can be submitted.
    void end_replay_recording(std::size_t slot_index);
    /// Submit a pre-recorded replay slot.  Writes `params` into the slot's
    /// persistently-mapped uniform buffer, then submits the pre-recorded
    /// command buffer with a single vkQueueSubmit.  Waits on the slot's
    /// fence if the previous frame is still in flight — same ring-depth
    /// bound as the live frame-batch path.
    void replay_submit(std::size_t slot_index,
                       const void* params, std::size_t params_size);

    /// Command-batch overrides.  While a command batch is active,
    /// end_frame_batch() no longer submits: it keeps recording into the
    /// single batch command buffer, so N overlays (each a plan execution
    /// frame) accumulate.  end_command_batch() performs exactly one
    /// vkQueueSubmit for all of them.
    void begin_command_batch() override;
    void end_command_batch() override;

    void apply_per_pixel_dof(
        Framebuffer&, std::span<const float>, const DepthOfFieldSettings&,
        const LensModel&, const std::optional<raster::BBox>&) override;
    graph::RenderOpResult draw_node(Framebuffer&, const RenderNode&, const RenderState&,
                                    const Camera&, int, int) override;
    void apply_effect_stack(Framebuffer&, const EffectStack&,
                            const effects::EffectExecutionContext&) override;
    void composite_layer(Framebuffer&, const Framebuffer&, BlendMode,
                         const std::optional<raster::BBox>&,
                         CompositeOperator) override;
    graph::RenderOpResult draw_text_run(
        Framebuffer&, const TextRunShape&, const glm::mat4&, float) override;
    void apply_blur(Framebuffer&, float,
                    const std::optional<raster::BBox>&) override;

    graph::RenderOpResult create_surface(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&) override;
    graph::RenderOpResult release_surface(
        runtime::RenderSurfaceHandle) override;
    [[nodiscard]] bool is_native_surface_valid(
        runtime::RenderSurfaceHandle) const noexcept override;
    /// Waits for all Vulkan work that may reference native CUDA surfaces,
    /// without retiring or destroying those surfaces.
    [[nodiscard]] bool wait_for_pending_submissions() noexcept;
    /// Waits only the frame-batch slots that recorded ``handle``, leaving the
    /// rest of the submission ring in flight.  Used when a native-import slot
    /// is recycled: five other frames may still be running on the GPU.
    [[nodiscard]] bool wait_for_surface_idle(
        runtime::RenderSurfaceHandle handle) noexcept;
    /// Capacity of the native-import ring derived from the backend's actual
    /// frame-batch in-flight window.
    [[nodiscard]] std::size_t native_surface_ring_capacity() const noexcept;
    void release_frame_transient_surfaces() noexcept override;
    void retire_frame_transient_surfaces() noexcept override;
    graph::RenderOpResult upload_surface(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&,
        std::span<const float>) override;
    graph::RenderOpResult upload_surface_region(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&,
        std::int32_t, std::int32_t, std::uint32_t, std::uint32_t,
        std::span<const float>) override;
    graph::RenderOpResult upload_surface_regions(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&,
        std::span<const graph::SurfaceRegionUpload>) override;
    graph::RenderOpResult upload_surface_async(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&,
        std::span<const float>, runtime::UploadTicket&) override;
    graph::RenderOpResult upload_surface_rows_async(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&,
        const raster::BBox&, const UploadRows&,
        runtime::UploadTicket&) override;
    graph::RenderOpResult wait_upload(const runtime::UploadTicket&) override;
    graph::RenderOpResult download_surface(
        runtime::RenderSurfaceHandle, std::span<float>) override;
    graph::RenderOpResult composite_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        BlendMode, CompositeOperator,
        const std::optional<raster::BBox>& = std::nullopt,
        bool gel_transmission = false) override;
    graph::RenderOpResult composite_surface_weighted(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, const std::optional<raster::BBox>& = std::nullopt) override;
    graph::RenderOpResult accumulate_surface_weighted(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float) override;
    graph::RenderOpResult copy_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const std::optional<raster::BBox>& = std::nullopt) override;
    graph::RenderOpResult copy_surface_auxiliary(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const std::optional<raster::BBox>& = std::nullopt) override;
    graph::RenderOpResult fill_rect_surface(
        runtime::RenderSurfaceHandle, std::int32_t, std::int32_t,
        std::int32_t, std::int32_t, const Color&) override;
    graph::RenderOpResult initialize_transparent_surface(
        runtime::RenderSurfaceHandle) override;
    /// Native axis-aligned solid primitive fill. `primitive_kind` is 0 for
    /// rectangles, 1 for rounded rectangles and 2 for ellipses; radii are in
    /// destination pixels.
    /// The shared push-constant vertices slot carries polygon/grid data and
    /// reserved shape parameters without enlarging the 128-byte block. Closed-
    /// shape stroke dispatch remains fail-closed pending pixel parity tests.
    graph::RenderOpResult fill_solid_shape_surface(
        runtime::RenderSurfaceHandle, std::int32_t, std::int32_t,
        std::int32_t, std::int32_t, const Vec4& shape,
        const Vec4& line, const Color&,
        const std::array<Vec2, 8>& vertices = {},
        std::span<const std::uint32_t> mask_words = {});
    /// Stroke runs plus the closed fill polygon that clips the stroke to its
    /// outside (`fill_contours` holds each ring's vertex count; an empty list
    /// means one ring, and fewer than three fill vertices means no fill).
    graph::RenderOpResult fill_dashed_path_surface(
        runtime::RenderSurfaceHandle, std::int32_t, std::int32_t,
        std::int32_t, std::int32_t, float, const Color&,
        std::span<const Vec2>, std::span<const std::uint32_t>,
        std::span<const Vec2>, std::span<const std::uint32_t>,
        bool round_cap = false);
    graph::RenderOpResult fill_path_surface(
        runtime::RenderSurfaceHandle, std::span<const Vec2>, const Color&);
    /// Native even-odd polygon fill over the half-open destination rectangle
    /// [x0,x1) x [y0,y1), with an analytic coverage ramp of `ramp` pixels.
    /// Vertices travel through the path geometry storage buffer, so the fill
    /// is not limited to the eight push-constant vertices and never needs an
    /// intermediate tessellation (no interior seams on opaque plates).
    /// `contours` carries the vertex count of each closed ring so islands and
    /// cut-outs fill in the same dispatch; an empty list means one ring.
    graph::RenderOpResult fill_polygon_surface(
        runtime::RenderSurfaceHandle, std::int32_t, std::int32_t,
        std::int32_t, std::int32_t, std::span<const Vec2>,
        std::span<const std::uint32_t>, const Color&, float ramp = 1.0f);
    /// Native analytic grid background fill over the half-open destination
    /// rectangle [x0,x1) x [y0,y1). Mirrors the software
    /// render_grid_background_kernel per-pixel feather and blend semantics.
    graph::RenderOpResult fill_grid_surface(
        runtime::RenderSurfaceHandle destination,
        std::int32_t x0, std::int32_t y0,
        std::int32_t x1, std::int32_t y1,
        const NativeGridFillParams& params);
    graph::RenderOpResult transform_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        int, int, float) override;
    graph::RenderOpResult transform_surface_affine(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const runtime::SurfaceAffineTransform&) override;
    graph::RenderOpResult blur_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, bool, bool) override;
    graph::RenderOpResult blur_surface_roi(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, bool, bool, int, int, int, int) override;
    graph::RenderOpResult dof_depth_stamp_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, int, int, int, int, int, int, bool, bool = false) override;
    graph::RenderOpResult dof_blur_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, bool, int, int, int, int,
        float, bool) override;
    graph::RenderOpResult dof_blur_disk_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, int, int, int, int,
        float, bool, float, int) override;
    graph::RenderOpResult occlusion_tag_surface(
        runtime::RenderSurfaceHandle mask,
        runtime::RenderSurfaceHandle layer_depth,
        runtime::RenderSurfaceHandle frame_depth,
        bool merge) override;
    graph::RenderOpResult directional_blur_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, float, int) override;
    graph::RenderOpResult radial_blur_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, float, int) override;
    graph::RenderOpResult camera_ring_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const CameraRingParams&) override;
    graph::RenderOpResult sdf_bevel_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, const SdfBevelParams&, float) override;
    graph::RenderOpResult warp_bulk_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, const graph::WarpBulkParams&) override;
    graph::RenderOpResult generate_bulk_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const graph::GenerateBulkParams&) override;
    graph::RenderOpResult lut_bulk_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, const graph::LutBulkParams&) override;
    graph::RenderOpResult sharpen_combine_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, float, float) override;
    graph::RenderOpResult glow_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, const Color&) override;
    graph::RenderOpResult glow_advanced_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const GlowAdvancedParams&) override;
    graph::RenderOpResult halation_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const HalationParams&) override;
    graph::RenderOpResult inner_glow_composite_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const Color&, float) override;
    graph::RenderOpResult bloom_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, float) override;
    graph::RenderOpResult bloom_pyramid_surfaces(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle,
        std::span<const runtime::RenderSurfaceHandle>,
        float, float, float) override;
    graph::RenderOpResult color_adjust_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        float, float, const Color&, float) override;
    graph::RenderOpResult color_transform_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const graph::NativeColorTransform&) override;
    graph::RenderOpResult chromatic_transform_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const ChromaticAberrationParams&) override;
    graph::RenderOpResult lighting_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const Color&) override;
    graph::RenderOpResult lighting_surface_points(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        const Color&, std::span<const float>, std::uint32_t,
        Vec3, float, int, int, float,
        const Vec4& relight_params,
        const Vec4& relight_specular,
        runtime::RenderSurfaceHandle light_wrap,
        const Vec4& light_wrap_params,
        const Vec4& light_wrap_raster) override;
    graph::RenderOpResult matte_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, bool, bool,
        int matte_origin_x = 0, int matte_origin_y = 0) override;
    /// Native rounded-rectangle alpha mask (see RenderBackendSurfaceApi).
    /// Built from the existing analytic polygon coverage kernel plus the
    /// matte kernel, so a masked video clip stays fully device-resident.
    graph::RenderOpResult mask_rounded_rect_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        runtime::RenderSurfaceHandle, float, float, float, float,
        float, float, bool inverted = false) override;
    graph::RenderOpResult draw_text_run_surface(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        std::span<const runtime::GlyphInstance>) override;
    graph::RenderOpResult draw_text_run_surface_timed(
        runtime::RenderSurfaceHandle, runtime::RenderSurfaceHandle,
        std::span<const runtime::GlyphInstance>, float, const Color&, bool) override;

    /// Draw a text run directly into the final destination — zero
    /// intermediate surface, zero clear, zero composite after.
    graph::RenderOpResult draw_text_batch(
        runtime::RenderSurfaceHandle destination,
        std::span<const runtime::GlyphStatic> glyphs,
        std::span<const runtime::TextRunDynamic> runs,
        std::span<const runtime::RenderSurfaceHandle> atlas_pages,
        std::span<const runtime::GlyphPaint> paints) override;

    /// Execute a compiled GPU layer batch.  Every instance in `instances`
    /// is composited into `destination` in painter order.  `resources` maps
    /// resource_index→texture/atlas handle; `transforms` maps
    /// transform_index→4×4 matrix (flat float span, 16 floats per transform);
    /// `paints` maps paint_index→color uniform (flat float span, 8 floats
    /// per paint: r,g,b,a,brightness,contrast,tint_amount,flags).
    graph::RenderOpResult execute_layer_batch(
        runtime::RenderSurfaceHandle destination,
        std::span<const runtime::LayerInstance> instances,
        std::span<const runtime::RenderSurfaceHandle> resources,
        std::span<const float> transforms,
        std::span<const float> paints) override;

    /// First GPU-driven particle step: a stateless compute pass derives
    /// billboard instances from the emitter and absolute time, then reuses the
    /// layer-batch rasterizer.  The CPU sampler remains the oracle; procedural
    /// and sprite billboards are supported (sprite emitters bind the prepared
    /// sprite surface as `transparent_source`), while path emitters and
    /// unsupported blends fail closed.
    graph::RenderOpResult execute_gpu_particle_batch(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle transparent_source,
        const ParticleEmitterParams& emitter,
        double seconds,
        const glm::mat4& transform = glm::mat4(1.0f),
        float opacity = 1.0f,
        const std::optional<raster::BBox>& clip = std::nullopt);
    graph::RenderOpResult draw_inline_mesh_surface(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle texture,
        std::span<const float> projected_lit_vertices,
        std::span<const std::uint32_t> indices,
        std::int32_t x0, std::int32_t y0, std::int32_t x1, std::int32_t y1,
        const Color& premultiplied_tint,
        std::optional<float> alpha_cutoff,
        runtime::RenderSurfaceHandle depth_destination =
            runtime::kInvalidRenderSurfaceHandle,
        float depth_marker = 1.0f,
        const graph::InlineMeshShadingParams& shading = {}) override;

    /// Rasterize light-space caster triangles into `depth_map` (r = nearest
    /// depth, g = coverage). Vertices are packed as (x_px, y_px, depth, 1).
    graph::RenderOpResult shadow_map_caster_surface(
        runtime::RenderSurfaceHandle depth_map,
        std::span<const float> light_space_vertices,
        std::span<const std::uint32_t> indices,
        std::int32_t x0, std::int32_t y0,
        std::int32_t x1, std::int32_t y1);

    /// Apply PCF shadow visibility from `depth_map` to `source`.
    graph::RenderOpResult shadow_map_apply_surface(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle depth_map,
        const rendering::ShadowApplyParams& params);

    /// True only when both production shadow kernels are registered on the
    /// active device. Callers must fail closed when this is false.
    [[nodiscard]] bool supports_shadow_map() const noexcept;

#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
    graph::RenderOpResult create_cuda_external_surface(
        runtime::RenderSurfaceHandle, const runtime::SurfaceDesc&);
    graph::RenderOpResult copy_surface_to_cuda_encoder(
        runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle destination,
        bool wait_for_completion = true);
    graph::RenderOpResult prepare_cuda_surface_for_vulkan(
        runtime::RenderSurfaceHandle);
    [[nodiscard]] CudaExternalMemoryInfo export_cuda_external_memory(
        runtime::RenderSurfaceHandle) const;
    /// Returns true only when the CUDA context belongs to the same physical
    /// device selected by this Vulkan backend. External memory/semaphores are
    /// not portable across mismatched CUDA/Vulkan devices.
    [[nodiscard]] bool cuda_context_matches_device(CUcontext) const noexcept;
#endif

#ifdef CHRONON3D_ENABLE_VULKAN
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    [[nodiscard]] VkDevice device() const noexcept { return m_device; }
    [[nodiscard]] double init_instance_ms() const noexcept { return m_init_instance_ms; }
    [[nodiscard]] double init_device_ms() const noexcept { return m_init_device_ms; }
    [[nodiscard]] double init_pipelines_ms() const noexcept { return m_init_pipelines_ms; }
#endif

private:
    /// Batched surface operation (audit N4).
    ///
    /// `touched`/`read_surfaces` list every surface the op will resolve. On the
    /// decoupled path (a batch already owns the recording window) they are
    /// leased under the surface-store lock, which is then released: the
    /// recording phase drives the submission ring alone, and the generation
    /// token is revalidated across the hand-off before the first command is
    /// recorded. A batch-owning (legacy per-op submit) call still needs both
    /// domains, because it also performs the batch transition, and resolves
    /// through the store — no lease is taken there.
    template <typename Fn>
    graph::RenderOpResult run_batched_surface_op(
        std::span<const runtime::RenderSurfaceHandle> touched,
        std::span<const runtime::RenderSurfaceHandle> read_surfaces,
        Fn&& fn);
#ifdef CHRONON3D_ENABLE_VULKAN
    /// The `*_unlocked` cores: single-owner, and they never re-acquire a
    /// contention domain. The public begin/end entries take the
    /// submission/surface domain locks exactly once and delegate here;
    /// run_batched_surface_op and begin_plan_batch call the cores directly
    /// instead of re-entering either domain for every operation.
    /// "Unlocked" names the cores (no re-entrant acquisition), not their
    /// callers: the public entries and the legacy per-op path hold both
    /// domains across this call.
    void begin_frame_batch_unlocked();
    void end_frame_batch_unlocked();
#endif
    void composite_legacy_surface(
        Framebuffer& destination, const Framebuffer& source, BlendMode mode,
        const std::optional<raster::BBox>& clip);
    [[noreturn]] static void unsupported(const char* operation);

#ifdef CHRONON3D_ENABLE_VULKAN
    VkInstance m_instance{VK_NULL_HANDLE};
    VkPhysicalDevice m_physical_device{VK_NULL_HANDLE};
    VkDevice m_device{VK_NULL_HANDLE};
    VkQueue m_queue{VK_NULL_HANDLE};
    VkCommandPool m_command_pool{VK_NULL_HANDLE};
    std::uint32_t m_queue_family{0};
    // VK_EXT_calibrated_timestamps availability on the selected device,
    // detected at construction.  Enables real GPU→CPU timeline calibration
    // for the Perfetto "Chronon Vulkan Queue" track (Fase 6); when false the
    // backend reports only CPU-side submit/fence-wait events.
    bool m_calibrated_timestamps_supported{false};
    std::unique_ptr<VulkanDebugContext> m_debug_context;
    double m_init_instance_ms{0.0};
    double m_init_device_ms{0.0};
    double m_init_pipelines_ms{0.0};
#endif
    // Always-on fallback frame counter. note_cpu_fallback() runs on render
    // threads that carry no profiling context, so this count cannot live in
    // the thread-local RenderCounters.
    std::atomic<std::uint64_t> m_software_fallback_frames{0};
    bool m_cpu_fallback_allowed{true};
    std::shared_ptr<graph::RenderBackend> m_fallback_backend{};
    void note_cpu_fallback() noexcept;
};

[[nodiscard]] std::unique_ptr<graph::RenderBackend> make_vulkan_backend(
    std::uint32_t device_index = UINT32_MAX);

} // namespace chronon3d::backends::vulkan
