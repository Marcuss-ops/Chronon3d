#pragma once

#ifdef CHRONON3D_ENABLE_VULKAN

#include <chronon3d/backends/vulkan/vulkan_backend.hpp>
#include "vulkan_ring_depths.hpp"
#include "vulkan_surface_materializer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace chronon3d::backends::vulkan {

inline constexpr std::size_t kVulkanFrameBatchSlotCount = 6;

namespace detail {
using SurfaceBindingMap = std::unordered_map<runtime::RenderSurfaceHandle, std::size_t>;
using SurfaceHandleSet = std::unordered_set<runtime::RenderSurfaceHandle>;
using RecordingSlotMaskMap = std::unordered_map<runtime::RenderSurfaceHandle, std::uint8_t>;
using FrameSlotTransientLists = std::array<
    std::vector<runtime::RenderSurfaceHandle>, kVulkanFrameBatchSlotCount>;
struct SurfaceRetirementCallbacks {
    void* context{};
    void (*clear_initialized)(void*, std::size_t){};
    void (*prune_unused_slots)(void*, std::size_t){};
};
std::size_t retire_frame_slot_transients(
    SurfaceBindingMap&, SurfaceHandleSet&, RecordingSlotMaskMap&,
    FrameSlotTransientLists&, std::size_t, std::span<const bool>,
    SurfaceRetirementCallbacks, std::size_t retained_slot_limit);
} // namespace detail

// Exact frame-batch slot ownership (TICKET-DEFERRED-SURFACE-SLOT-HINT). Bit i
// of a mask is frame-batch slot i. A handle's mask is the set of slots whose
// recorded commands resolved it since its last release.
inline constexpr std::uint8_t frame_slot_bit(std::size_t slot) noexcept {
    return static_cast<std::uint8_t>(1u << slot);
}

// True when no slot named in `mask` is still busy. `busy` is indexed by
// frame-batch slot; slots beyond its extent count as idle. A slot is busy while
// its submission is in flight or while it is being recorded.
inline bool recording_slots_retired(std::uint8_t mask,
                                    std::span<const bool> busy) noexcept {
    for (std::size_t slot = 0; slot < 8; ++slot) {
        if ((mask & frame_slot_bit(slot)) != 0 && slot < busy.size() &&
            busy[slot]) {
            return false;
        }
    }
    return true;
}

// Sole authority for Vulkan-native surface binding/materialization state and
// physical-slot selection. Planned bindings are exact: the authority never
// silently substitutes another slot. Dynamic slot selection is confined to
// the explicitly unplanned/lazy path.
template <typename ImageT, typename OwnerT>
class VulkanSurfaceAuthority {
public:
    // The surface store is an independent contention domain.  Callers that
    // touch the store through VulkanBackend take this lock; command recording
    // additionally takes VulkanSubmissionAuthority::mutex.  Keeping the lock
    // beside the state makes the authority boundary explicit and prevents a
    // backend-wide mutex from becoming the accidental owner of surface
    // concurrency.
    mutable std::mutex mutex;

    // Frame-transient physical images are expensive to materialize (especially
    // at 1080p). Keep a bounded warm pool after their logical binding is
    // retired; the next compiled frame can rebind the exact slot without
    // recreating VkImage/device memory. The bound and its relation to the
    // submission ring are owned by vulkan_ring_depths.hpp, together with the
    // peak-VRAM warning that governs the daemon's job serialization.
    static constexpr std::size_t kMaxRetainedTransientSlots =
        kMaxRetainedTransientSurfaceSlots;

    struct PhysicalSurface {
        ImageT image{};
        runtime::SurfaceDesc desc{};
    };

    // ── Recording lease + generation token (audit N4) ────────────────────
    //
    // A recording op resolves its surfaces under this store's lock, then
    // releases it and drives the submission ring. `SurfaceLease` is that
    // hand-off: it carries the resolved image, its physical slot and the
    // slot's generation token. The writer paths below refuse to erase or
    // re-materialize a leased slot, so the pin is what makes the hand-off
    // safe; the token turns a pin-enforcement bug into a loud failure instead
    // of a silent use-after-free.
    //
    // `slot_tokens` is a fixed array so a lease can read its slot's token
    // without the store lock (stable addresses + atomic reads). Slots beyond
    // the array are untracked and rely on the pin alone.
    static constexpr std::size_t kTrackedSurfaceSlots = 4096;
    static constexpr std::size_t kInvalidSurfaceSlot =
        std::numeric_limits<std::size_t>::max();

