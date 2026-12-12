// ═══════════════════════════════════════════════════════════════════════════
// source_node_native_image.cpp — native (GPU) image fast path for SourceNode.
//
// Split out of source_node.cpp: strict native ImageShape promotion.  Decode
// remains owned by ImageCache; only the immutable decoded pixels are promoted
// once into GpuAssetCache.  Crop, rounded corners, masks and projective
// transforms intentionally stay on the reference path until equivalent
// native kernels exist.
// ═══════════════════════════════════════════════════════════════════════════

#include "source_node_native.hpp"

#include <chronon3d/assets/asset_registry.hpp>
#include <chronon3d/cache/node_cache_identity_builder.hpp>
#include <chronon3d/render_graph/nodes/detail/bbox_projection.hpp>
#include <chronon3d/render_graph/nodes/detail/projection_helpers.hpp>
#include "detail/native_promotion.hpp"
#include "../builder/evaluated_layer_placement.hpp"
#include "detail/preflight_bbox.hpp"
#include "native_surface.hpp"
#include "detail/producer_surface_bounds.hpp"
#include <chronon3d/render_graph/render_backend.hpp>
#include <chronon3d/math/camera_2_5d_projection.hpp>
#include <chronon3d/core/profiling/profiling.hpp>
#include <chronon3d/backends/assets/image_cache.hpp>
#include <chronon3d/backends/assets/rounded_rect_coverage.hpp>
#include <chronon3d/runtime/gpu_asset_cache.hpp>
#include <chronon3d/runtime/render_runtime.hpp>
#include <chronon3d/assets/prepared_asset_manifest.hpp>
#include <chronon3d/media/media_placement.hpp>
#include <spdlog/spdlog.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>
#include <type_traits>
#include <vector>

