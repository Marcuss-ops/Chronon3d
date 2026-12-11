// mask_node.cpp — MaskNode::execute().
//
// The mask itself is a CPU rasterizer contract (mask_utils.cpp). A masked
// *video* layer, however, arrives as a decoded device surface
// (`source_surface_coordinates`): downloading it just to multiply an alpha
// ramp is a full-frame readback on the native lane, and when that download
// failed the node used to return the unmasked surface silently — the exact
// failure that produced square corners on `clip_radius_px`.
//
// This translation unit therefore tries the native rounded-rect mask first
// (analytic polygon coverage + matte, both device passes, no host round trip)
// and keeps the CPU contract only for the mask shapes the backend cannot
// express. Whenever the CPU contract is needed but the surface cannot be read
// back, the node fails closed instead of emitting an unmasked frame.

#include <chronon3d/render_graph/nodes/mask_node.hpp>
#include "native_surface.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace chronon3d::graph {
namespace {

/// The rounded-rect the native mask kernel can apply: a rectangle, a rounded
/// rectangle or a circle, all expressed in source-surface pixel space.
struct NativeMaskShape {
    float center_x{0.0f};
    float center_y{0.0f};
    float half_width{0.0f};
    float half_height{0.0f};
    float radius{0.0f};
    float feather{0.0f};
};

[[nodiscard]] bool finite_positive(float value) noexcept {
    return std::isfinite(value) && value > 0.0f;
}

[[nodiscard]] bool resolve_native_mask_shape(const Mask& mask, i32 width,
                                             i32 height,
                                             NativeMaskShape& shape) noexcept {
    if (!mask.operations.empty() || !mask.path.empty()) return false;
    if (mask.field.has_value() || !mask.text_source.empty()) return false;
    if (mask.type != MaskType::Rect && mask.type != MaskType::RoundedRect) {
        return false;
    }
    const float half_w = mask.type == MaskType::Circle
        ? mask.radius : mask.size.x * 0.5f;
    const float half_h = mask.type == MaskType::Circle
        ? mask.radius : mask.size.y * 0.5f;
    const float expansion = std::isfinite(mask.expansion) ? mask.expansion : 0.0f;
    const float feather = std::isfinite(mask.feather) ? mask.feather : 0.0f;
    const float radius = mask.type == MaskType::Rect
        ? 0.0f : mask.radius + expansion;
    if (!finite_positive(half_w) || !finite_positive(half_h) ||
        !std::isfinite(radius) || !std::isfinite(feather)) {
        return false;
    }
    // The mask is authored in the layer's display box, while a native video
    // surface carries the coded resolution: the compositor resamples it to the
    // box. When the authored box is larger than the surface (a 1920-wide card
    // over a 1280-wide decode) the mask has to be expressed in surface pixels,
    // otherwise the rounded box overhangs the surface and no corner is cut. A
    // box smaller than the surface stays in surface pixels: that is a partial
    // mask, not a resample.
    const float surface_w = static_cast<float>(width);
    const float surface_h = static_cast<float>(height);
    const float scale_x = mask.size.x > surface_w + 2.0f
        ? surface_w / mask.size.x : 1.0f;
    const float scale_y = mask.size.y > surface_h + 2.0f
        ? surface_h / mask.size.y : 1.0f;
    const float scale = std::min(scale_x, scale_y);
    shape.center_x = surface_w * 0.5f + mask.pos.x * scale_x;
    shape.center_y = surface_h * 0.5f + mask.pos.y * scale_y;
    shape.half_width = (half_w + expansion) * scale_x;
    shape.half_height = (half_h + expansion) * scale_y;
    shape.radius = std::max(radius * scale, 0.0f);
    shape.feather = std::max(feather * scale, 0.0f);
    return finite_positive(shape.half_width) && finite_positive(shape.half_height);
}

struct NativeMaskAttempt {
    bool attempted{false};
    bool applied{false};
    std::string error;
};

/// Applies the mask on the device: a coverage surface is rasterized from the
/// rounded-rect outline and the matte kernel multiplies the decoded source by
/// it into `destination`. The source surface stays untouched and its handle is
/// never dropped, so downstream nodes keep sampling the same decoded pixels.
NativeMaskAttempt apply_native_mask(RenderGraphContext& ctx, const Mask& mask,
                                    bool source_surface_coordinates,
                                    Framebuffer& destination,
                                    const Framebuffer& source) {
    NativeMaskAttempt attempt{};
    if (!source_surface_coordinates) return attempt;
    if (!ctx.backend || !ctx.surface_registry ||
        !ctx.backend_stats_api()->supports_native_surfaces()) {
        return attempt;
    }
    const auto source_handle = source.surface_handle();
    if (source_handle == runtime::kInvalidRenderSurfaceHandle ||
        !ctx.backend_surface_api()->is_native_surface_valid(source_handle)) {
        return attempt;
    }
    NativeMaskShape shape{};
    if (!resolve_native_mask_shape(mask, source.width(), source.height(), shape)) {
        return attempt;
    }
    attempt.attempted = true;

    auto coverage = ctx.acquire_owned_fb(source.width(), source.height(), false);
    if (!coverage) {
        attempt.error = "coverage framebuffer allocation failed";
        return attempt;
    }
    if (!ensure_empty_native_surface(ctx, *coverage, /*exportable=*/false)) {
        attempt.error = "coverage surface allocation failed";
        return attempt;
    }
    if (!ensure_empty_native_surface(ctx, destination)) {
        release_native_surface(ctx, *coverage);
        attempt.error = "destination surface allocation failed";
        return attempt;
    }

    const auto applied = ctx.backend_surface_api()->mask_rounded_rect_surface(
        destination.surface_handle(), source_handle, coverage->surface_handle(),
        shape.center_x, shape.center_y, shape.half_width, shape.half_height,
        shape.radius, shape.feather, mask.inverted);
    release_native_surface(ctx, *coverage);
    if (!applied.ok()) {
        release_native_surface(ctx, destination);
        attempt.error = applied.error().message;
        return attempt;
    }
    destination.mark_gpu_authoritative();
    destination.set_opaque(false);
    attempt.applied = true;
    return attempt;
}

} // namespace

