#pragma once

#include <chronon3d/render_graph/render_backend_types.hpp>
#include <chronon3d/render_graph/render_backend_surface_types.hpp>

#include <chronon3d/compositor/blend_mode.hpp>
#include <chronon3d/effects/effect_params.hpp>
#include <chronon3d/compositor/composite_operator.hpp>
#include <chronon3d/math/raster_utils.hpp>
#include <chronon3d/math/glm_types.hpp>
#include <chronon3d/runtime/gpu_command_plan.hpp>
#include <chronon3d/runtime/render_surface.hpp>

#include <cstdint>
#include <optional>
#include <span>

namespace chronon3d::graph {

/// One region upload for `upload_surface_regions`. The source span must stay
/// valid for the duration of the call; a batching backend copies it into its
/// staging storage before returning.
struct SurfaceRegionUpload {
    std::int32_t x{0};
    std::int32_t y{0};
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::span<const float> rgba{};
};

/// Native surface allocation, transfer, compositing, and effect operations.
class RenderBackendSurfaceApi {
public:
    virtual ~RenderBackendSurfaceApi() = default;

    virtual RenderOpResult create_video_encode_surface(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc);
    virtual RenderOpResult copy_surface_to_video_encode(
        runtime::RenderSurfaceHandle source, runtime::RenderSurfaceHandle destination);
    virtual RenderOpResult create_surface(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc);
    virtual RenderOpResult release_surface(runtime::RenderSurfaceHandle handle);
    [[nodiscard]] virtual bool is_native_surface_valid(
        runtime::RenderSurfaceHandle handle) const noexcept;
    virtual RenderOpResult upload_surface(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc,
        std::span<const float> rgba);
    virtual RenderOpResult upload_surface_region(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc,
        std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height,
        std::span<const float> rgba);
    virtual RenderOpResult upload_surface_async(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc,
        std::span<const float> rgba, runtime::UploadTicket& ticket);

