#pragma once

// =============================================================================
// gpu_asset_cache.hpp — ContentCache: decoded assets → GPU device-local surfaces
//
// Cache family: ContentCache (see cache/cache_taxonomy.hpp).
//
/// Engine-local cache for decoded assets promoted to device-local surfaces.
/// Keys by ContentDigest + PixelFormat + dimensions.  Same key ⇒ same GPU
/// surface, always.  The cache owns logical handles and releases backend
/// storage on eviction; it does not duplicate the RenderSurfaceRegistry or
/// asset resolver.
// =============================================================================

#include <chronon3d/assets/prepared_asset_manifest.hpp>
#include <chronon3d/render_graph/render_backend.hpp>
#include <chronon3d/runtime/render_surface.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>
#include <utility>

namespace chronon3d::runtime {

struct GpuAssetKey {
    assets::ContentDigest content_digest{};
    PixelFormat format{PixelFormat::Unknown};
    std::uint32_t width{0};
    std::uint32_t height{0};

    friend bool operator==(const GpuAssetKey&, const GpuAssetKey&) = default;
};

struct GpuAssetKeyHash {
    std::size_t operator()(const GpuAssetKey& key) const noexcept {
        std::size_t result = 0;
        for (const auto byte : key.content_digest.bytes) {
            result ^= static_cast<std::size_t>(std::to_integer<unsigned char>(byte)) +
                static_cast<std::size_t>(0x9e3779b9u) + (result << 6u) + (result >> 2u);
        }
        result ^= static_cast<std::size_t>(key.format) +
            static_cast<std::size_t>(0x9e3779b9u) + (result << 6u) + (result >> 2u);
        result ^= key.width + static_cast<std::size_t>(0x9e3779b9u) + (result << 6u) + (result >> 2u);
        result ^= key.height + static_cast<std::size_t>(0x9e3779b9u) + (result << 6u) + (result >> 2u);
        return result;
    }
};

/// Deterministic cache identity for a CPU-rounded image crop. The source
/// content digest plus the integer crop and the scaled radius fully determine
/// the cached RGBA32F surface; any change in digest, crop, radius or size must
/// produce a different key (and therefore a cache miss). Kept byte-compatible
/// with the identity previously built inline in source_node_native_image.cpp.
inline GpuAssetKey make_rounded_image_cache_key(
    const assets::ContentDigest& source_digest,
    int src_x, int src_y, int src_w, int src_h, float scaled_radius) noexcept {
    struct Identity {
        decltype(source_digest.bytes) digest;
        std::int32_t x{0};
        std::int32_t y{0};
        std::int32_t width{0};
        std::int32_t height{0};
        std::uint32_t radius_bits{0};
    };
    static_assert(std::is_trivially_copyable_v<Identity>);
    const Identity identity{
        source_digest.bytes, src_x, src_y, src_w, src_h,
        std::bit_cast<std::uint32_t>(scaled_radius)};
    return GpuAssetKey{
        assets::sha256_string(std::string_view(
            reinterpret_cast<const char*>(&identity), sizeof(identity))),
        PixelFormat::Rgba32Float,
        static_cast<std::uint32_t>(src_w),
        static_cast<std::uint32_t>(src_h)};
}

struct GpuAssetAcquireResult {
    RenderSurfaceHandle handle{kInvalidRenderSurfaceHandle};
    bool cache_hit{false};
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        return handle != kInvalidRenderSurfaceHandle && error.empty();
    }
};

struct GpuAssetCacheStats {
    std::size_t hits{0};
    std::size_t misses{0};
    std::size_t evictions{0};
    std::size_t upload_bytes{0};
    std::size_t resident_bytes{0};
    std::size_t initial_uploads{0};
    std::size_t initial_upload_bytes{0};
    std::size_t evicted_bytes{0};
    /// Backend release_surface() failures observed while evicting.  When
    /// non-zero the device may still hold memory that the cache can no
    /// longer account for through resident_bytes.
    std::size_t release_failures{0};
    /// AUDIT-2026-09-09 E-03 — release_surface() answered
    /// UnsupportedCapability (backend never owned the allocation). The
    /// accounting released is therefore "logical only"; keeping it distinct
    /// from release_failures makes the CPU-backend case observable without
    /// masking real device-release failures.
    std::size_t unsupported_capability_releases{0};
};