    struct SurfaceLease {
        ImageT* image{nullptr};
        std::size_t slot{kInvalidSurfaceSlot};
        std::uint64_t token{0};
        runtime::RenderSurfaceHandle handle{runtime::kInvalidRenderSurfaceHandle};
        bool valid{false};
    };

    std::array<std::atomic<std::uint64_t>, kTrackedSurfaceSlots> slot_tokens{};
    // Slot pin counts. Store-mutex guarded: only writers (prune/materialize)
    // and lease acquisition/release read them while holding that lock.
    std::unordered_map<std::size_t, std::size_t> slot_pins{};

    std::unordered_map<std::size_t, PhysicalSurface> physical_surfaces{};
    detail::SurfaceBindingMap surface_bindings{};
    // Explicit planned aliasing. The compiled planner deliberately backs
    // lifetime-disjoint logical handles with one physical slot (that is why
    // gpu_surface_copy_frames can reach 0). The plan is the only authority
    // that may declare such a pair, so it registers every compiled occupant
    // of a slot here before binding. A slot may then be shared only by handles
    // the same plan named; any other occupant — notably the NVENC/encode ring
    // created outside the plan — remains a hard failure (the 077a44275 guard).
    // Storage note (TICKET-PERFORMANCE-AUDIT-2026-10, binding scratch): a
    // group is a tiny retained-capacity vector, not a node-based set. The
    // compiled batch rebuilds the whole table at every begin_plan_batch; with
    // node sets that rebuild allocated on every bind (measured: 12 global
    // allocations per rebuild). `clear_planned_aliases()` now empties each
    // group in place, keeping the map nodes and per-group capacity, so the
    // steady-state rebuild is allocation-free. Membership semantics are
    // unchanged: per handle, groups never merged across slots.
    struct PlannedAliasGroup {
        std::vector<runtime::RenderSurfaceHandle> occupants{};
    };
    std::unordered_map<std::size_t, PlannedAliasGroup> planned_alias_groups{};
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
    // CUDA releases stay pending until the surface is actually referenced by
    // Vulkan. Only acquired surfaces participate in the current submission.
    std::unordered_set<std::size_t> cuda_pending_surfaces{};
    std::unordered_set<std::size_t> cuda_ready_surfaces{};

bool acquire_pending_cuda_surface(std::size_t slot);
    std::unordered_set<std::size_t> cuda_export_ready_surfaces{};
    // End-of-job drain for the CUDA/NVENC handoff bookkeeping. The external
    // consumer (decoder/encoder) is closed at the job boundary, so every
    // pending handoff is finished: clearing the sets prevents a stale slot id
    // from matching a surface allocated by the next job on a warm daemon, and
    // clearing `export_handed_off` lets the prune reclaim those slots.
    void clear_cuda_interop_state();
#endif
    struct DeferredSurfaceRelease {
        runtime::RenderSurfaceHandle handle{runtime::kInvalidRenderSurfaceHandle};
        // Most recent owning slot (highest set bit of slot_mask); diagnostic.
        std::size_t slot{0};
        std::uint64_t requested_frame_index{0};
        // Exact set of frame-batch slots that referenced `handle` since its last
        // release. The release waits until every slot named here is retired.
        std::uint8_t slot_mask{0};
    };
    std::vector<DeferredSurfaceRelease> deferred_surface_releases{};
    // P5 (TICKET-PERF-P5-VULKAN-DEFERRED-RELEASE-VECTOR-MOVE-ALLOC-20261117):
    // persistent swap partner for flush_deferred_surface_releases().  Both
    // vectors keep their high-water heap block, so the steady-state flush is
    // allocation-free.
    std::vector<DeferredSurfaceRelease> deferred_surface_releases_scratch{};
    // Per-handle recording-slot masks (see frame_slot_bit). Written only on the
    // recording path, which holds the submission domain, and read by the
    // release/retire paths, which hold both domains.
    detail::RecordingSlotMaskMap recording_slot_masks{};
    // Surface-lifecycle peaks are guarded by `mutex`, like the containers
    // they describe. `retained_bindings_high_water` counts live logical
    // handle→slot bindings (including planned aliases); the pending peak counts
    // queued deferred releases, not cumulative releases.
    std::uint64_t pending_release_high_water{0};
    std::uint64_t retained_bindings_high_water{0};
    std::uint64_t release_delay_frames{0};
    std::uint64_t release_delay_frames_high_water{0};
    std::uint64_t overflow_wait_count{0};
    detail::SurfaceHandleSet unplanned_surface_handles{};
    static constexpr std::size_t kFrameBatchSlotCount =
        kVulkanFrameBatchSlotCount;
    detail::FrameSlotTransientLists frame_slot_transient_handles{};
    // P0/P1 hardening: compiled placement slots (bind()) are plan-local 0..N
    // but were aliased into the same size_t namespace as the backend-global
    // unplanned allocator (ensure()/next_slot).  Start the unplanned allocator
    // high so a plan slot 0 never collides with a backend-global slot 0 under
    // concurrent jobs with divergent plans.  Compiled vs external is now a
    // different numeric range; logical equality is by slot+domain, not slot
    // alone.  See docs/architecture/VULKAN-AUTHORITY-MAP.md.
    static constexpr std::size_t kUnplannedSlotBase = 1u << 20;
    std::size_t next_slot{kUnplannedSlotBase};