namespace chronon3d::graph {

namespace {

/// Serial rounded-corner coverage over a cropped source buffer. This mirrors
/// apply_rounded_coverage() in backends/assets/image_renderer_support_detail
/// pixel-for-pixel (same clamp(r + 0.5 - dist) coverage from the rounded-rect
/// distance field) so the GPU pre-rounded crop composites identically to the
/// software reference, which rounds the crop before the transformed composite.
/// Serial: rounding runs once per distinct (crop, radius) and the result is
/// content-cached in GpuAssetCache.
void apply_rounded_coverage_serial(Color* pixels, int w, int h, float radius) {
    if (!pixels || w <= 0 || h <= 0 || radius <= 0.0f) return;
    for (int y = 0; y < h; ++y) {
        Color* row = pixels + static_cast<std::size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const float coverage = ::chronon3d::detail::rounded_rect_coverage(
                static_cast<float>(x) + 0.5f,
                static_cast<float>(y) + 0.5f,
                static_cast<float>(w),
                static_cast<float>(h),
                radius);
            if (coverage <= 0.0f) {
                row[x] = Color::transparent();
            } else if (coverage < 1.0f) {
                row[x].r *= coverage;
                row[x].g *= coverage;
                row[x].b *= coverage;
                row[x].a *= coverage;
            }
        }
    }
}

// Projected image layers share the camera-space mesh/depth path with native
// inline meshes. The affine image kernel below is intentionally limited to
// camera-independent 2D; using it for a projected layer discards its camera
// depth and was rejected by strict-native Vulkan. Represent the placed image
// rectangle as a textured quad and keep the same resolved world transform,
// camera, clipping and per-pixel depth authority as other planes/meshes.
[[nodiscard]] bool try_native_projected_image(
    RenderGraphContext& ctx, Framebuffer& fb,
    const RenderNode& node, const RenderState& state) {
    if (!state.projection.ready || !native_promotion::is_projected(state) ||
        !ctx.image_cache || !ctx.gpu_asset_cache || !ctx.backend ||
        !ctx.surface_registry) return false;

    const auto& image = node.shape.image();
    // Rounded-corner coverage has no equivalent in the mesh raster path yet.
    if (image.path.empty() || image.radius > 0.0f ||
        !(image.size.x > 0.0f) || !(image.size.y > 0.0f)) return false;

    auto cached = ctx.image_cache->find(image.path, image.decode_options);
    if (!cached && image.embedded_payload) {
        cached = ctx.image_cache->get_or_load_embedded(
            image.path, *image.embedded_payload, image.decode_options);
    }
    if (!cached) cached = ctx.image_cache->get_or_load(image.path, image.decode_options);
    if (!cached || !cached->valid() || !cached->fb_img || cached->gpu_rgba_span().empty())
        return false;

    const Vec2 original_size{static_cast<float>(cached->fb_img->width()),
                             static_cast<float>(cached->fb_img->height())};
    Vec2 crop_origin{0.0f, 0.0f};
    Vec2 crop_size = original_size;
    if (image.crop.enabled) {
        crop_origin = image.crop.origin * original_size;
        crop_size = image.crop.size * original_size;
    }
    const auto placement = compute_media_placement(
        crop_size, image.size, image.fit, image.focal_point);
    if (!(placement.src_rect.size.x > 0.0f) ||
        !(placement.src_rect.size.y > 0.0f) ||
        !(placement.dst_rect.size.x > 0.0f) ||
        !(placement.dst_rect.size.y > 0.0f)) return false;

    const Vec2 source_origin = crop_origin + placement.src_rect.origin;
    const Vec2 source_end = source_origin + placement.src_rect.size;
    float u0 = source_origin.x / original_size.x;
    float u1 = source_end.x / original_size.x;
    if (image.crop.flip_x) std::swap(u0, u1);
    const float v0 = source_origin.y / original_size.y;
    const float v1 = source_end.y / original_size.y;
    const float x0 = placement.dst_rect.origin.x;
    const float y0 = placement.dst_rect.origin.y;
    const float x1 = x0 + placement.dst_rect.size.x;
    const float y1 = y0 + placement.dst_rect.size.y;

    auto quad = std::make_shared<Mesh>("projected-image-quad");
    const Vec3 normal{0.0f, 0.0f, 1.0f};
    quad->add_vertex(Vertex{{x0, y0, 0.0f}, normal, {u0, v0}});
    quad->add_vertex(Vertex{{x1, y0, 0.0f}, normal, {u1, v0}});
    quad->add_vertex(Vertex{{x1, y1, 0.0f}, normal, {u1, v1}});
    quad->add_vertex(Vertex{{x0, y1, 0.0f}, normal, {u0, v1}});
    quad->add_index(0); quad->add_index(1); quad->add_index(2);
    quad->add_index(0); quad->add_index(2); quad->add_index(3);

    RenderNode projected_node(node);
    projected_node.shape.set_type(ShapeType::Mesh);
    projected_node.shape.mesh_shape().inline_mesh = std::move(quad);
    projected_node.inline_mesh_texture_asset = image.path;
    projected_node.color = image.tint;
    projected_node.color.a *= image.opacity;
    return detail::try_native_inline_mesh(ctx, fb, projected_node, state);
}

[[nodiscard]] bool try_native_image_impl(
    RenderGraphContext& ctx, Framebuffer& fb,
    const RenderNode& node, const RenderState& state) {
    const auto& image = node.shape.image();
    if (native_promotion::is_projected(state))
        return try_native_projected_image(ctx, fb, node, state);
    // Native image promotion has no per-image tint path. Preserve the
    // software oracle for color-ramped particle sprites and other tinted images.
    if (image.tint.r != 1.0f || image.tint.g != 1.0f ||
        image.tint.b != 1.0f || image.tint.a != 1.0f) return false;
    if (native_surface_promotion_diag_enabled()) {
        spdlog::info("[native_image_diag] path='{}' matrix3=[{:.1f},{:.1f},{:.1f},{:.1f}] anchor=[{:.1f},{:.1f}] op={:.2f} state_op={:.2f} tint=[{:.2f},{:.2f},{:.2f},{:.2f}] flip_x={} projected={} active_mask={}",
                     image.path, state.matrix[3][0], state.matrix[3][1], state.matrix[0][0], state.matrix[1][1],
                     node.world_transform.anchor.x, node.world_transform.anchor.y,
                     image.opacity, state.opacity,
                     image.tint.r, image.tint.g, image.tint.b, image.tint.a,
                     image.crop.flip_x, native_promotion::is_projected(state),
                     native_promotion::has_active_mask(state));
    }
    if (!ctx.image_cache || !ctx.gpu_asset_cache ||
        !ctx.backend || !ctx.surface_registry ||
        image.path.empty() ||
        native_promotion::has_active_mask(state) ||
        native_promotion::is_projected(state)) {
        if (native_surface_promotion_diag_enabled()) {
        spdlog::info("[native_image_diag] rejected before cache: runtime={} image_cache={} gpu_cache={} backend={} surfaces={} path={} flip_x={} projected={} tint_identity={} radius={:.1f} mask={} affine={}",
                     static_cast<const void*>(ctx.runtime),
                     ctx.image_cache != nullptr, ctx.gpu_asset_cache != nullptr,
                         ctx.backend != nullptr, ctx.surface_registry != nullptr,
                         !image.path.empty(), image.crop.flip_x,
                         native_promotion::is_projected(state),
                         image.tint.r == 1.0f && image.tint.g == 1.0f &&
                             image.tint.b == 1.0f && image.tint.a == 1.0f,
                         image.radius,
                         native_promotion::has_active_mask(state),
                         native_promotion::is_axis_aligned_affine(state));
        }
        return false;
    }

    auto& image_cache = *ctx.image_cache;
    auto& gpu_asset_cache = *ctx.gpu_asset_cache;
    auto cached = image_cache.find(
        image.path, image.decode_options);
    if (!cached && image.embedded_payload) {
        cached = image_cache.get_or_load_embedded(
            image.path, *image.embedded_payload, image.decode_options);
    }
    if (!cached) {
        cached = image_cache.get_or_load(
            image.path, image.decode_options);
    }
    if (!cached || !cached->fb_img || !cached->valid() || cached->gpu_rgba_span().empty()) {
        if (native_surface_promotion_diag_enabled()) {
            spdlog::info("[native_image_diag] rejected cache: cached={} fb={} valid={} gpu_rgba={}",
                         cached != nullptr, cached && cached->fb_img != nullptr,
                         cached && cached->valid(), cached && !cached->gpu_rgba_span().empty());
        }
        return false;
    }

    const auto& source = *cached->fb_img;

    if (!ensure_empty_native_surface(ctx, fb)) {
        if (native_surface_promotion_diag_enabled()) {
            spdlog::info("[native_image_diag] rejected destination surface: fb={}x{} handle={}",
                         fb.width(), fb.height(), static_cast<std::uint64_t>(fb.surface_handle()));
        }
        return false;
    }
    const Vec2 original_source_size{
        static_cast<float>(source.width()), static_cast<float>(source.height())};
    Vec2 effective_source_size = original_source_size;
    Vec2 effective_source_origin{0.0f, 0.0f};
    if (image.crop.enabled) {
        effective_source_size = image.crop.size * original_source_size;
        effective_source_origin = image.crop.origin * original_source_size;
    }
    const auto placement = compute_media_placement(
        effective_source_size, image.size, image.fit, image.focal_point);
    Vec2 source_origin = effective_source_origin + placement.src_rect.origin;
    const Vec2 source_size = placement.src_rect.size;
    if (source_size.x <= 0.0f || source_size.y <= 0.0f ||
        placement.dst_rect.size.x <= 0.0f || placement.dst_rect.size.y <= 0.0f) {
        release_native_surface(ctx, fb);
        return false;
    }

    // Rounded corners (shape 7 unblock): the native affine kernel has no
    // coverage unit, so round the integer crop on the CPU exactly like the
    // software reference (same crop rect, same scaled radius, same coverage
    // math) and promote the rounded crop. The crop pixel (i,j) IS the
    // original pixel (src_x+i, src_y+j), so the canvas→source mapping is
    // rebased by the integer origin below; sampling positions are unchanged.
    // The rounded upload is content-addressed (pixels + size), so it shares
    // the GpuAssetCache residency contract — no second cache.
    runtime::RenderSurfaceHandle src_handle = runtime::kInvalidRenderSurfaceHandle;
    int round_src_x = 0;
    int round_src_y = 0;
    std::vector<float> rounded_rgba;
    if (image.radius > 0.0f) {
        const int img_w = source.width();
        const int img_h = source.height();
        int src_x = static_cast<int>(std::round(source_origin.x));
        int src_y = static_cast<int>(std::round(source_origin.y));
        int src_w = static_cast<int>(std::round(source_size.x));
        int src_h = static_cast<int>(std::round(source_size.y));
        src_x = std::clamp(src_x, 0, img_w);
        src_y = std::clamp(src_y, 0, img_h);
        src_w = std::clamp(src_w, 0, img_w - src_x);
        src_h = std::clamp(src_h, 0, img_h - src_y);
        if (src_w <= 0 || src_h <= 0) {
            release_native_surface(ctx, fb);
            return true;
        }
        const float scaled_radius =
            image.radius * (static_cast<float>(src_w) / placement.dst_rect.size.x);
        // The rounded upload is content-addressed. Derive its identity from the
        // SOURCE content digest plus the crop and radius parameters BEFORE
        // touching any pixels: the previous ordering re-cropped, re-rounded,
        // re-packed and SHA-256'd the whole float crop on every frame even when
        // the rounded surface was already resident.
        auto source_digest = cached->gpu_key.content_digest;
        if (std::all_of(source_digest.bytes.begin(), source_digest.bytes.end(),
                        [](std::byte value) { return value == std::byte{0}; })) {
            // Every ImageCache load sets the digest together with the RGBA
            // span; keep a correct (if slower) identity for a foreign entry
            // instead of collapsing all such images onto one cache key.
            const auto pixels = cached->gpu_rgba_span();
            source_digest = assets::sha256_string(std::string_view(
                reinterpret_cast<const char*>(pixels.data()), pixels.size_bytes()));
        }
        struct RoundedCropIdentity {
            decltype(cached->gpu_key.content_digest.bytes) digest;
            std::int32_t x{0};
            std::int32_t y{0};
            std::int32_t width{0};
            std::int32_t height{0};
            std::uint32_t radius_bits{0};
        };
        static_assert(std::is_trivially_copyable_v<RoundedCropIdentity>);
        const RoundedCropIdentity identity{
            source_digest.bytes, src_x, src_y, src_w, src_h,
            std::bit_cast<std::uint32_t>(scaled_radius)};
        const runtime::GpuAssetKey rounded_key{
            assets::sha256_string(std::string_view(
                reinterpret_cast<const char*>(&identity), sizeof(identity))),
            runtime::PixelFormat::Rgba32Float,
            static_cast<std::uint32_t>(src_w),
            static_cast<std::uint32_t>(src_h)};
        round_src_x = src_x;
        round_src_y = src_y;
        source_origin.x -= static_cast<float>(src_x);
        source_origin.y -= static_cast<float>(src_y);
        const auto resident = gpu_asset_cache.find(rounded_key);
        if (resident.ok()) {
            src_handle = resident.handle;
            if (ctx.policy.diagnostics_enabled) {
                spdlog::debug(
                    "[gpu-asset-cache] rounded image '{}' reused resident handle={}",
                    image.path, static_cast<std::uint64_t>(resident.handle));
            }
        } else {
            std::vector<Color> crop(static_cast<std::size_t>(src_w) * src_h);
            for (int y = 0; y < src_h; ++y) {
                const Color* src_row = source.pixels_row(src_y + y) + src_x;
                Color* dst_row = crop.data() + static_cast<std::size_t>(y) * src_w;
                std::memcpy(dst_row, src_row, static_cast<std::size_t>(src_w) * sizeof(Color));
            }
            apply_rounded_coverage_serial(crop.data(), src_w, src_h, scaled_radius);
            rounded_rgba.resize(static_cast<std::size_t>(src_w) * src_h * 4);
            for (int y = 0; y < src_h; ++y) {
                const Color* src_row = crop.data() + static_cast<std::size_t>(y) * src_w;
                float* dst_row =
                    rounded_rgba.data() + static_cast<std::size_t>(y) * src_w * 4;
                for (int x = 0; x < src_w; ++x) {
                    dst_row[x * 4 + 0] = src_row[x].r;
                    dst_row[x * 4 + 1] = src_row[x].g;
                    dst_row[x * 4 + 2] = src_row[x].b;
                    dst_row[x * 4 + 3] = src_row[x].a;
                }
            }
            const runtime::SurfaceDesc rounded_desc{
                rounded_key.width,
                rounded_key.height,
                rounded_key.format,
                runtime::ResourceUsage::Storage,
                runtime::LifetimeClass::JobPersistent,
                rounded_rgba.size() * sizeof(float)};
            const auto rounded_acquired =
                gpu_asset_cache.acquire(rounded_key, rounded_desc, rounded_rgba);
            if (!rounded_acquired.ok()) {
                if (native_surface_promotion_diag_enabled()) {
                    spdlog::info("[native_image_diag] rejected rounded GPU asset acquire: error='{}' bytes={} size={}x{}",
                                 rounded_acquired.error,
                                 rounded_desc.bytes, rounded_desc.width, rounded_desc.height);
                }
                release_native_surface(ctx, fb);
                return false;
            }
            src_handle = rounded_acquired.handle;
        }
    } else {
        const auto& key = cached->gpu_key;
        const runtime::SurfaceDesc desc{
            key.width,
            key.height,
            key.format,
            runtime::ResourceUsage::Storage,
            runtime::LifetimeClass::JobPersistent,
            cached->gpu_rgba_span().size_bytes()};
        const auto acquired = gpu_asset_cache.acquire(key, desc, cached->gpu_rgba_span());
        if (!acquired.ok()) {
            if (native_surface_promotion_diag_enabled()) {
                spdlog::info("[native_image_diag] rejected GPU asset acquire: handle={} error='{}' bytes={} size={}x{}",
                             static_cast<std::uint64_t>(acquired.handle), acquired.error,
                             desc.bytes, desc.width, desc.height);
            }
            return false;
        }
        if (ctx.policy.diagnostics_enabled && acquired.cache_hit) {
            spdlog::debug("[gpu-asset-cache] static image '{}' reused resident handle={}",
                          image.path, static_cast<std::uint64_t>(acquired.handle));
        }
        src_handle = acquired.handle;
    }

    // SourceNode's state matrix maps ImageShape local units. The media
    // placement maps the selected source rectangle into the authored image
    // box first. Invert the complete 2D affine basis so native image sampling
    // also handles in-plane rotations and shears without involving CPU pixels.
    const float a00 = state.matrix[0][0];
    const float a01 = state.matrix[1][0];
    const float a10 = state.matrix[0][1];
    const float a11 = state.matrix[1][1];
    const float determinant = a00 * a11 - a01 * a10;
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-6f) {
        release_native_surface(ctx, fb);
        return false;
    }
    const float inv00 = a11 / determinant;
    const float inv01 = -a01 / determinant;
    const float inv10 = -a10 / determinant;
    const float inv11 = a00 / determinant;
    // A horizontal flip reverses source x while keeping the destination box
    // fixed. Shift the source origin to its far edge before applying the
    // negative scale so the sampled interval remains the selected crop.
    const float source_per_local_x =
        (image.crop.flip_x ? -1.0f : 1.0f) * source_size.x / placement.dst_rect.size.x;
    const float source_per_local_y = source_size.y / placement.dst_rect.size.y;
    const float translate_x = state.matrix[3][0];
    const float translate_y = state.matrix[3][1];
    const float origin_x = placement.dst_rect.origin.x;
    const float origin_y = placement.dst_rect.origin.y;
    // Transform::to_mat4() is T(position)*R*S*T(-anchor), so the anchor is
    // already in the matrix. Do not subtract it a second time. For rounded
    // pre-crops, source_origin has been rebased by the crop's integer origin;
    // the destination geometry and inverse mapping therefore stay unchanged.
    const float source_base_x = source_origin.x +
        (image.crop.flip_x ? source_size.x : 0.0f);
    const float source_offset_x = source_base_x - source_per_local_x *
        (inv00 * translate_x + inv01 * translate_y + origin_x);
    const float source_offset_y = source_origin.y - source_per_local_y *
        (inv10 * translate_x + inv11 * translate_y + origin_y);
    runtime::SurfaceAffineTransform transform{};
    runtime::set_canvas_source_mapping(
        transform,
        source_per_local_x * inv00, source_per_local_x * inv01, source_offset_x,
        source_per_local_y * inv10, source_per_local_y * inv11, source_offset_y,
        runtime::RectF{source_origin.x, source_origin.y,
                       source_origin.x + source_size.x,
                       source_origin.y + source_size.y});