/// Engine-local cache for decoded assets promoted to device-local surfaces.
/// The cache owns logical handles and releases backend storage on eviction;
/// it does not duplicate the RenderSurfaceRegistry or asset resolver.
///
/// Thread-safety model: `m_mutex` protects only the cache bookkeeping and
/// the RenderSurfaceRegistry (which is not internally synchronized).  Device
/// calls on the RenderBackend (create/upload/release) are deliberately made
/// OUTSIDE the cache mutex — every backend already serializes its own surface
/// API internally — so a slow upload or eviction never blocks cache lookups
/// for other assets.  Concurrent population of the same key is deduplicated
/// through `m_inflight` + `m_inflight_cv`.
class GpuAssetCache {
public:
    // F4.3 — the DEFAULT budget is bounded (512 MB): both production
    // instances (RuntimeContext::m_gpu_asset_cache and the styled-glyph cache
    // inside GpuGlyphAtlas) default-construct, so a default of 0 meant
    // "unbounded" — VRAM growth without limit in a long-lived daemon as
    // distinct assets accumulate. Callers that genuinely want unbounded
    // residency (tests, explicit policy) still pass 0 explicitly.
    static constexpr std::size_t kDefaultBudgetBytes = 512ULL * 1024ULL * 1024ULL;
    explicit GpuAssetCache(std::size_t budget_bytes = kDefaultBudgetBytes)
        : m_budget_bytes(budget_bytes) {}
    ~GpuAssetCache();

    GpuAssetCache(const GpuAssetCache&) = delete;
    GpuAssetCache& operator=(const GpuAssetCache&) = delete;

    void attach(RenderSurfaceRegistry& registry, graph::RenderBackend& backend) noexcept;
    GpuAssetAcquireResult acquire(
        const GpuAssetKey& key,
        SurfaceDesc desc,
        std::span<const float> rgba);
    /// Lookup-only residency probe. It never uploads or allocates; a hit
    /// refreshes the LRU position exactly like acquire().
    [[nodiscard]] GpuAssetAcquireResult find(const GpuAssetKey& key);
    void clear() noexcept;

    void set_budget_bytes(std::size_t budget_bytes) noexcept;
    [[nodiscard]] std::size_t budget_bytes() const noexcept { return m_budget_bytes; }
    [[nodiscard]] graph::RenderBackend* backend() const noexcept { return m_backend; }
    [[nodiscard]] GpuAssetCacheStats stats() const noexcept;

private:
    struct Entry {
        RenderSurfaceHandle handle{kInvalidRenderSurfaceHandle};
        std::size_t bytes{0};
        std::list<GpuAssetKey>::iterator lru_position;
    };

    /// Tracks a key whose surface is being created/uploaded or released
    /// outside the cache mutex.  Other threads acquiring the same key wait on
    /// `m_inflight_cv` until the entry disappears, so one logical surface per
    /// key is always guaranteed.
    struct InflightUpload {
        bool releasing{false};
        RenderSurfaceHandle handle{kInvalidRenderSurfaceHandle};
    };

    struct FailedRelease {
        RenderSurfaceHandle handle{kInvalidRenderSurfaceHandle};
        std::size_t bytes{0};
    };

    /// Releases `handle` through the backend.  Must be called WITHOUT
    /// `m_mutex` held.  Returns true when the device allocation is no longer
    /// owned by this cache (backend reported success, or the backend never
    /// supports native surface storage for this handle).
    [[nodiscard]] bool release_backend_surface(RenderSurfaceHandle handle) noexcept;

    /// Evicts one already-removed cache entry: releases the backend surface
    /// outside the lock, then re-locks to update residency accounting and to
    /// drop the logical handle from the registry.  `physical_already_gone`
    /// signals that is_native_surface_valid() already reported the surface
    /// dead, so the release result cannot be trusted to decide accounting.
    void release_and_account(
        RenderSurfaceHandle handle, std::size_t bytes, bool physical_already_gone,
        bool count_as_eviction = true);

    /// LRU eviction loop.  Must be called WITHOUT `m_mutex` held.
    void evict_to_budget();

    mutable std::mutex m_mutex;
    std::condition_variable m_inflight_cv;
    RenderSurfaceRegistry* m_registry{nullptr};
    graph::RenderBackend* m_backend{nullptr};
    std::size_t m_budget_bytes{0};
    std::size_t m_resident_bytes{0};
    bool m_clearing{false};
    std::unordered_map<GpuAssetKey, Entry, GpuAssetKeyHash> m_entries;
    std::list<GpuAssetKey> m_lru;
    std::unordered_map<GpuAssetKey, InflightUpload, GpuAssetKeyHash> m_inflight;
    // Backend release failures remain resident and are retried by clear().
    std::vector<FailedRelease> m_failed_releases;
    GpuAssetCacheStats m_stats{};
    /// Torn outside m_mutex (release_backend_surface runs unlocked); folded
    /// into stats() on read.
    std::atomic<std::uint64_t> m_unsupported_capability_releases{0};
};

} // namespace chronon3d::runtime