    // Policy owns binding state; materializer owns only the physical Vulkan
    // mechanism. It receives an already-selected Image record and never a
    // physical slot, so it cannot make placement decisions.
    VulkanSurfaceMaterializer<ImageT, OwnerT> materializer_{};
    OwnerT* owner_{nullptr};

    // ── Planned alias policy ─────────────────────────────────────────────

    /// Register ``handle`` as a compiled occupant of ``slot``. Called for
    /// every allocation of the plan before the exact binds so the slot's
    /// group is exactly the plan's occupant set.
void register_planned_occupant(
        std::size_t slot, runtime::RenderSurfaceHandle handle);

    /// Convenience for callers/tests that know one alias pair explicitly.
void register_planned_alias(runtime::RenderSurfaceHandle handle_a,
                                runtime::RenderSurfaceHandle handle_b,
                                std::size_t slot);

    /// The plan's alias declarations are per-plan, so the compiled batch
    /// rebuilds them from scratch at every bind.  Empties each group in place:
    /// map nodes and per-group capacity survive for the next rebuild.
void clear_planned_aliases() noexcept;

[[nodiscard]] bool is_registered_alias(
        runtime::RenderSurfaceHandle handle,
        runtime::RenderSurfaceHandle other,
        std::size_t slot) const noexcept;

[[nodiscard]] bool valid(runtime::RenderSurfaceHandle handle) const noexcept;

[[nodiscard]] std::size_t physical_count() const noexcept;

[[nodiscard]] std::size_t binding_count() const noexcept;

[[nodiscard]] std::size_t deferred_release_count() const noexcept;

    /// Record that the frame-batch slot ``slot`` referenced ``handle``.
void note_recording_slot(runtime::RenderSurfaceHandle handle,
                             std::size_t slot);

[[nodiscard]] std::uint8_t recording_slot_mask(
        runtime::RenderSurfaceHandle handle) const noexcept;

[[nodiscard]] bool can_retire_surface(
        runtime::RenderSurfaceHandle handle, std::span<const bool> busy) const noexcept;

    /// True while the CUDA/NVENC consumer owns the image in this physical
    /// slot: the surface was handed off on submit and has not been returned by
    /// `acquire_pending_cuda_surface()`, or the handoff is still pending. A
    /// consumer-owned slot is never a destroy *or a reuse* candidate: binding
    /// a different logical surface to it, or re-materializing it at another
    /// extent/format, would destroy memory the external consumer still maps
    /// (validation: VUID-vkDestroyImage-image-01000).
[[nodiscard]] bool slot_export_owned(std::size_t slot) const noexcept;

void forget_recording_slots(runtime::RenderSurfaceHandle handle);

void enqueue_deferred_release(DeferredSurfaceRelease release);

void note_binding_created() noexcept;

void note_release_delay(std::uint64_t requested_frame_index,
                            std::uint64_t released_frame_index) noexcept;

[[nodiscard]] bool note_overflow_if_needed(std::size_t capacity) noexcept;

    // ── Generation token (lock-free reads) ───────────────────────────────

[[nodiscard]] bool slot_token_tracked(std::size_t slot) const noexcept;

[[nodiscard]] std::uint64_t slot_token(std::size_t slot) const noexcept;

void bump_slot_token(std::size_t slot) noexcept;

    // ── Lease lifecycle (store lock held) ────────────────────────────────

    /// Pin the handle's physical slot and hand back the resolved image.
    /// Throws when the handle is not bound — a recording op must never
    /// silently record against a surface it never resolved.
[[nodiscard]] SurfaceLease acquire_lease(
        runtime::RenderSurfaceHandle handle);

void release_lease(const SurfaceLease& lease) noexcept;

[[nodiscard]] bool slot_pinned(std::size_t slot) const noexcept;

    /// Lock-free. A recording op calls this between the state lookup and the
    /// ring registration; false means the slot changed or was erased, so the
    /// lease must be re-acquired (or the op must fail loudly).
[[nodiscard]] bool revalidate(const SurfaceLease& lease) const noexcept;

void clear_leases() noexcept;

