#pragma once

#include <chronon3d/runtime/device_scheduler.hpp>
#include <chronon3d/media/video/media_probe.hpp>
#include <chronon3d/media/video/video_device_runtime.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace chronon3d::media {

/// Typed classification of the first export failure. The diagnostic string is
/// still carried verbatim for the user, but the job boundary no longer has to
/// re-parse it to decide the error family.
enum class VideoExportFailureClass {
    None,
    Render,
    DeviceMemory,
    UnsupportedCapability,
};

[[nodiscard]] inline VideoExportFailureClass classify_export_failure(
    std::string_view message) noexcept {
    if (message.empty()) return VideoExportFailureClass::None;

    const auto has = [message](std::string_view needle) {
        return message.find(needle) != std::string_view::npos;
    };
    if (has("DeviceMemoryExhausted") ||
        has("VK_ERROR_OUT_OF_DEVICE_MEMORY") ||
        has("VK_ERROR_OUT_OF_HOST_MEMORY") ||
        has("VmaCreateImage failed") || has("vmaCreateImage failed") ||
        has("VkResult=-2")) {
        return VideoExportFailureClass::DeviceMemory;
    }
    if (has("UnsupportedCapability") || has("unsupported capability")) {
        return VideoExportFailureClass::UnsupportedCapability;
    }
    return VideoExportFailureClass::Render;
}

/// Opaque-to-media, process-persistent render resources owned by a CLI/daemon
/// execution authority. Concrete renderers may attach slot pools and scratch
/// arenas here without making the media runtime depend on renderer internals.
struct PersistentVideoRenderState {
    virtual ~PersistentVideoRenderState() = default;
};

/// Output facts already observed at the export boundary
/// (TICKET-OVERLAY-THROUGHPUT fix 2, dedup). The exporter's
/// `verify_output_contract` probe and SHA-256 are the ONE observation of the
/// freshly published artifact; the receipt builder reuses them via the render
/// receipt input's precomputed facts instead of probing and hashing the same
/// bytes a second time (~300 ms/item, spawn-dominated ffprobe + re-hash).
struct ObservedOutputFacts {
    /// Probe observation; empty when no probe ran (e.g. raw pre-encode lane).
    std::optional<video::MediaProbeInfo> probe;
    /// Hex digest of the published artifact; empty when not computed.
    std::string sha256;
    /// Caller-measured costs, carried so the receipt keeps honest timings.
    /// Absent when the caller did not measure them (timing lexicon: never a
    /// fabricated 0).
    std::optional<double> probe_ms;
    std::optional<double> sha256_ms;
};

/// Facts for one independently published output window in a P4 batch export.
struct ObservedSegmentOutputFacts {
    std::string output_path;
    std::int64_t start_frame{0};
    std::int64_t end_frame{0};
    std::optional<video::MediaProbeInfo> probe;
    std::string sha256;
    std::optional<double> probe_ms;
    std::optional<double> sha256_ms;
};

/// First structured failure from the export/render boundary. The video
/// exporter used to collapse every non-zero return code into EncoderFailed;
/// this record carries the node and message that actually failed so the job
/// boundary can report the cause verbatim.
struct VideoExportFailure {
    std::string stage;    // render | native | writer | exception | encoder
    std::string node;
    std::string message;
    int frame{-1};
    VideoExportFailureClass failure_class{VideoExportFailureClass::None};

    [[nodiscard]] bool empty() const noexcept {
        return stage.empty() && message.empty();
    }
};

/// Host-selected placement and persistent per-device video runtime.
/// Export setup consumes the reservation; it never performs a second reserve.
struct VideoJobExecutionContext {
    // Borrowed daemon-owned scheduler. The daemon reserves the device before
    // dispatch and the video exporter must use that same scheduler for its
    // encoder/runtime reservation; it must never rediscover a second device
    // authority inside the export path.
    runtime::DeviceScheduler* device_scheduler{nullptr};
    std::optional<runtime::DeviceReservation> reservation;
    std::shared_ptr<VideoRuntimeRegistry> video_runtimes;
    std::shared_ptr<PersistentVideoRenderState> persistent_render_state;
    runtime::DeviceId device_id{0};
    /// Live render progress for the daemon's GET_JOB_STATUS liveness probe.
    /// The render loop publishes frames_done after every rendered frame and
    /// fixes frames_total when it starts; a CLI one-shot leaves both at zero.
    /// RenderingGen treats zero as "not reported", so the counters are a
    /// liveness signal, never an invented frame position.
    std::atomic<std::int64_t> frames_done{0};
    std::atomic<std::int64_t> frames_total{0};
    /// Daemon abort sink. Invoked from the writer thread when the render
    /// frame queue stalls and the job is abandoned: the request handler may
    /// be blocked inside the native backend and unable to publish a terminal
    /// state, so the daemon must mark the attempt failed from here.
    std::function<void(std::string_view)> on_render_abort;
    /// True once the stall watchdog abandoned this attempt. A daemon must not
    /// retain the GPU state of an aborted render for the next job.
    std::atomic<bool> render_aborted{false};
    /// CPU image-cache population performed before daemon execution admission.
    /// The exporter folds it into prepare timings so overlapped work remains
    /// visible in per-job receipts and sidecars.
    std::optional<double> prelock_image_decode_ms;
    std::uint32_t physical_device_index{0};
    std::int32_t cuda_device_ordinal{-1};
    /// Wall anchor of the render request inside a persistent daemon: the
    /// exclusive-wall startup/process timings are measured from here so a
    /// long-lived process never reports "startup = daemon uptime". CLI
    /// single-shot invocations leave it at the default epoch and keep the
    /// process-start anchor.
    std::chrono::steady_clock::time_point job_started_at{};
    double daemon_admission_wait_ms{0.0};
    /// Daemon receipt deferral. When set (the persistent-daemon RENDER_JOB
    /// path), a successful job does NOT write `<output>.receipt.json` inline:
    /// it hands the fully assembled receipt step to this sink instead. The
    /// daemon runs the step after releasing the execution lock and the device
    /// reservation, so receipt verification (probe + hash + full decode) never
    /// occupies the render lane: it is verification of an already-finished
    /// render, not render work. The step is self-contained and the reply still
    /// leaves only after it completed, so the worker's receipt read stays
    /// deterministic. CLI one-shots leave the sink unset and keep the inline
    /// write.
    std::function<void(std::function<void()>)> receipt_deferral;
    /// Fix 2 facts (see ObservedOutputFacts). Written by the exporter at the
    /// verification boundary, consumed by the receipt writer of either path
    /// (plan executor or RenderJob executor).
    ObservedOutputFacts observed_output;
    std::vector<ObservedSegmentOutputFacts> observed_segment_outputs;
    /// Set by the dispatcher when the native export fails. Diagnostic only:
    /// a successful render leaves it empty.
    VideoExportFailure export_failure;
};

} // namespace chronon3d::media
