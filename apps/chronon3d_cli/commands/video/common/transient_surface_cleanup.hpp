#pragma once

// Shared end-of-job cleanup for FrameTransient surface-registry entries.
// The native-encoder export path returns to the daemon without the legacy
// finalize_render_job() cleanup; both paths must release the registry entries
// or the warm daemon leaks ~9 handles per frame for its whole lifetime.

#include <chronon3d/runtime/render_surface.hpp>

#include <cstddef>

namespace chronon3d::cli {

/// Release every FrameTransient entry in the registry. Returns the number of
/// entries whose release() failed (0 on a healthy teardown).
inline std::size_t release_frame_transient_registry_entries(
    runtime::RenderSurfaceRegistry& registry) {
    std::size_t failures = 0;
    for (const auto handle :
         registry.handles_with_lifetime(runtime::LifetimeClass::FrameTransient)) {
        if (!registry.release(handle)) ++failures;
    }
    return failures;
}

} // namespace chronon3d::cli