    /// Writer-side half of the pin invariant: a slot under an in-flight
    /// recording lease must not be re-materialized or erased. Failing loudly
    /// here is strictly better than destroying a VkImage another thread is
    /// still recording into.
void require_not_leased(std::size_t slot, const char* mutation) const;

[[nodiscard]] bool is_job_persistent(
        runtime::RenderSurfaceHandle handle) const noexcept;

[[nodiscard]] bool slot_in_use(std::size_t slot) const noexcept;

[[nodiscard]] std::size_t bound_slot(runtime::RenderSurfaceHandle handle) const;

ImageT& resolve(runtime::RenderSurfaceHandle handle);

[[nodiscard]] bool slot_has_initialized_occupant(
        std::size_t slot, runtime::RenderSurfaceHandle self) const noexcept;

    // Compiled/materialized path. The caller already has an exact physical
    // slot from CommandPlan/CompiledResourceTable. Placement is immutable here:
    // no pinning, diversion, reuse search or next_slot mutation is permitted.
ImageT& bind(runtime::RenderSurfaceHandle handle,
                 std::size_t slot,
                 const runtime::SurfaceDesc& desc,
                 std::span<const runtime::RenderSurfaceHandle> planned_occupants = {});

    // Explicit compatibility/unplanned path. This is the only API allowed to
    // select or reselect a physical slot dynamically. Demolition Debt exit
    // condition: compiled execution never calls ensure(); once all direct
    // callers are planned, this policy can be removed entirely.
ImageT& ensure(runtime::RenderSurfaceHandle handle,
                   const runtime::SurfaceDesc& desc);

void prune_unused_slots();

void prune_unused_slots(std::size_t max_retained);

    // A compiled plan can leave behind transient slots that were previously
    // bound by create_surface() but are no longer occupied after the backend
    // derives its content-aware placement. Reclaim those slots immediately;
    // the normal prune policy intentionally retains a warm pool.
void reclaim_unused_transient_slots();

    // JobPersistent backing outlives frame retirement, but it must not outlive
    // its final logical owner. Retire only unbound, unpinned, non-exported
    // persistent slots at the owning job boundary.
std::size_t retire_unbound_job_persistent_surfaces();

private:
void prune_unused_slots_impl(bool force, std::size_t max_retained);

public:
    // ── Per-frame-batch-slot transient retirement ────────────────────────
    //
    // Frame-transient images that were materialized *while a frame batch was
    // recording* are owned by that batch slot: once the slot's fence signals,
    // the GPU no longer reads them and their logical binding can be dropped so
    // the next occupant re-materializes content instead of trusting stale
    // bytes.  The record is deliberately scoped: only handles materialized
    // inside an active frame slot are recorded, so a host-provided surface
    // created by the transfer ingress outside a batch (for example
    // create_surface() during preparation) is never retired by a frame
    // boundary.  That distinction is exactly what made the earlier "retire
    // every transient in the slot namespace" remedy erase host content and
    // get reverted (TICKET-AUDIT-2026-09-12-REMEDIATION §7).

    /// Record a transient surface materialized while ``slot`` was the active
    /// frame-batch slot.  Idempotent: a handle appears at most once per slot.
void record_frame_slot_transient(std::size_t slot,
                                     runtime::RenderSurfaceHandle handle);

    /// Retire the handles recorded for a completed frame-batch slot: drop each
    /// logical binding and clear the retained image's ``initialized`` flag so
    /// the next occupant re-materializes content.  The physical image stays in
    /// the warm pool (bounded by ``prune_unused_slots``).  Returns the number
    /// of bindings released so the caller can account for them.  Handles that
    /// were never recorded for this slot — host surfaces, another slot's
    /// transients, persistent assets — are never touched.
std::size_t retire_frame_slot_transients(
        std::size_t slot, std::span<const bool> busy = {});

protected:
void require_owner();

ImageT& bind_planned_exact(runtime::RenderSurfaceHandle handle,
                               std::size_t slot,
                               const runtime::SurfaceDesc& desc,
                               std::span<const runtime::RenderSurfaceHandle>
                                   planned_occupants);

ImageT& bind_unplanned(runtime::RenderSurfaceHandle handle,
                           std::size_t slot,
                           const runtime::SurfaceDesc& desc);

ImageT& materialize_binding(runtime::RenderSurfaceHandle handle,
                                std::size_t slot,
                                const runtime::SurfaceDesc& desc);
};

} // namespace chronon3d::backends::vulkan

#endif // CHRONON3D_ENABLE_VULKAN
