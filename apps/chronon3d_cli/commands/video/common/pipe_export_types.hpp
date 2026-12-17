#pragma once

#include "pipe_export_queue.hpp"
#include "pipe_export_helpers.hpp"

#include <chronon3d/runtime/telemetry/render_telemetry_record.hpp>
#include <chronon3d/media/video/video_execution_resolver.hpp>
#include <chronon3d/media/video/video_job_execution_context.hpp>
#include <chronon3d/media/video/media_probe.hpp>
#include <chronon3d/media/video/native_video_frame_decoder.hpp>
#include <chronon3d/compiler/compiled_program.hpp>
#include <chronon3d/core/triple_buffer_arena.hpp>

#include <atomic>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace chronon3d::cli {

struct PipeExportSession;

struct PipeExportResult {
    int return_code{1};
    bool success{false};
    bool cancelled{false};
    bool render_failed{false};
    bool writer_error{false};
    bool exception_error{false};
    bool encoder_close_failed{false};
    bool output_published{false};
    bool copy_eligible{false};
    // First structured failure propagated from the render loop (see
    // PipeExportStatus). Empty on success.
    std::string failure_stage;
    std::string failure_node;
    std::string failure_message;
    int failure_frame{-1};
    std::string sha256;
    // Timing lexicon: absent = not measured, never a fabricated 0.
    std::optional<double> ffprobe_ms;
    std::optional<double> sha256_ms;
    // Fix 2 (TICKET-OVERLAY-THROUGHPUT, dedup): the probe observation and
    // digest the export boundary already computed on the published artifact.
    // The receipt builder reuses them; never probed/hashed twice.
    std::optional<media::video::MediaProbeInfo> probe_facts;
    int frames_rendered{0};
    int frames_enqueued{0};
    int frames_encoded{0};
    // Native FullGraph teardown facts retained for the in-process render
    // boundary and regression tests. They are not part of the worker wire
    // contract or the timing sidecar.
    std::size_t frame_transient_release_failures{0};
    std::size_t frame_transient_registry_remaining{0};
    double wall_time_ms{0.0};
    double render_ms{0.0};
    double encode_ms{0.0};
    double validation_ms{0.0};
    double output_finalize_ms{0.0};
    std::chrono::steady_clock::time_point sidecar_written_at{};
};

struct PipeExportTelemetry {
    double render_graph_eval_ms{0.0};
    double queue_wait_ms{0.0};
    double writer_encode_ms{0.0};
    double conv_copy_ms{0.0};
    double write_blocked_ms{0.0};
    double ffmpeg_flush_close_ms{0.0};
    double native_convert_ms{0.0};
    double native_send_ms{0.0};
    double native_receive_ms{0.0};
    double native_mux_ms{0.0};
    double native_trailer_ms{0.0};
};

/// Per-job depth observations for the existing render -> writer pipeline.
/// These are deliberately telemetry-only: ownership and scheduling remain in
/// RenderFrameQueue and GpuSlotPool.
struct PipelineDepthMetrics {
    std::atomic<std::uint64_t> queue_depth_sum{0};
    std::atomic<std::uint64_t> queue_depth_samples{0};
    std::atomic<std::uint64_t> queue_depth_peak{0};
    std::atomic<std::uint64_t> render_slots_in_flight_peak{0};
    std::atomic<std::uint64_t> encode_frames_in_flight_peak{0};
};

inline void observe_pipeline_peak(
    std::atomic<std::uint64_t>& peak, std::uint64_t value) noexcept {
    auto current = peak.load(std::memory_order_relaxed);
    while (value > current && !peak.compare_exchange_weak(
               current, value, std::memory_order_relaxed)) {
    }
}

/// Context for the single encoder-consumer thread. The implementation is a
/// shared in-process sink for FullGraph, DirectYUV, and CPU fallback frames;
/// it is deliberately not tied to the historical subprocess-pipe name.
struct EncoderSinkContext {
    RenderFrameQueue& queue;
    PipelineDepthMetrics& pipeline_metrics;
    std::atomic<bool>& writer_failed;
    chronon3d::CancellationToken* cancellation_token{nullptr};
    TripleBufferArena* triple_arena{nullptr};
    IVideoEncoder& encoder;
    SoftwareRenderer* renderer{nullptr};
    RenderCounters* counters{nullptr};
    /// Daemon-visible job context. The stall watchdog publishes the abort
    /// here so a retry is admitted even while the request handler is still
    /// unwinding inside the native backend.
    media::VideoJobExecutionContext* execution_context{nullptr};
    GpuHotPathMode hot_path_mode{GpuHotPathMode::Auto};
    std::optional<media::VideoExecutionPlan> execution_plan;
    bool raw_file_sink{false};
    std::atomic<uint64_t>& writer_encode_us_total;
    std::atomic<int>& frames_encoded;
    bool require_native_gpu{false};
    std::vector<chronon3d::telemetry::FrameTelemetry>& frame_encoder_telemetry;
    std::atomic<std::int64_t>& telemetry_anchor_ns;
    std::uint64_t trace_job_id{0};
};