    // Compute a conservative device dispatch rectangle from all four corners
    // of the placed image. This is the rotated/sheared affine hull; clipping
    // remains in canvas coordinates and the sampler performs exact coverage.
    const auto placed_corner = [&](float x, float y) {
        return Vec2{translate_x + a00 * x + a01 * y,
                    translate_y + a10 * x + a11 * y};
    };
    const Vec2 c00 = placed_corner(origin_x, origin_y);
    const Vec2 c10 = placed_corner(origin_x + placement.dst_rect.size.x, origin_y);
    const Vec2 c01 = placed_corner(origin_x, origin_y + placement.dst_rect.size.y);
    const Vec2 c11 = placed_corner(origin_x + placement.dst_rect.size.x,
                                   origin_y + placement.dst_rect.size.y);
    const float dst_x0 = std::min({c00.x, c10.x, c01.x, c11.x});
    const float dst_y0 = std::min({c00.y, c10.y, c01.y, c11.y});
    const float dst_x1 = std::max({c00.x, c10.x, c01.x, c11.x});
    const float dst_y1 = std::max({c00.y, c10.y, c01.y, c11.y});
    const auto img_x0 = static_cast<std::int32_t>(std::floor(dst_x0));
    const auto img_y0 = static_cast<std::int32_t>(std::floor(dst_y0));
    const auto img_x1 = static_cast<std::int32_t>(std::ceil(dst_x1));
    const auto img_y1 = static_cast<std::int32_t>(std::ceil(dst_y1));
    transform.opacity = image.opacity * state.opacity;
    transform.bilinear = 1u;
    transform.destination_origin_x = fb.origin_x();
    transform.destination_origin_y = fb.origin_y();
    if (native_surface_promotion_diag_enabled()) {
        spdlog::info(
            "[native_image_bounds] dst=[{:.1f},{:.1f} -> {:.1f},{:.1f}] "
            "img=[{},{} -> {},{}] affine=[{:.3f},{:.3f};{:.3f},{:.3f}] "
            "translate=({:.1f},{:.1f})",
            dst_x0, dst_y0, dst_x1, dst_y1, img_x0, img_y0, img_x1, img_y1,
            a00, a01, a10, a11, translate_x, translate_y);
    }