NodeExecResult MaskNode::execute(
    RenderGraphContext& ctx,
    std::span<const FramebufferRef> inputs,
    std::span<const std::optional<raster::BBox>>) {
    if (inputs.empty() || !inputs[0])
        return ctx.acquire_owned_fb(ctx.frame_input.width, ctx.frame_input.height);

    const FramebufferRef& input = inputs[0];
    auto result = ctx.acquire_owned_fb(*input);
    if (!result)
        return ctx.acquire_owned_fb(ctx.frame_input.width, ctx.frame_input.height);
    if (!m_mask.enabled()) {
        return result;
    }

    // ── Native lane ────────────────────────────────────────────────────
    // A decoded video surface is masked where it already lives. This is the
    // only path that produces rounded corners without a per-frame readback.
    const auto native = apply_native_mask(
        ctx, m_mask, m_source_surface_coordinates, *result, *input);
    if (native.applied) {
        if (auto* counters = ctx.node_exec.counters) {
            counters->mask_native_applied_frames.fetch_add(
                1, std::memory_order_relaxed);
        }
        // The success path used to log ONLY behind
        // CHRONON3D_NATIVE_SURFACE_PROMOTION_DIAG, which also forces a
        // per-frame readback to verify promotion. The consequence was that a
        // correct render and a dropped mask looked identical in production.
        // The success line is now always emitted once per process; the
        // per-frame line stays available (and stays expensive) behind the
        // diagnostic switch.
        if (native_surface_promotion_diag_enabled()) {
            spdlog::info(
                "[mask-native] frame={} {}x{} mask={} radius={:.3f} feather={:.3f} applied on device",
                static_cast<int>(ctx.frame_input.frame), input->width(),
                input->height(), static_cast<int>(m_mask.type),
                static_cast<double>(m_mask.radius),
                static_cast<double>(m_mask.feather));
        } else {
            static std::once_flag logged_once;
            std::call_once(logged_once, [&] {
                spdlog::info(
                    "[mask-native] applied on device: {}x{} mask={} "
                    "radius={:.3f} feather={:.3f} (first frame={})",
                    input->width(), input->height(),
                    static_cast<int>(m_mask.type),
                    static_cast<double>(m_mask.radius),
                    static_cast<double>(m_mask.feather),
                    static_cast<int>(ctx.frame_input.frame));
            });
        }
        return NodeExecResult{std::move(result)};
    }
    if (native.attempted) {
        if (auto* counters = ctx.node_exec.counters) {
            counters->mask_native_failed_frames.fetch_add(
                1, std::memory_order_relaxed);
        }
        // The attempt consumed a fresh destination surface and possibly
        // detached a shared handle, so re-acquire the source value before the
        // CPU contract runs on it.
        result = ctx.acquire_owned_fb(*input);
        if (!result)
            return ctx.acquire_owned_fb(ctx.frame_input.width, ctx.frame_input.height);
        if (ctx.policy.is_gpu_native_required()) {
            return NodeExecResult{NodeExecutionError{
                RenderBackendErrorCode::ExecutionFailure, std::string(name()),
                "native rounded mask failed: " + native.error}};
        }
        if (auto* counters = ctx.node_exec.counters) {
            counters->mask_cpu_fallback_frames.fetch_add(
                1, std::memory_order_relaxed);
        }
        // One line per process: this runs per frame, and a silent per-frame
        // warning is how the original drop stayed invisible in the logs.
        static bool warned_once = false;
        if (!warned_once) {
            warned_once = true;
            spdlog::warn(
                "[mask-native] falling back to the CPU mask contract: {}",
                native.error);
        }
    }

    // ── CPU contract ───────────────────────────────────────────────────
    // A video frame can carry a stale CPU shadow next to the decoded
    // native surface. The shadow is a half-resolution placeholder (and its
    // authority flag is not reliable), so a video mask must always read the
    // surface that owns the decoded pixels. Other layers keep the cheap CPU
    // path unless the surface is explicitly GPU-authoritative.
    const bool needs_native_download =
        result->surface_handle() != runtime::kInvalidRenderSurfaceHandle &&
        (m_source_surface_coordinates || !result->data() ||
         !result->is_cpu_authoritative());
    if (needs_native_download && ctx.backend) {
        bool downloaded = false;
        auto cpu_fb = ctx.acquire_owned_fb(result->width(), result->height(), false);
        if (cpu_fb && cpu_fb->data()) {
            const auto scratch = ctx.download_scratch(result->width(), result->height());
            const auto dl_res = ctx.backend->download_surface(result->surface_handle(), scratch);
            if (dl_res.ok()) {
                FramebufferCopyAuthority::copy_rows(
                    cpu_fb->pixels_row(0), cpu_fb->stride(),
                    reinterpret_cast<const Color*>(scratch.data()),
                    result->width(),
                    result->width(), result->height());
                cpu_fb->set_origin(result->origin_x(), result->origin_y());
                cpu_fb->set_opaque(result->is_opaque());
                result = std::move(cpu_fb);
                downloaded = true;
            }
        }
        if (!downloaded) {
            // Fail closed: returning the surface unmasked is how a requested
            // rounded clip silently became a square one.
            return NodeExecResult{NodeExecutionError{
                RenderBackendErrorCode::ExecutionFailure, std::string(name()),
                "video mask requires a pixel readback but the decoded native "
                "surface could not be downloaded"}};
        }
    }

    if (!result->data() || result->width() <= 0 || result->height() <= 0) {
        return result;
    }

    const bool has_text_source = !m_text_sources.empty();
    const auto cache_key = mask_alpha_cache_key(
        result->width(),
        result->height(),
        result->origin_x(),
        result->origin_y(),
        ctx.frame_input.width,
        ctx.frame_input.height,
        ctx.policy.modular_coordinates
    );
    if (has_text_source || !m_alpha_cache || m_alpha_cache_key != cache_key) {
        const TextMaskSampler sample_text = [&](std::string_view source, Vec2 pixel) {
            const auto found = std::find(m_text_sources.begin(), m_text_sources.end(), source);
            if (found == m_text_sources.end()) return 0.0f;
            const auto input_index = static_cast<std::size_t>(found - m_text_sources.begin()) + 1;
            if (input_index >= inputs.size() || !inputs[input_index]) return 0.0f;
            const auto& source_fb = *inputs[input_index];
            const Vec4 canvas = m_canvas_from_local * Vec4{pixel.x, pixel.y, 0.0f, 1.0f};
            if (std::abs(canvas.w) <= 1e-7f) return 0.0f;
            const i32 x = static_cast<i32>(std::floor(canvas.x / canvas.w)) - source_fb.origin_x();
            const i32 y = static_cast<i32>(std::floor(canvas.y / canvas.w)) - source_fb.origin_y();
            if (x < 0 || y < 0 || x >= source_fb.width() || y >= source_fb.height() || !source_fb.data())
                return 0.0f;
            return std::clamp(source_fb.pixels_row(y)[x].a, 0.0f, 1.0f);
        };
        m_alpha_cache = build_alpha_cache(
            result->width(),
            result->height(),
            result->origin_x(),
            result->origin_y(),
            ctx.frame_input.width,
            ctx.frame_input.height,
            ctx.policy.modular_coordinates,
            has_text_source ? &sample_text : nullptr
        );
        m_alpha_cache_key = cache_key;
    }

    if (!m_alpha_cache || !m_alpha_cache->data()) {
        return result;
    }

    const int W = std::min(result->width(), m_alpha_cache->width());
    const int H = std::min(result->height(), m_alpha_cache->height());
    if (W <= 0 || H <= 0) {
        return result;
    }

    for (i32 y = 0; y < H; ++y) {
        Color* dst_row = result->pixels_row(y);
        const Color* mask_row = m_alpha_cache->pixels_row(y);
        if (!dst_row || !mask_row) continue;
        for (i32 x = 0; x < W; ++x) {
            const f32 m = mask_row[x].a;
            dst_row[x].r *= m;
            dst_row[x].g *= m;
            dst_row[x].b *= m;
            dst_row[x].a *= m;
        }
    }

    result->set_opaque(false);
    // The masked pixels are now the authority. Drop the input's native
    // surface handle so the compositor uploads the masked CPU result
    // instead of sampling the unmasked decoded surface.
    result->clear_surface_handle();
    result->mark_cpu_authoritative();

    return result;
}

} // namespace chronon3d::graph