struct RenderLoopContext {
    graph::RenderBackend& backend;
    cache::NodeCache& node_cache;
    const RenderSettings& settings;
    const CompositionRegistry& registry;
    media::MediaFrameProvider* video_decoder;
    const compiler::CompiledProgram* program{nullptr};
    Frame start;
    Frame end;
    const FfmpegExportOptions& opts;
    std::optional<media::VideoExecutionPlan> execution_plan;
    SoftwareRenderer* sw_renderer;
    RenderFrameQueue& queue;
    PipelineDepthMetrics& pipeline_metrics;
    std::atomic<bool>& writer_failed;
    std::atomic<int>& frames_encoded;
    /// Daemon-visible job context. Non-null under the persistent daemon; the
    /// loop publishes frames_done/frames_total there so GET_JOB_STATUS can
    /// report real render progress instead of a silent transport.
    media::VideoJobExecutionContext* execution_context{nullptr};
    runtime::GpuSlotPool& execution_slots;
    std::shared_ptr<media::VideoDeviceRuntime> device_runtime;
    TripleBufferArena* triple_arena{nullptr};
    RenderCounters* counters;
    std::vector<chronon3d::telemetry::FrameTelemetry>& telemetry_frames;
    std::atomic<std::int64_t>& telemetry_anchor_ns;
    std::uint64_t trace_job_id{0};
    /// P1 (TICKET-STATIC-OVERLAY-DURATION-INVARIANT): the export setup grants
    /// RenderSettings::duplicate_static_frames only when the selected sink
    /// supports packet duplication (IVideoEncoder::supports_duplicate_frames)
    /// and the container/schedule can host replicated samples. Without the
    /// grant identical frames degrade to the full render+encode path.
    bool duplicate_frames_allowed{false};
};

struct RenderLoopResult {
    PipeExportStatus status;
    double render_graph_eval_ms{0.0};
    double direct_yuv_execute_ms{0.0};
    double queue_wait_ms{0.0};
};

struct RenderLoopOutput {
    RenderLoopResult loop_result;
    std::vector<chronon3d::telemetry::FrameTelemetry> telemetry_frames;
    double render_ms{0.0};
    std::chrono::steady_clock::time_point render_end;
};

void run_encoder_sink_thread(const EncoderSinkContext& ctx);

/// F5.2 — exception-boundary target. Declared here so the boundary wrapper
/// in video_export_sink.cpp can call it; definition lives in the same TU.
void run_encoder_sink_thread_impl(const EncoderSinkContext& ctx);

[[nodiscard]] RenderLoopResult run_render_loop(const RenderLoopContext& ctx);

/// Canonical direct-YUV loop over a prepared media program. The CLI owns the
/// same bounded writer queue as FullGraph; the media program owns only
/// preparation and one-frame execution.
[[nodiscard]] RenderLoopOutput run_direct_yuv_loop(
    PipeExportSession& session,
    media::NativeVideoFrameDecoder& decoder,
    Frame start,
    Frame end,
    const FfmpegExportOptions& opts);

struct EncoderCloseResult {
    double write_blocked_ms{0.0};
    double native_convert_ms{0.0};
    double native_send_ms{0.0};
    double native_backpressure_ms{0.0};
    std::uint64_t native_cuda_pending_peak{0};
    std::uint64_t native_cuda_backpressure_wait_count{0};
    double native_flush_ms{0.0};
    double native_receive_ms{0.0};
    double native_mux_ms{0.0};
    double native_trailer_ms{0.0};
    std::uint64_t full_file_reread_count{0};
    media::MuxHashMetrics hash_metrics{};
    std::optional<media::video::MediaProbeInfo> output_media_facts;
    double encoder_hwframe_get_buffer_ms{0.0};
    double encoder_surface_acquire_ms{0.0};
    double encoder_nvenc_submit_ms{0.0};
    double encoder_queue_backpressure_wait_ms{0.0};
    double encoder_packet_drain_ms{0.0};
    double direct_yuv_cuda_launch_ms{0.0};
    double direct_yuv_cuda_wait_ms{0.0};
    // Encoder settings actually applied at open() time (post-default
    // resolution). Empty/0 when the encoder is not a hardware NVENC path.
    std::string applied_encoder_preset;
    std::string applied_encoder_rate_control;
    int applied_encoder_async_depth{0};
    // Settings the caller explicitly requested ("engine-default" when never
    // requested). Telemetry pairs these with the applied_* fields above so
    // requested config and resolved config are never conflated.
    std::string requested_encoder_rate_control;
    std::string requested_encoder_preset;
    bool success{true};
};

} // namespace chronon3d::cli