    std::int32_t effective_clip_x0 = img_x0;
    std::int32_t effective_clip_y0 = img_y0;
    std::int32_t effective_clip_x1 = img_x1;
    std::int32_t effective_clip_y1 = img_y1;

    if (state.clip_rect) {
        effective_clip_x0 = std::max(effective_clip_x0, state.clip_rect->x0);
        effective_clip_y0 = std::max(effective_clip_y0, state.clip_rect->y0);
        effective_clip_x1 = std::min(effective_clip_x1, state.clip_rect->x1);
        effective_clip_y1 = std::min(effective_clip_y1, state.clip_rect->y1);
    }

    if (effective_clip_x1 <= effective_clip_x0 || effective_clip_y1 <= effective_clip_y0) {
        // ensure_empty_native_surface() above already created a cleared
        // transparent destination. Keep that valid surface for downstream
        // composites: returning success with an invalidated handle makes a
        // fully off-canvas image fail strict native execution.
        return true;
    }

    transform.clip_enabled = 1u;
    const runtime::SurfaceCoordinateMapper surface_mapper{
        fb.origin_x(), fb.origin_y()};
    const auto local_clip = surface_mapper.canvas_to_surface(runtime::RectF{
        static_cast<float>(effective_clip_x0),
        static_cast<float>(effective_clip_y0),
        static_cast<float>(effective_clip_x1),
        static_cast<float>(effective_clip_y1)});
    transform.clip_rect[0] = static_cast<std::int32_t>(local_clip.x0);
    transform.clip_rect[1] = static_cast<std::int32_t>(local_clip.y0);
    transform.clip_rect[2] = static_cast<std::int32_t>(local_clip.x1);
    transform.clip_rect[3] = static_cast<std::int32_t>(local_clip.y1);

    const auto result = ctx.backend_surface_api()->transform_surface_affine(
        fb.surface_handle(), src_handle, transform);
    if (!result.ok()) {
        release_native_surface(ctx, fb);
        return false;
    }
    return true;
}

} // namespace

bool detail::try_native_image(
    RenderGraphContext& ctx, Framebuffer& fb,
    const ::chronon3d::RenderNode& node, const RenderState& state) {
    return try_native_image_impl(ctx, fb, node, state);
}

} // namespace chronon3d::graph
