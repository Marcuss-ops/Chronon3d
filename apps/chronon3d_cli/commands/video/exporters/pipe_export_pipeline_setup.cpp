#include "pipe_export_pipeline_internal.hpp"
#include "utils/process_start.hpp"

#include "../../../utils/video/encoder_config_resolution.hpp"
#include "../../../utils/video/variant_batch.hpp"
#include "../common/surface_contract_key.hpp"

#include <chronon3d/color/output_transform.hpp>
#include <chronon3d/core/memory/framebuffer.hpp>
#include <chronon3d/core/triple_buffer_arena.hpp>
#include <chronon3d/core/profiling/profiling.hpp>
#include <chronon3d/media/video/encoder_capability.hpp>
#include <chronon3d/render_graph/pipeline/render_pipeline.hpp>
#include <chronon3d/runtime/render_runtime.hpp>
#include <chronon3d/backends/software/software_renderer.hpp>
#include <chronon3d/runtime/render_preparation.hpp>
#if defined(CHRONON3D_ENABLE_CUDA_INTEROP) && defined(CHRONON3D_ENABLE_VULKAN)
#include <chronon3d/backends/vulkan/vulkan_backend.hpp>
#endif
#include <chronon3d/runtime/lane_decision.hpp>
#include <chronon3d/runtime/telemetry/telemetry_manager.hpp>
#include "../../../daemon/daemon_render_concurrency.hpp"

#include <spdlog/spdlog.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace chronon3d::cli {
using detail::VariantFanoutEncoder;

