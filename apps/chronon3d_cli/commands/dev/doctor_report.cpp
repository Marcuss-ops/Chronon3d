// ═══════════════════════════════════════════════════════════════════════════
// doctor_report.cpp — the public façade of the `chronon doctor` report.
//
// TICKET-HOTSPOT-DECOMPOSITION A3: the engine now lives in its own translation
// unit (doctor_report_internal.cpp) instead of being textually included here.
// What remains is the pair of public status-name functions declared in
// doctor_report.hpp, delegating to the engine's single switch authority so the
// machine-readable ("pass") and human-readable ("PASS") vocabularies cannot
// drift apart.
// ═══════════════════════════════════════════════════════════════════════════

#include "doctor_report.hpp"
#include "doctor_report_internal.hpp"

#include <chronon3d/effects/effect_catalog_data.hpp>
#include <chronon3d/render_graph/effect_gpu_capability.hpp>
#include <chronon3d/simd/cpu_isa.hpp>

namespace chronon3d::cli {

const char* doctor_status_name(DoctorStatus status) noexcept {
    return doctor_detail::doctor_status_name_impl(status);
}

const char* doctor_status_label(DoctorStatus status) noexcept {
    return doctor_detail::doctor_status_label_impl(status);
}

// The ONE canonical capability declaration. `doctor --json` and the daemon's
// IPC CAPABILITIES reply both print this object verbatim, so the CLI snapshot
// and the daemon runtime can never disagree about what this binary was built
// with or which effects its backend supports.
nlohmann::json doctor_report_json(const DoctorReport& report) {
    nlohmann::json checks = nlohmann::json::array();
    std::string git_sha = "unknown";
    for (const auto& check : report.checks) {
        checks.push_back({
            {"id", check.id},
            {"status", doctor_status_name(check.status)},
            {"message", check.message},
        });
        if (check.id == "engine.git_sha") {
            git_sha = check.message;
        }
    }
    nlohmann::json caps = {
        {"vulkan",
#ifdef CHRONON3D_ENABLE_VULKAN
         true
#else
         false
#endif
        },
        {"cuda_interop",
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
         true
#else
         false
#endif
        },
        {"direct_yuv",
#if defined(CHRONON3D_ENABLE_CUDA_INTEROP) && defined(CHRONON3D_ENABLE_VULKAN)
         true
#else
         false
#endif
        },
        {"native_ffmpeg",
#ifdef CHRONON3D_ENABLE_NATIVE_FFMPEG
         true
#else
         false
#endif
        },
        {"nvdec",
#ifdef CHRONON3D_ENABLE_NATIVE_FFMPEG
         true
#else
         false
#endif
        },
        {"nvenc", true},
        {"ipc",
#ifdef CHRONON3D_ENABLE_IPC
         true
#else
         false
#endif
        },
        {"build_sha", git_sha},
#ifdef NDEBUG
        {"build_type", "Release"}
#else
        {"build_type", "Debug"}
#endif
    };
    nlohmann::json gpu_effects = nlohmann::json::array();
    for (const auto& capability : graph::kGpuEffectCapabilityRows) {
        const auto& effect = effects::catalog_entry(capability.effect);
        const bool has_native_route = capability.route ==
            graph::GpuEffectRoute::NativeZeroReadback;
        const bool backend_enabled = caps.at("vulkan").get<bool>();
        gpu_effects.push_back({
            {"id", effect.id},
            {"route", has_native_route ? "native_zero_readback" : "unsupported"},
            {"backend_enabled", backend_enabled},
            {"supported", backend_enabled && has_native_route},
            {"diagnostic", capability.diagnostic},
        });
    }
    caps["gpu_effects"] = std::move(gpu_effects);
    const auto cpu = simd::detect_cpu_capabilities();
    const nlohmann::json features = {
        {"blend2d", CHRONON3D_DOCTOR_HAS_BLEND2D != 0},
        {"text", CHRONON3D_DOCTOR_HAS_TEXT != 0},
        {"svg", CHRONON3D_DOCTOR_HAS_SVG != 0},
        {"mesh", CHRONON3D_DOCTOR_HAS_MESH != 0},
        {"ocio", CHRONON3D_DOCTOR_HAS_OCIO != 0},
        {"exr", CHRONON3D_DOCTOR_HAS_EXR != 0},
        {"video", CHRONON3D_DOCTOR_HAS_VIDEO != 0},
        {"vulkan", CHRONON3D_DOCTOR_HAS_VULKAN != 0},
        {"native_ffmpeg", CHRONON3D_DOCTOR_HAS_NATIVE_FFMPEG != 0},
        {"fribidi", CHRONON3D_DOCTOR_HAS_FRIBIDI != 0},
    };
    const nlohmann::json cpu_isa = {
        {"highest", simd::cpu_isa_name(cpu.highest_isa)},
        {"sse42", cpu.has_sse42},
        {"avx2", cpu.has_avx2},
        {"avx512", cpu.has_avx512},
        {"neon", cpu.has_neon},
    };
    return nlohmann::json{
        {"ready", report.ready},
        {"capabilities", std::move(caps)},
        {"features", features},
        {"backend_default_preference", "auto"},
        {"cpu_isa", cpu_isa},
        {"checks", std::move(checks)}};
}

} // namespace chronon3d::cli
