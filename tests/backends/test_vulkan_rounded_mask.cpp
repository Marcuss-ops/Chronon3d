// Rounded-rectangle native mask regression.
//
// `clip.render` with `source_frame.clip_radius_px > 0` lowers to a video layer
// carrying a MaskType::RoundedRect mask. On the native GPU lane the clip is a
// decoded surface, so the mask must be applied on the device: downloading the
// frame to multiply an alpha ramp is what silently produced square corners.
//
// This suite pins the device contract: the four corners of the box must lose
// their alpha while the centre keeps both colour and coverage, and the mask
// itself must not perform a host readback.

#include <doctest/doctest.h>

#ifdef CHRONON3D_ENABLE_VULKAN

#include <chronon3d/backends/vulkan/vulkan_backend.hpp>
#include <chronon3d/runtime/render_surface.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace {

constexpr int kExtent = 64;

struct RoundedMaskFixture {
    std::unique_ptr<chronon3d::backends::vulkan::VulkanBackend> backend;
    chronon3d::runtime::RenderSurfaceHandle source{0xC3D201u};
    chronon3d::runtime::RenderSurfaceHandle destination{0xC3D202u};
    chronon3d::runtime::RenderSurfaceHandle coverage{0xC3D203u};

    static chronon3d::runtime::SurfaceDesc desc() {
        return chronon3d::runtime::SurfaceDesc::make(
            kExtent, kExtent, chronon3d::runtime::PixelFormat::Rgba32Float,
            chronon3d::runtime::ResourceUsage::Generic,
            chronon3d::runtime::LifetimeClass::FrameTransient,
            chronon3d::runtime::ColorMetadata{});
    }

    RoundedMaskFixture() {
        auto base = chronon3d::backends::vulkan::make_vulkan_backend(0);
        backend.reset(dynamic_cast<chronon3d::backends::vulkan::VulkanBackend*>(
            base.release()));
        if (!backend) return;
        const auto surface_desc = desc();
        for (auto* handle : {&source, &destination, &coverage}) {
            if (!backend->create_surface(*handle, surface_desc).ok()) {
                backend.reset();
                return;
            }
        }
    }

    ~RoundedMaskFixture() {
        if (!backend) return;
        for (auto handle : {source, destination, coverage}) {
            backend->release_surface(handle);
        }
    }
};

std::vector<float> download(const RoundedMaskFixture& fixture,
                            chronon3d::runtime::RenderSurfaceHandle handle) {
    std::vector<float> rgba(
        static_cast<std::size_t>(kExtent) * kExtent * 4, 0.0f);
    REQUIRE(fixture.backend->download_surface(handle, rgba).ok());
    return rgba;
}

chronon3d::Color pixel_at(const std::vector<float>& rgba, int x, int y) {
    const auto offset = (static_cast<std::size_t>(y) * kExtent +
                         static_cast<std::size_t>(x)) * 4;
    return chronon3d::Color{rgba[offset], rgba[offset + 1],
                            rgba[offset + 2], rgba[offset + 3]};
}

} // namespace

TEST_SUITE("VulkanRoundedMask") {

TEST_CASE("rounded mask cuts the corners and keeps the centre") {
    RoundedMaskFixture fixture;
    if (!fixture.backend) { WARN("No Vulkan device available"); return; }

    fixture.backend->begin_frame_batch();
    REQUIRE(fixture.backend->fill_rect_surface(
                fixture.source, 0, 0, kExtent, kExtent,
                chronon3d::Color{1.0f, 0.0f, 0.0f, 1.0f})
                .ok());

    const auto readbacks_before = fixture.backend->stats().readback_calls;
    const auto masked = fixture.backend->mask_rounded_rect_surface(
        fixture.destination, fixture.source, fixture.coverage,
        /*center_x=*/32.0f, /*center_y=*/32.0f,
        /*half_width=*/30.0f, /*half_height=*/30.0f,
        /*radius=*/12.0f, /*feather=*/1.0f, /*inverted=*/false);
    const auto readbacks_after_mask = fixture.backend->stats().readback_calls;
    fixture.backend->end_frame_batch();
    REQUIRE(masked.ok());

    // The mask is a device operation: it must not read the surface back.
    CHECK(readbacks_after_mask == readbacks_before);

    const auto rgba = download(fixture, fixture.destination);
    // box spans [2,62) on both axes with a 12 px corner radius.
    const auto corner = pixel_at(rgba, 3, 3);
    CHECK(corner.a < 0.05f);
    const auto exact_corner = pixel_at(rgba, 2, 2);
    CHECK(exact_corner.a < 0.05f);
    const auto opposite_corner = pixel_at(rgba, 60, 60);
    CHECK(opposite_corner.a < 0.05f);
    // ... while the straight edges and the centre keep full coverage.
    const auto centre = pixel_at(rgba, 32, 32);
    CHECK(centre.a == doctest::Approx(1.0f));
    CHECK(centre.r == doctest::Approx(1.0f));
    const auto top_edge = pixel_at(rgba, 32, 3);
    CHECK(top_edge.a == doctest::Approx(1.0f));
    const auto left_edge = pixel_at(rgba, 3, 32);
    CHECK(left_edge.a == doctest::Approx(1.0f));
    // Outside the box everything is transparent, so the plate behind the clip
    // shows through instead of a square video corner.
    const auto outside = pixel_at(rgba, 0, 0);
    CHECK(outside.a < 0.05f);
    const auto outside_right = pixel_at(rgba, 63, 32);
    CHECK(outside_right.a < 0.05f);
}

TEST_CASE("inverted rounded mask keeps the corners and drops the centre") {
    RoundedMaskFixture fixture;
    if (!fixture.backend) { WARN("No Vulkan device available"); return; }

    fixture.backend->begin_frame_batch();
    REQUIRE(fixture.backend->fill_rect_surface(
                fixture.source, 0, 0, kExtent, kExtent,
                chronon3d::Color{0.0f, 1.0f, 0.0f, 1.0f})
                .ok());
    REQUIRE(fixture.backend->mask_rounded_rect_surface(
                fixture.destination, fixture.source, fixture.coverage,
                32.0f, 32.0f, 30.0f, 30.0f, 12.0f, 1.0f, true)
                .ok());
    fixture.backend->end_frame_batch();

    const auto rgba = download(fixture, fixture.destination);
    CHECK(pixel_at(rgba, 32, 32).a < 0.05f);
    CHECK(pixel_at(rgba, 1, 1).a == doctest::Approx(1.0f));
}

} // namespace

#endif // CHRONON3D_ENABLE_VULKAN