std::unique_ptr<PipeExportSession> setup_pipe_export_session(
    const CompositionRegistry& registry,
    const RenderSettings& settings,
    const FfmpegExportOptions& opts,
    Frame start,
    Frame end,
    const chronon3d::CpuBudget& cpu_budget,
    std::shared_ptr<media::VideoRuntimeRegistry> video_runtimes,
    runtime::DeviceScheduler* device_scheduler,
    std::shared_ptr<media::VideoJobExecutionContext> execution,
    std::shared_ptr<SoftwareRenderer> warm_renderer,
    const compiler::CompiledProgram* program)
{
    constexpr size_t kArenaPoolCount = kCpuVideoPipelineDepth;
    auto session = std::make_unique<PipeExportSession>(kCpuVideoPipelineDepth);
    if (!program) {
        spdlog::error("[video] setup requires a typed CompiledProgram; "
                      "the legacy Composition executor has been removed");
        return session;
    }
    const int canvas_width = static_cast<int>(program->metadata().width);
    const int canvas_height = static_cast<int>(program->metadata().height);
    const auto program_fingerprint = program->fingerprint();
    session->evaluation_mode = "compiled_program";
    session->execution_plan = opts.resolved_execution_plan;
    session->execution_context = execution;
    bool direct_yuv_requested =
        opts.resolved_execution_path ==
            FfmpegExportOptions::ResolvedExecutionPath::DirectYuv;

    if (execution && execution->reservation) {
        auto& injected_execution = *execution;
        if (!injected_execution.video_runtimes) {
            spdlog::error("[video] incomplete injected execution context: "
                          "reservation and persistent registry are required");
            return session;
        }
        if (injected_execution.device_id != injected_execution.reservation->device()) {
            spdlog::error("[video] injected device id does not match reservation");
            return session;
        }
        session->device_id = injected_execution.device_id;
        session->device_reservation = std::move(injected_execution.reservation);
    } else if (execution && execution->video_runtimes) {
        session->device_id = 0;
    } else if (device_scheduler) {
        // P0-4: unified policy — same function as daemon admission, no second
        // bespoke builder.  VRAM estimate is conservative (observed 8.8 GB at
        // 1080p FullGraph) so admission reflects physical reality.
        const bool native_nvenc =
            hardware_nvenc_requested(opts.encoder.hardware_encoder) ||
            direct_yuv_requested;
        const std::string hot =
            opts.gpu_hot_path_mode == GpuHotPathMode::RequireDirectYuv ? "require_direct_yuv" : "";
        auto requirements = resolve_device_requirements(
            static_cast<std::uint32_t>(canvas_width),
            static_cast<std::uint32_t>(canvas_height),
            direct_yuv_requested, native_nvenc, opts.encoder.codec, hot);
        // P0-2: build the charge through the same derived-working-set model the
        // post-preparation reconciliation uses.  No compiled footprint exists
        // yet here (the graph is compiled during preparation), so the measured
        // calibration IS the estimate and the working set records exactly that
        // instead of leaving the number unexplained.
        session->vram_working_set = derive_vram_working_set(
            /*planned_physical_bytes=*/0,
            /*peak_live_bytes=*/0,
            static_cast<std::uint32_t>(canvas_width),
            static_cast<std::uint32_t>(canvas_height),
            direct_yuv_requested, native_nvenc);
        requirements.resources.vram_bytes =
            session->vram_working_set.estimated_peak_bytes;
        // CLI fallback is not the daemon FullGraph path when no scheduler
        // advertises Vulkan interop; keep the original compute_units heuristic
        // for the software/DirectYUV distinction.
        if (opts.backend_preference == graph::BackendPreference::GPU ||
            direct_yuv_requested) {
            requirements.resources.compute_units = std::max(requirements.resources.compute_units, 0.5f);
        }
        auto reservation = device_scheduler->reserve(requirements);
        if (!reservation) {
            spdlog::error("[video] DeviceScheduler could not reserve a compatible device");
            return session;
        }
        session->device_id = reservation->device();
        session->device_reservation = std::move(*reservation);
    } else {
        session->device_id = 0;
    }

    if (!video_runtimes && execution) video_runtimes = execution->video_runtimes;
    if (!video_runtimes) {
        spdlog::error("[video] FAIL_CLOSED: no persistent VideoRuntimeRegistry supplied. "
                      "The daemon or CLI must pass its shared registry; a throwaway "
                      "registry would reintroduce per-clip codec/hwdevice churn.");
        return session;
    }
    const auto cuda_ordinal = execution ? execution->cuda_device_ordinal : -1;
    session->device_runtime = video_runtimes->get_or_create(
        session->device_id, nullptr, cuda_ordinal);
    if (!session->device_runtime) {
        spdlog::error("[video] failed to obtain the video device runtime; aborting");
        return session;
    }
    session->cuda_host_upload_bytes_before_setup =
        session->device_runtime->cuda_host_upload_bytes();

    const auto& startup_trace = chronon3d::cli::startup_trace();
    session->startup_breakdown.logger_init_ms = startup_trace.logger_init_ms;
    session->startup_breakdown.cli_bootstrap_ms = startup_trace.cli_bootstrap_ms;
    session->startup_breakdown.cli_parse_ms = startup_trace.cli_parse_ms;
    session->startup_breakdown.composition_registration_ms = startup_trace.composition_registration_ms;
    session->startup_breakdown.plan_read_ms = startup_trace.plan_read_ms;
    session->startup_breakdown.plan_json_parse_ms = startup_trace.plan_json_parse_ms;
    session->startup_breakdown.plan_decode_validate_ms = startup_trace.plan_decode_validate_ms;
    session->startup_breakdown.plan_asset_resolve_ms = startup_trace.plan_asset_resolve_ms;
    session->startup_breakdown.plan_compile_ms = startup_trace.plan_compile_ms;
    session->opts = opts;
    session->original_output_path = opts.output.output;
    const auto final_output_path = std::filesystem::path(opts.output.output);
    // AUDIT §5 — one staging-path authority (see make_partial_output_path).
    const auto partial_output_path = make_partial_output_path(final_output_path);
    session->opts.output.output = partial_output_path.string();
    session->original_segment_paths.reserve(session->opts.output_segments.size());
    for (auto& segment : session->opts.output_segments) {
        const std::filesystem::path final_segment_path(segment.output_path);
        session->original_segment_paths.push_back(final_segment_path.string());
        segment.output_path = make_partial_output_path(final_segment_path).string();
    }
    session->start_frame = start;
    session->end_frame = end;
    session->canvas_width = canvas_width;
    session->canvas_height = canvas_height;
    session->total_frames = static_cast<int64_t>(end - start);
    session->trace_job_id = static_cast<std::uint64_t>(
        std::hash<std::string>{}(session->original_output_path)) ^ profiling::timestamp_ns();
    session->started_at_iso =
        chronon3d::telemetry::TelemetryManager::get_current_iso_time();

    profiling::g_live_framebuffer_bytes.store(0, std::memory_order_relaxed);
    profiling::g_peak_live_framebuffer_bytes.store(0, std::memory_order_relaxed);

    const bool codec_auto = session->opts.encoder.codec == "auto";
    const std::string codec = codec_auto
        ? "libx264"
        : resolve_cli_ffmpeg_codec(session->opts.encoder.codec, session->opts.encoder.hardware_encoder);

    if (!session->opts.variants.empty()) {
        if (is_native_encoder_transport(session->opts.encoder.encoder_backend)) {
            spdlog::error("[video] SIMO variants require the shared CPU-frame encoder path; "
                          "native surface fanout is not yet supported");
            return session;
        }
        // Visual fingerprint gate. The fan-out renders ONE master, so a variant
        // whose declared base visual fingerprint differs from variant 0 would
        // silently receive the master's pixels. Refuse that; separate renders for
        // distinct visual content are not wired yet. Undeclared fingerprints can
        // not be verified, so they keep the shared-master behaviour with a warning.
        const auto variant_dag = plan_variant_dag(session->opts.variants);
        const auto& master_variant = session->opts.variants.front();
        for (std::size_t index = 1; index < session->opts.variants.size(); ++index) {
            if (variant_dag.outputs[index].base_source_index == 0) continue;
            const auto& variant = session->opts.variants[index];
            if (!master_variant.base_visual_fingerprint.empty() &&
                !variant.base_visual_fingerprint.empty()) {
                spdlog::error("[video] SIMO variant {} declares visual fingerprint '{}' distinct from variant 0 ('{}'); separate renders are required and are not supported by the shared-master fan-out",
                              index, variant.base_visual_fingerprint,
                              master_variant.base_visual_fingerprint);
                return session;
            }
            spdlog::warn("[video] SIMO variant {} base fingerprint is not verifiable against variant 0; assuming it shares the master's rendered content", index);
        }

        std::vector<VariantFanoutEncoder::Child> children;
        children.reserve(session->opts.variants.size());
        for (std::size_t index = 0; index < session->opts.variants.size(); ++index) {
            const auto& variant = session->opts.variants[index];
            if (variant.width == 0 || variant.height == 0) {
                spdlog::error("[video] SIMO variant {} has invalid dimensions", index);
                return session;
            }
            FfmpegExportOptions child_opts = session->opts;
            child_opts.variants.clear();
            child_opts.output.output = variant.output.empty()
                ? session->opts.output.output + ".variant" + std::to_string(index)
                : variant.output;
            // Per-output audio: each variant muxes its own track when it
            // declares one; the shared job audio is the default.
            if (!variant.audio_source.empty()) {
                child_opts.audio_source_path = variant.audio_source;
            }
            if (!variant.codec.empty()) child_opts.encoder.codec = variant.codec;
            if (!variant.pixel_format.empty()) child_opts.pipe.pipe_pixfmt = variant.pixel_format;
            const auto child_codec = child_opts.encoder.codec == "auto"
                ? "libx264"
                : resolve_cli_ffmpeg_codec(child_opts.encoder.codec,
                                           child_opts.encoder.hardware_encoder);
            auto child_encoder = create_video_encoder(child_opts, {
                .device_runtime = session->device_runtime});
            if (!child_encoder) return session;
            auto child_options = make_pipe_options(canvas_width, canvas_height, child_opts, child_codec, cpu_budget);
            if (!child_options) {
                // Invalid pipe pixel format in this variant: fail the whole
                // session (encoder is still null, so the caller detects it).
                return session;
            }
            child_options->width = static_cast<int>(variant.width);
            child_options->height = static_cast<int>(variant.height);
            child_options->output_path = child_opts.output.output;
            children.push_back({std::move(child_encoder), std::move(*child_options)});
        }
        session->encoder = std::make_unique<VariantFanoutEncoder>(std::move(children));
    } else {
        const auto enc_create_t0 = profiling::now();
        session->encoder = create_video_encoder(session->opts, {
            .device_runtime = session->device_runtime});
        session->startup_breakdown.encoder_create_ms = profiling::duration_ms(enc_create_t0, profiling::now());
    }
    if (!session->encoder) {
        spdlog::error("[video] Failed to create encoder");
        return session;
    }

    if (session->opts.sink.sink_type == VideoSinkType::Ffmpeg ||
        session->opts.sink.sink_type == VideoSinkType::RawFile) {
        if (session->opts.output_segments.empty() &&
            !ensure_output_directory_exists(session->opts.output.output)) return session;
        for (const auto& segment : session->opts.output_segments) {
            if (!ensure_output_directory_exists(segment.output_path)) return session;
        }
        for (const auto& variant : session->opts.variants) {
            const auto variant_path = variant.output.empty()
                ? session->opts.output.output : variant.output;
            if (!ensure_output_directory_exists(variant_path)) return session;
        }
    }

    if (direct_yuv_requested) {
        session->direct_yuv_session = std::make_unique<DirectYuvSession>();
        auto& direct = *session->direct_yuv_session;
        direct.asset_resolver = std::make_unique<assets::AssetResolver>();
        if (session->opts.assets_root) {
            direct.asset_resolver->mount(*session->opts.assets_root);
        } else if (const char* env_root = std::getenv("CHRONON3D_CLI_ASSETS_ROOT");
                   env_root && *env_root) {
            direct.asset_resolver->mount(std::filesystem::path{env_root});
        }
        // P0-1 FIX: Do NOT mutate the persistent VideoDeviceRuntime ImageCache
        // with a job-scoped resolver pointer.  The cache is process/device
        // lifetime; the resolver is job lifetime.  Storing the raw pointer
        // races between two concurrent DirectYUV jobs (A resolves using B's
        // root) and dangles after DirectYuvSession destruction.  DirectYuv
        // now passes the resolver explicitly per get_or_load() call, so the
        // shared cache stays resolver-agnostic and keys on ContentDigest.
    }

    if (direct_yuv_requested) {
        const auto input_t0 = profiling::now();
        runtime::LaneReason direct_reason;
        session->direct_yuv_session->program =
            media::video::DirectYuvProgram::prepare(
                *program, session->device_runtime->image_cache(),
                session->device_runtime,
                *session->direct_yuv_session->asset_resolver, direct_reason);
        session->input_open_ms = profiling::duration_ms(input_t0, profiling::now());
        if (!session->direct_yuv_selected()) {
            // Path classification already happened once in the dispatcher.
            // A prepare failure is an execution/setup error, never permission
            // to silently switch the final plan after resources are acquired.
            if (direct_reason.decision == runtime::LaneDecision::FallbackUnsupported) {
                spdlog::info("[lane] direct-yuv unsupported ({}: {}): fallback to full graph",
                             direct_reason.category, direct_reason.detail);
                session->opts.resolved_execution_downgrade_count++;
                session->opts.resolved_execution_reason = direct_reason.to_string();
            } else {
                spdlog::error("[lane] direct-yuv preparation failed ({}: {})",
                              direct_reason.category, direct_reason.detail);
            }
            session->direct_yuv_session->required_but_unavailable = true;
            return session;
        }
        if (session->direct_yuv_selected()) {
            spdlog::info("[lane] direct-yuv selected for video source '{}'",
                         session->direct_yuv_session->program->video_path());
        }
    }
    if (session->direct_yuv_selected()) {
        session->evaluation_mode = "direct_yuv";
    }

    // Z1 (TICKET-ZERO-COPY-ZWAVES): open the encoder only AFTER the final
    // DirectYuv/FullGraph decision, so the typed feed capability
    // (`direct_yuv_mode`) is the FINAL session feed. An Auto rejection has
    // already been resolved by the dispatcher before entering this setup;
    // this layer never changes lanes after resources are acquired. A frame
    // feed must never cross lanes, and the write endpoints fail closed on it.
    // (A REQUIRE_DIRECT_YUV rejection returns earlier with no encoder open.)
    if (session->execution_plan) {
        const auto feed_cap =
            media::resolve_encoder_capabilities(*session->execution_plan);
        spdlog::info(
            "[video] encoder feed capability: host_frame={} direct_yuv={} "
            "native_surface={}",
            feed_cap.host_frame, feed_cap.direct_yuv, feed_cap.native_surface);
    }
    auto pipe_options = make_pipe_options(canvas_width, canvas_height, session->opts, codec, cpu_budget);
    if (!pipe_options) {
        // Invalid pipe pixel format: release the encoder so the caller's
        // readiness check (`!session->encoder`) reports a loud failure instead
        // of proceeding with a guessed format.
        session->encoder.reset();
        return session;
    }
    pipe_options->direct_yuv_mode = direct_yuv_requested;
    if (pipe_options->direct_yuv_mode &&
        (pipe_options->color_transform.tone_map !=
             color::ToneMapOperator::None ||
         pipe_options->color_transform.exposure != 1.0f)) {
        spdlog::error(
            "[video] tone-map/exposure requires the host-frame encoder lane; "
            "direct-yuv bypasses the linear framebuffer");
        session->encoder.reset();
        return session;
    }
    pipe_options->audio_start_seconds = static_cast<double>(start.integral()) /
        (opts.output.fps_value() > 0.0 ? opts.output.fps_value() : 30.0);
    pipe_options->audio_end_seconds = static_cast<double>(end.integral()) /
        (opts.output.fps_value() > 0.0 ? opts.output.fps_value() : 30.0);
    if (!session->encoder->open(*pipe_options)) {
        spdlog::error("[video] Failed to open encoder");
        return session;
    }
    session->startup_breakdown.encoder_open_hw_ctx_ms = session->encoder->open_hw_ctx_ms();
    session->startup_breakdown.cuda_compositor_warmup_ms = session->encoder->cuda_compositor_warmup_ms();
    session->startup_breakdown.encoder_open_nvenc_ms = session->encoder->open_nvenc_ms();
    session->startup_breakdown.encoder_open_mux_header_ms = session->encoder->open_mux_header_ms();

    // The pipe-encoder subprocess (if any) is spawned inside open() above;
    // only then is its PID available for system-metric tracking.
    if (session->opts.sink.sink_type == VideoSinkType::Ffmpeg) {
        track_pipe_encoder_process(session->opts, *session->encoder, session->sys_metrics);
    }

    const auto renderer_t0 = profiling::now();
    if (session->direct_yuv_selected()) {
        spdlog::info("[direct-yuv] skipped SoftwareRenderer and RuntimeContext construction");
    } else {
        const bool retain_native_nvenc_state = execution &&
            is_native_encoder_transport(session->opts.encoder.encoder_backend) &&
            hardware_nvenc_requested(session->opts.encoder.hardware_encoder);
        const std::string surface_contract = make_surface_contract_key(
            session->canvas_width, session->canvas_height,
            session->opts.pipe.pipe_pixfmt, session->opts.encoder.codec,
            session->opts.encoder.hardware_encoder,
            warm_renderer ? warm_renderer->backend_generation() : 0);
        auto retained_state = retain_native_nvenc_state
            ? std::dynamic_pointer_cast<FullGraphSession>(
                  execution->persistent_render_state)
            : std::shared_ptr<FullGraphSession>{};
        if (retained_state &&
            retained_state->surface_contract_key != surface_contract) {
            // Slot surfaces are tied to the canvas/pixel contract. Replacing
            // the state releases the prior pool after this job drops its last
            // reference instead of feeding incompatible surfaces to NVENC.
            retained_state.reset();
            execution->persistent_render_state.reset();
        }
        // Remember the adoption BEFORE moving the pointer: the warm-up phase
        // uses this to skip rebuilding a pool/slot set that already exists.
        session->reused_persistent_render_state = static_cast<bool>(retained_state);
        session->full_graph_session = retained_state
            ? std::move(retained_state)
            : std::make_shared<FullGraphSession>();
        auto& full_graph = *session->full_graph_session;
        full_graph.canvas_width = static_cast<std::uint32_t>(session->canvas_width);
        full_graph.canvas_height = static_cast<std::uint32_t>(session->canvas_height);
        full_graph.surface_contract_key = surface_contract;
        full_graph.persistent_across_jobs = retain_native_nvenc_state;
        if (retain_native_nvenc_state) {
            execution->persistent_render_state = session->full_graph_session;
        }
        if (warm_renderer) {
            // The daemon owns one renderer per device for its full lifetime.
            // Reuse its graph/pipeline/font/framebuffer caches for video too;
            // temporal history and job-specific settings reset per job.
            // Evaluated node values are RETAINED when the same composition
            // fingerprint populated them (NodeCache keys are content-addressed
            // and EvaluationVersioned — P2), so a repeated clip hits the node
            // cache instead of re-evaluating; a different fingerprint keeps
            // the per-job reset.
            // Telemetry counters are also renderer-owned, so reset them at
            // this job boundary. Otherwise a later clip's receipt reports the
            // process-total NVENC/Vulkan frame counts and strict per-job gates
            // reject a valid render after the first clip.
            const std::string identity =
                "progf:" + std::to_string(program_fingerprint);
            if (warm_renderer->frame_value_cache_identity() != identity) {
                warm_renderer->reset_frame_value_cache();
                warm_renderer->set_frame_value_cache_identity(identity);
            }
            warm_renderer->reset_temporal_history();
            warm_renderer->reset_counters();
            // The daemon keeps the renderer alive across jobs, but the
            // GPU hot-path mode is part of this job's execution contract.
            // Refresh it before set_settings() updates the warm Vulkan
            // backend's per-job CPU-fallback policy.
            warm_renderer->config().set_gpu_hot_path_mode(opts.gpu_hot_path_mode);
            warm_renderer->set_settings(settings);
            if (session->opts.assets_root) {
                warm_renderer->execution_context().text.assets->mount(
                    *session->opts.assets_root);
            }
            full_graph.renderer = std::move(warm_renderer);
        } else {
            Config renderer_cfg = Config::from_environment(cpu_budget);
            if (direct_yuv_requested) {
                renderer_cfg.set_backend_preference(graph::BackendPreference::Software);
                spdlog::info("[direct-yuv] RequireDirectYuv active: bypassed Vulkan backend initialization");
            } else {
                renderer_cfg.set_backend_preference(opts.backend_preference);
            }
            renderer_cfg.set_gpu_hot_path_mode(opts.gpu_hot_path_mode);
            full_graph.renderer = create_renderer(
                registry, settings, std::move(renderer_cfg), session->opts.assets_root,
                &session->engine_init_ms, &session->backend_init_ms);
        }
    }
    const auto renderer_t1 = profiling::now();

    if (session->full_graph_session && session->full_graph_session->renderer &&
        session->full_graph_session->renderer->counters()) {
        const auto setup_ms = static_cast<uint64_t>(profiling::duration_ms(renderer_t0, renderer_t1));
        session->full_graph_session->renderer->counters()->setup_graph_parsing_wall_ms.fetch_add(
            setup_ms, std::memory_order_relaxed);
    }
    SoftwareRenderer* sw_renderer = session->full_graph_session
        ? session->full_graph_session->renderer.get() : nullptr;
    if (session->full_graph_session && sw_renderer) {
        session->full_graph_session->surface_backend = &sw_renderer->backend();
        session->full_graph_session->surface_registry =
            sw_renderer->execution_context().images.surfaces;
        // PERFLIVE-01: open the per-job GPU window. The backend lives for the
        // whole daemon, so only the difference between this snapshot and the
        // end-of-job read belongs to the item being rendered.
        std::vector<std::pair<std::string, std::uint64_t>> setup_counters;
        session->full_graph_session->surface_backend->export_gpu_telemetry_counters(
            setup_counters);
        session->gpu_counters_at_setup.clear();
        for (auto& [key, value] : setup_counters) {
            session->gpu_counters_at_setup.emplace(std::move(key), value);
        }
    }
    // Exclusive-wall startup is anchored to THIS job, never to the process:
    // in a persistent daemon `process_start_time()` is daemon boot, which
    // made every IPC job report "startup ≈ daemon uptime" (values that even
    // exceeded the whole job wall). CLI single-shot renders carry no job
    // anchor and keep the process-start semantics unchanged.
    const bool has_job_anchor = execution &&
        execution->job_started_at != std::chrono::steady_clock::time_point{};
    session->daemon_admission_wait_ms = execution
        ? execution->daemon_admission_wait_ms : 0.0;
    session->warm_process = has_job_anchor;
    session->job_started_at =
        has_job_anchor ? execution->job_started_at : process_start_time();
    session->startup_ms =
        profiling::duration_ms(session->job_started_at, renderer_t1);
    session->startup_breakdown.renderer_runtime_init_ms = session->engine_init_ms;
#ifdef CHRONON3D_ENABLE_VULKAN
    if (session->full_graph_session && session->full_graph_session->renderer) {
      if (auto* vk_b = dynamic_cast<chronon3d::backends::vulkan::VulkanBackend*>(&session->full_graph_session->renderer->backend())) {
        session->startup_breakdown.vulkan_instance_ms = vk_b->init_instance_ms();
        session->startup_breakdown.vulkan_device_ms = vk_b->init_device_ms();
        session->startup_breakdown.vulkan_pipelines_ms = vk_b->init_pipelines_ms();
      }
    }
#endif

    const auto prep_start = profiling::now();
    if (!session->direct_yuv_selected()) {
        const auto font_t0 = profiling::now();
        const auto preparation = runtime::prepare_render(
            sw_renderer, *program,
            runtime::RenderPreparationOptions{.warmup_renderer = false});
        session->prepare_breakdown.prepare_render_ms = profiling::duration_ms(font_t0, profiling::now());
        if (!preparation.ok()) {
            spdlog::error("[video] Render preparation FAILED:\n{}", preparation.diagnostic());
            // TICKET-OVERLAY-THROUGHPUT fix 4: record the verdict so the
            // export gate aborts with this diagnostic (the warmup phase no
            // longer re-runs preparation as a second failure check).
            session->preparation_ok = false;
            session->preparation_diagnostic = preparation.diagnostic();
            return session;
        }
        session->prepare_timings.accumulate(preparation.timings);
        if (execution && execution->prelock_image_decode_ms) {
            const auto prelock_ms = *execution->prelock_image_decode_ms;
            const auto accumulate = [prelock_ms](std::optional<double>& value) {
                value = value ? std::optional<double>{*value + prelock_ms}
                              : std::optional<double>{prelock_ms};
            };
            accumulate(session->prepare_timings.asset_decode_ms);
            accumulate(session->prepare_timings.image_decode_ms);
            auto& prepare_render_ms = session->prepare_breakdown.prepare_render_ms;
            prepare_render_ms = prepare_render_ms
                ? std::optional<double>{*prepare_render_ms + prelock_ms}
                : std::optional<double>{prelock_ms};
        }
    } else {
        // The phase did not run: prepare_render_ms stays absent (timing
        // lexicon) instead of recording a fabricated 0.
        spdlog::info("[direct-yuv] bypassed generic runtime::prepare_render");
    }

    if (sw_renderer && sw_renderer->counters()) {
        session->encoder->set_counters(sw_renderer->counters());
        sw_renderer->counters()->video_sink_type_id.store(
            static_cast<uint64_t>(session->opts.sink.sink_type), std::memory_order_relaxed);
    }

    if (!session->direct_yuv_selected()) {
        if (!session->full_graph_session->triple_arena) {
            const auto arena_t0 = profiling::now();
            const size_t arena_size = compute_pipe_arena_size(
                canvas_width, canvas_height);
            session->full_graph_session->triple_arena =
                std::make_unique<TripleBufferArena>(kArenaPoolCount, arena_size);
            session->prepare_breakdown.triple_arena_alloc_ms =
                profiling::duration_ms(arena_t0, profiling::now());
        }
    }

    auto sink_ctx = std::unique_ptr<EncoderSinkContext>(new EncoderSinkContext{
        .queue = session->queue,
        .pipeline_metrics = session->pipeline_metrics,
        .writer_failed = session->writer_failed,
        .cancellation_token = opts.cancellation_token,
        .triple_arena = session->full_graph_session
            ? session->full_graph_session->triple_arena.get() : nullptr,
        .encoder = *session->encoder,
        .renderer = sw_renderer,
        .counters = sw_renderer ? sw_renderer->counters() : &session->direct_yuv_session->counters,
        .execution_context = session->execution_context.get(),
        .hot_path_mode = opts.gpu_hot_path_mode,
        .execution_plan = session->execution_plan,
        .raw_file_sink = opts.sink.sink_type == VideoSinkType::RawFile,
        .writer_encode_us_total = session->writer_encode_us_total,
        .frames_encoded = session->frames_encoded,
        .require_native_gpu =
            opts.backend_preference == graph::BackendPreference::GPU &&
            is_native_encoder_transport(opts.encoder.encoder_backend) &&
            hardware_nvenc_requested(opts.encoder.hardware_encoder),
        .frame_encoder_telemetry = session->frame_encoder_telemetry,
        .telemetry_anchor_ns = session->telemetry_anchor_ns,
        .trace_job_id = session->trace_job_id,
    });
    const auto spawn_t0 = profiling::now();
    session->writer_thread = std::thread(run_encoder_sink_thread, std::ref(*sink_ctx));
    session->sink_ctx = std::move(sink_ctx);
    session->prepare_breakdown.writer_thread_spawn_ms = profiling::duration_ms(spawn_t0, profiling::now());
    session->setup_prepare_ms = profiling::duration_ms(prep_start, profiling::now());

    return session;
}

} // namespace chronon3d::cli