    struct UploadRows { std::span<const Color> first_row{}; std::size_t stride{0}; };
    virtual RenderOpResult upload_surface_rows_async(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc,
        const raster::BBox& clip, const UploadRows& rows, runtime::UploadTicket& ticket);
    virtual RenderOpResult wait_upload(const runtime::UploadTicket& ticket);
    virtual RenderOpResult download_surface(
        runtime::RenderSurfaceHandle handle, std::span<float> rgba);
    virtual RenderOpResult composite_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        BlendMode mode = BlendMode::Normal,
        CompositeOperator op = CompositeOperator::SourceOver,
        const std::optional<raster::BBox>& clip = std::nullopt,
        bool gel_transmission = false);
    virtual RenderOpResult composite_surface_weighted(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float opacity, const std::optional<raster::BBox>& clip = std::nullopt);
    virtual RenderOpResult accumulate_surface_weighted(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float weight);
    virtual RenderOpResult copy_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const std::optional<raster::BBox>& clip = std::nullopt);
    // Copies used to preserve an internal framebuffer value do not represent
    // a compiled graph pass and must not consume a CommandPlan transition.
    virtual RenderOpResult copy_surface_auxiliary(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const std::optional<raster::BBox>& clip = std::nullopt);
    virtual RenderOpResult fill_rect_surface(
        runtime::RenderSurfaceHandle destination, std::int32_t x0, std::int32_t y0,
        std::int32_t x1, std::int32_t y1, const Color& color);
    virtual RenderOpResult initialize_transparent_surface(runtime::RenderSurfaceHandle destination);
    virtual RenderOpResult transform_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        int offset_x, int offset_y, float opacity);
    virtual RenderOpResult transform_surface_affine(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const runtime::SurfaceAffineTransform& transform);
    virtual RenderOpResult blur_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float radius, bool horizontal, bool box_kernel = false);
    virtual RenderOpResult blur_surface_roi(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float radius, bool horizontal, bool box_kernel,
        int roi_x0, int roi_y0, int roi_x1, int roi_y1) {
        (void)roi_x0; (void)roi_y0; (void)roi_x1; (void)roi_y1;
        return blur_surface(destination, source, radius, horizontal, box_kernel);
    }
    virtual RenderOpResult dof_depth_stamp_surface(
        runtime::RenderSurfaceHandle depth, runtime::RenderSurfaceHandle layer,
        float depth_z, float radius, int clip_x0, int clip_y0, int clip_x1, int clip_y1,
        int origin_x, int origin_y, bool reset,
        bool include_transparent = false);
    virtual RenderOpResult dof_blur_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle depth, bool vertical, int roi_x0, int roi_y0,
        int roi_x1, int roi_y1, float max_radius, bool normalize_opaque);
    virtual RenderOpResult dof_blur_disk_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle depth, int roi_x0, int roi_y0,
        int roi_x1, int roi_y1, float max_radius, bool normalize_opaque,
        float highlight_gain, int iris_blades = 0);
    virtual RenderOpResult directional_blur_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float dir_x, float dir_y, float length, int tap_count);
    virtual RenderOpResult radial_blur_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float center_x_px, float center_y_px, float amount, int tap_count);
    virtual RenderOpResult camera_ring_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const CameraRingParams& params);
    virtual RenderOpResult sdf_bevel_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_a, runtime::RenderSurfaceHandle scratch_b,
        runtime::RenderSurfaceHandle scratch_c, const SdfBevelParams& params,
        float time_seconds);
    virtual RenderOpResult warp_bulk_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle aux, const WarpBulkParams& params);
    virtual RenderOpResult generate_bulk_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const GenerateBulkParams& params);
    virtual RenderOpResult lut_bulk_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle aux, const LutBulkParams& params);
    virtual RenderOpResult sharpen_combine_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle blurred, float amount, float threshold);
    virtual RenderOpResult glow_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_horizontal,
        runtime::RenderSurfaceHandle scratch_vertical, float radius, float intensity,
        const Color& tint);
    virtual RenderOpResult glow_advanced_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_horizontal,
        runtime::RenderSurfaceHandle scratch_vertical,
        const GlowAdvancedParams& params);
    virtual RenderOpResult halation_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_horizontal,
        runtime::RenderSurfaceHandle scratch_vertical,
        const HalationParams& params);
    virtual RenderOpResult inner_glow_composite_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const Color& tint, float intensity);
    virtual RenderOpResult bloom_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_horizontal,
        runtime::RenderSurfaceHandle scratch_vertical, float threshold, float radius,
        float intensity);
    /// Native multi-resolution bloom: `mips` must contain a half-resolution
    /// chain (one surface at 1/2, 1/4, ... of the full frame). The backend
    /// downsamples with a 13-tap HDR prefilter, upsamples with a 9-tap tent
    /// filter, then composites the full-resolution result additively.
    virtual RenderOpResult bloom_pyramid_surfaces(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle scratch_full,
        std::span<const runtime::RenderSurfaceHandle> mips,
        float threshold, float radius, float intensity);
    virtual RenderOpResult yuv_overlay_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        runtime::PixelFormat format, const std::optional<raster::BBox>& dirty_region,
        runtime::YuvExecutionMode mode);
    virtual RenderOpResult color_adjust_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        float brightness, float contrast, const Color& tint, float tint_amount);
    virtual RenderOpResult color_transform_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const NativeColorTransform& transform);
    virtual RenderOpResult chromatic_transform_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const ChromaticAberrationParams& params);
    virtual RenderOpResult lighting_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle source,
        const Color& multiplier);
    /// Native per-pixel point/spot lighting. Each light is packed as four
    /// vec4 values: position/kind, direction/angle, color/radius,
    /// range/decay/penumbra/reserved.
    virtual RenderOpResult lighting_surface_points(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle source,
        const Color& scene_multiplier,
        std::span<const float> packed_lights,
        std::uint32_t light_count,
        Vec3 normal,
        float layer_z,
        int origin_x,
        int origin_y,
        float diffuse,
        const Vec4& relight_params = Vec4{0.0f},
        const Vec4& relight_specular = Vec4{0.0f},
        runtime::RenderSurfaceHandle light_wrap = runtime::kInvalidRenderSurfaceHandle,
        const Vec4& light_wrap_params = Vec4{0.0f},
        const Vec4& light_wrap_raster = Vec4{0.0f});
    /// Per-pixel cross-layer occlusion tag for device-local surfaces.
    /// `layer_depth` and `frame_depth` share one encoding: r = positive
    /// camera depth, g > 0 = covered. Writes `mask` (a = 1 visible, 0
    /// occluded) and, when `merge`, folds this layer's depth into
    /// `frame_depth` so later layers compare against the nearest surface.
    virtual RenderOpResult occlusion_tag_surface(
        runtime::RenderSurfaceHandle mask,
        runtime::RenderSurfaceHandle layer_depth,
        runtime::RenderSurfaceHandle frame_depth,
        bool merge);
    virtual RenderOpResult matte_surface(
        runtime::RenderSurfaceHandle destination, runtime::RenderSurfaceHandle target,
        runtime::RenderSurfaceHandle matte, bool luma, bool inverted,
        int matte_origin_x = 0, int matte_origin_y = 0);
    /// Native rounded-rectangle alpha mask.
    ///
    /// Writes `source` into `destination` with every pixel multiplied by the
    /// anti-aliased coverage of a rounded rectangle expressed in `source`
    /// surface pixel space: the box is centred on (`center_x`, `center_y`) with
    /// half extents (`half_width`, `half_height`) and corner `radius`, while
    /// `feather` is the coverage ramp width in pixels. `coverage` is caller-
    /// owned device scratch with the extent of `destination`; the backend
    /// overwrites it while building the mask alpha.
    ///
    /// This is the device counterpart of the CPU mask rasterizer. A video
    /// layer's rounded clip must never require a decoded-surface readback, so
    /// the mask is applied where the surface already lives. A backend that
    /// cannot express the mask returns UnsupportedCapability and the caller
    /// keeps the CPU contract (readback) instead of silently dropping it.
    virtual RenderOpResult mask_rounded_rect_surface(
        runtime::RenderSurfaceHandle destination,
        runtime::RenderSurfaceHandle source,
        runtime::RenderSurfaceHandle coverage,
        float center_x, float center_y,
        float half_width, float half_height,
        float radius, float feather, bool inverted = false);
    /// Uploads several disjoint regions of the same surface. The default
    /// implementation loops over upload_surface_region; a backend that can
    /// record multiple copies in one submission overrides it. Appended at the
    /// end of the interface so existing virtual slots keep their index.
    virtual RenderOpResult upload_surface_regions(
        runtime::RenderSurfaceHandle handle, const runtime::SurfaceDesc& desc,
        std::span<const SurfaceRegionUpload> regions);
};

} // namespace chronon3d::graph
