// Regression test for the warm-daemon surface-registry leak (ticket 01):
// every FrameTransient entry created during a job must be released at job
// teardown, while JobPersistent entries survive.

#include <doctest/doctest.h>

#include <chronon3d/runtime/render_surface.hpp>

#include <apps/chronon3d_cli/commands/video/common/transient_surface_cleanup.hpp>

using chronon3d::runtime::LifetimeClass;
using chronon3d::runtime::PixelFormat;
using chronon3d::runtime::RenderSurfaceRegistry;
using chronon3d::runtime::ResourceUsage;
using chronon3d::runtime::SurfaceDesc;

TEST_CASE("surface registry: teardown releases FrameTransient entries only") {
    RenderSurfaceRegistry registry;
    const auto persistent = registry.create(SurfaceDesc::make(
        64, 64, PixelFormat::Rgba32Float, ResourceUsage::Storage,
        LifetimeClass::JobPersistent));
    const auto transient = registry.create(SurfaceDesc::make(
        64, 64, PixelFormat::Rgba32Float, ResourceUsage::Storage,
        LifetimeClass::FrameTransient));
    REQUIRE(persistent != 0);
    REQUIRE(transient != 0);

    const auto failures =
        chronon3d::cli::release_frame_transient_registry_entries(registry);
    CHECK(failures == 0);
    CHECK(registry.size() == 1);
    CHECK(registry.lookup(persistent).has_value());
    CHECK_FALSE(registry.lookup(transient).has_value());
}

TEST_CASE("surface registry: 50 frames of scratch surfaces leave zero delta") {
    RenderSurfaceRegistry registry;
    const auto baseline = registry.size();

    for (int frame = 0; frame < 50; ++frame) {
        // Same shape as the DropShadow/Mask/TextRun scratch pattern: a few
        // transient handles per frame, released by node cleanup plus the
        // end-of-job registry sweep.
        for (int i = 0; i < 9; ++i) {
            const auto handle = registry.create(SurfaceDesc::make(
                320, 180, PixelFormat::Rgba32Float, ResourceUsage::Storage,
                LifetimeClass::FrameTransient));
            REQUIRE(handle != 0);
        }
        REQUIRE(registry.size() == baseline + 9);
        REQUIRE(chronon3d::cli::release_frame_transient_registry_entries(
                    registry) == 0);
        REQUIRE(registry.size() == baseline);
    }
}
