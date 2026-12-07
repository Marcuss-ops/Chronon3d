#include "daemon_service.hpp"
#include "daemon_render_concurrency.hpp"
#include "daemon_render_job_payload.hpp"
#include "daemon_service_internal.hpp"
#include "daemon_service_ipc_protocol.hpp"
#include "daemon_service_job_admission.hpp"

#include <chronon3d/core/profiling/profiling.hpp>
#include <chronon3d/runtime/job/render_job_request.hpp>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace chronon3d::cli {

ipc::Reply DaemonService::handle_render_job_payload(const std::string& payload) {
            // Phase 9: decode ONCE (canonical mapper), normalize ONCE, then
            // hand the immutable NormalizedRenderJob to the render group.
            // No payload re-serialization, no second parse, no second
            // normalize anywhere on this path.
            runtime::job::RenderJobRequest job_request;
            std::string job_id;
            try {
                auto decoded = decode_render_job_payload(payload);
                job_id = std::move(decoded.job_id);
                job_request = std::move(decoded.request);
            } catch (const std::exception& e) {
                return ipc::Reply{ipc::Status::BadRequest,
                                  std::string{"RENDER_JOB parse failed: "} + e.what()};
            }
            return handle_render_job_request(std::move(job_request), std::move(job_id));
}

ipc::Reply DaemonService::handle_render_job_request(
    runtime::job::RenderJobRequest job_request, std::string job_id,
    bool batch_member) {
            std::shared_lock<std::shared_mutex> single_job_guard;
            if (!batch_member) {
                single_job_guard = std::shared_lock<std::shared_mutex>(
                    m_render_batch_domain_mutex);
            }
            std::uint64_t job_attempt = 0;
            if (!job_id.empty()) {
                const auto admission = begin_job_status(job_id);
                if (admission.verdict == JobAdmission::AlreadyCompleted) {
                    // Identical plan, already certified: replay the original
                    // success payload so the caller reuses the artifact. A
                    // duplicate must never fail a job at the end of its
                    // pipeline (measured: 7 script.generate failures/24h).
                    return ipc::Reply{ipc::Status::Ok, admission.message};
                }
                if (admission.verdict == JobAdmission::Busy) {
                    // The attempt is still Prepared/Running. Attach to it and
                    // replay its terminal record instead of rejecting the
                    // retry as a duplicate (ticket 21): the caller gets the
                    // same certified outcome as the request that owns it.
                    return await_job_terminal(job_id, admission.attempt);
                }
                if (admission.verdict != JobAdmission::Admitted) {
                    return ipc::Reply{ipc::Status::BadRequest, admission.message};
                }
                job_attempt = admission.attempt;
            }
            const auto normalized = runtime::job::normalize_render_job(
                job_request, runtime::job::RuntimeCapabilities{m_backend});
            if (!normalized) {
                update_job_status(job_id, JobState::Failed,
                                  normalized.error().message, job_attempt);
                return ipc::Reply{ipc::Status::BadRequest,
                                  "RENDER_JOB normalization failed: " +
                                      normalized.error().message};
            }
            update_job_status(job_id, JobState::Prepared, "normalized", job_attempt);
            const auto& resolved = normalized.value();
            const auto& canon = resolved.execution;
            const auto job_started_at = profiling::now();
            std::shared_ptr<PreparedRenderPlanContext> prepared_plan;
            std::optional<double> prelock_image_decode_ms;
            {
                // One bounded CPU preparation slot. It serializes competing
                // plan compiles while allowing this work to overlap the prior
                // job's GPU execution, then releases before admission waits.
                std::lock_guard prepare_lock(m_plan_prepare_mutex);
                auto& preparer = render_job_preparer();
                if (!preparer) {
                    update_job_status(job_id, JobState::Failed,
                                      "render job preparation unavailable",
                                      job_attempt);
                    return ipc::Reply{ipc::Status::NotFound,
                        "RENDER_JOB unavailable: render group not compiled"};
                }
                std::shared_ptr<SoftwareRenderer> existing_renderer;
                if (!canon.direct_yuv &&
                    m_device_scheduler.device_count() == 1U) {
                    std::lock_guard session_lock(m_device_sessions_mutex);
                    if (m_device_sessions.size() == 1U) {
                        existing_renderer = m_device_sessions.begin()->second;
                    }
                }
                std::string preparation_error;
                prepared_plan = preparer(resolved,
                    std::move(existing_renderer), preparation_error,
                    prelock_image_decode_ms);
                if (!prepared_plan) {
                    if (preparation_error.empty()) {
                        preparation_error = "render plan preparation failed";
                    }
                    update_job_status(job_id, JobState::Failed,
                                      preparation_error, job_attempt);
                    return ipc::Reply{ipc::Status::BadRequest,
                        "RENDER_JOB plan preparation failed: " + preparation_error};
                }
            }
            // serve_concurrent keeps IPC ingress responsive, but a video job
            // owns a complete Vulkan/CUDA exporter and its frame-transient
            // surface ring. Running several such exporters on one device
            // multiplies 1080p surfaces and can exhaust VRAM before the
            // scheduler observes the real memory pressure. The execution
            // domain is therefore gated HERE; STATUS and asset operations
            // remain concurrent because they do not take this lock.
            //
            // WHICH side of the lock is taken is not decided here: it is the
            // verdict of the concurrency policy, made on the measured per-job
            // peak and the device's own memory. Every producer today submits a
            // monolithic same-plan job, whose verdict is Serial by
            // construction, so this is an exclusive lock for every render the
            // daemon currently receives. A job the policy admits as
            // ParallelDisjoint (a disjoint chunk of a plan with room for a
            // second peak footprint) takes the shared side instead.
            const bool native_nvenc = canon.native_nvenc;
            const std::string& hot_path = canon.gpu_hot_path_mode;
            const std::string& codec = canon.codec;
            const bool direct_yuv = canon.direct_yuv;

            PlanAdmissionShape plan_shape;
            switch (extract_plan_admission_shape(resolved.plan_path, plan_shape)) {
                case PlanDimensions::Unreadable:
                    // AUDIT §6 — fail closed instead of charging 1920x1080.
                    update_job_status(job_id, JobState::Failed,
                                      "plan file unreadable; canvas dimensions unknown",
                                      job_attempt);
                    return ipc::Reply{
                        ipc::Status::Error,
                        "RENDER_JOB rejected: plan file unreadable, canvas "
                        "dimensions unknown, refusing to charge an invented "
                        "VRAM footprint"};
                case PlanDimensions::NoCanvasField:
                    spdlog::warn(
                        "[daemon] plan '{}' carries no canvas: admission uses the "
                        "pre-compile floor until the compiled footprint exists",
                        resolved.plan_path.string());
                    break;
                case PlanDimensions::NotRequested:
                case PlanDimensions::Resolved:
                    break;
            }
            // A composited plan runs the FullGraph lane, which owns one renderer
            // and one transient surface ring on the device. That lane is ONE
            // execution domain regardless of the admission hint: two such jobs
            // in the shared domain were measured to hang (same plan) or kill
            // the daemon (different plans) on 2026-11-02. The hint stays
            // authoritative only for a plain single-video-layer plan.
            const bool parallel_disjoint =
                resolved.parallel_disjoint && !plan_shape.requires_composition;
            if (resolved.parallel_disjoint && plan_shape.requires_composition) {
                spdlog::warn(
                    "[daemon] parallel_disjoint refused for '{}': the plan "
                    "requires composition, so its FullGraph lane is one "
                    "execution domain",
                    resolved.plan_path.string());
            }
            // P0-2/4: single policy authority — no second ad-hoc builder.
            auto requirements = resolve_device_requirements(
                plan_shape.width, plan_shape.height, direct_yuv, native_nvenc,
                codec, hot_path, plan_shape.estimated_physical_slots);
            const auto estimated_vram = requirements.resources.vram_bytes;

            // One RAII context owns the policy-selected execution lock and
            // scheduler reservation. It releases both on normal return,
            // shutdown, parse/admission failure and dispatcher exceptions.
            // Held in an optional so the execution lock can be released
            // EXPLICITLY (below, before the deferred receipt step) instead of
            // at scope exit — TICKET-OVERLAY-THROUGHPUT fix 1.
            std::optional<RenderJobAdmissionContext> admission;
            admission.emplace(
                parallel_disjoint, estimated_vram,
                m_render_job_mutex, m_admission_mutex, m_admission_cv,
                m_running, m_device_scheduler, requirements);
            const auto& concurrency = admission->decision();
            spdlog::debug(
                "[daemon] render concurrency verdict: class={} admission={} "
                "slots={} peak={} MiB footprints_that_fit={} reason={}",
                parallel_disjoint ? "chunked_disjoint" : "monolithic",
                concurrency.admission == RenderAdmission::Serial
                    ? "serial" : "parallel_disjoint",
                concurrency.admitted_slots,
                estimated_vram / (1024ULL * 1024ULL),
                concurrency.peak_footprints_that_fit, concurrency.reason);
            if (!admission->admitted()) {
                update_job_status(job_id, JobState::Failed,
                                  admission->failure_reason(), job_attempt);
                if (std::string_view{admission->failure_reason()} ==
                    "daemon is shutting down") {
                    return ipc::Reply{ipc::Status::Shutdown,
                                      admission->failure_reason()};
                }
                return ipc::Reply{ipc::Status::Error,
                                  std::string{"RENDER_JOB rejected: "} +
                                      admission->failure_reason()};
            }

            auto reservation = admission->take_reservation();
            const auto daemon_admission_wait_ms = admission->wait_ms();
            update_job_status(job_id, JobState::Running, "rendering", job_attempt);
            const auto reserved_device = reservation.device();
            spdlog::debug("[daemon] RENDER_JOB placed on device {} (native_nvenc={}, vram_est={}MB)",
                          reserved_device, native_nvenc, estimated_vram / (1024 * 1024));
            auto video_execution = std::make_shared<media::VideoJobExecutionContext>();
            // Publish the frame counters before dispatch: the render loop
            // advances them and the separate GET_JOB_STATUS connection reads
            // them while this RENDER_JOB is still blocking.
            attach_job_progress(job_id, video_execution, job_attempt);
            if (job_attempt != 0) {
                // The stall watchdog runs on the writer thread while this
                // handler may be blocked inside the native backend. Publish
                // the terminal state from that thread so a retry is admitted
                // instead of being rejected as a duplicate 'running' job.
                video_execution->on_render_abort =
                    [this, job_id, job_attempt](std::string_view reason) {
                        spdlog::error(
                            "[daemon] RENDER_JOB '{}' aborted: {}",
                            job_id, reason);
                        update_job_status(job_id, JobState::Failed,
                                          std::string{reason}, job_attempt);
                        m_admission_cv.notify_all();
                    };
            }
            video_execution->device_scheduler = &m_device_scheduler;
            // Receipt deferral (TICKET-OVERLAY-THROUGHPUT fix 1): the job
            // layer hands the assembled receipt step back here instead of
            // writing it inline; it runs only after the execution lock and the
            // device reservation are released (see below).
            std::function<void()> deferred_receipt_step;
            video_execution->receipt_deferral =
                [&deferred_receipt_step](std::function<void()> step) {
                    deferred_receipt_step = std::move(step);
                };
            // Per-job wall anchor for the exclusive-wall timeline: startup is
            // measured from THIS request, never from daemon boot.
            video_execution->job_started_at = job_started_at;
            video_execution->daemon_admission_wait_ms = daemon_admission_wait_ms;
            video_execution->prelock_image_decode_ms = prelock_image_decode_ms;
            video_execution->device_id = reserved_device;
            if (const auto caps = m_device_scheduler.capability_snapshot(reserved_device)) {
                video_execution->cuda_device_ordinal = caps->cuda_device_ordinal;
                video_execution->physical_device_index = caps->physical_device_index;
            }
            video_execution->reservation = std::move(reservation);
            video_execution->video_runtimes = m_video_runtimes;
            {
                std::lock_guard lock(m_video_render_states_mutex);
                if (const auto it = m_video_render_states.find(reserved_device);
                    it != m_video_render_states.end()) {
                    video_execution->persistent_render_state = it->second;
                }
            }

            // Warm renderer is runtime state of ONE execution authority, not a
            // second dispatcher: null on the Direct-YUV path is a normal job.
            std::shared_ptr<SoftwareRenderer> warm_renderer;
            if (!direct_yuv) {
                warm_renderer = warm_renderer_for_device(reserved_device);
            } else {
                spdlog::debug("[daemon] Direct-YUV job: renderer construction skipped");
            }

            ipc::Reply reply;
            try {
                auto& dispatcher = render_job_dispatcher();
                if (dispatcher) {
                    reply = dispatcher(resolved, std::move(warm_renderer),
                                      video_execution, std::move(prepared_plan));
                } else {
                    reply = ipc::Reply{ipc::Status::NotFound,
                                      "RENDER_JOB unavailable: render group not compiled"};
                }
            } catch (const std::exception& e) {
                spdlog::error("[daemon] RENDER_JOB dispatcher exception: {}", e.what());
                // Classify the throw like an export failure: a capability
                // rejection (UnsupportedCapability) leaves the warm GPU
                // session valid and must not be torn down, while a device or
                // native failure must. The record also names the cause in
                // the job's diagnostics.
                video_execution->export_failure.stage = "exception";
                video_execution->export_failure.message = e.what();
                video_execution->export_failure.failure_class =
                    media::classify_export_failure(e.what());
                reply = ipc::Reply{ipc::Status::Error,
                                  std::string{"RENDER_JOB failed: "} + e.what()};
            }

            const bool job_succeeded =
                reply.status == ipc::Status::Ok &&
                !video_execution->render_aborted.load(std::memory_order_acquire);
            if (job_succeeded) {
                if (video_execution->persistent_render_state) {
                    std::lock_guard lock(m_video_render_states_mutex);
                    m_video_render_states.insert_or_assign(
                        reserved_device, video_execution->persistent_render_state);
                }
            } else {
                if (video_execution->persistent_render_state) {
                    // A failed or aborted render may leave EGL/Vulkan state that
                    // the next job must never adopt: drop the per-device warm
                    // state and rebuild it cold (ticket 21).
                    std::lock_guard lock(m_video_render_states_mutex);
                    m_video_render_states.erase(reserved_device);
                    video_execution->persistent_render_state.reset();
                    spdlog::warn(
                        "[daemon] dropped persistent render state for device {} "
                        "after a failed/aborted job",
                        reserved_device);
                }
                // The warm renderer is the other half of the backend state:
                // it owns the EGL/Vulkan/CUDA handles. A stall or native error
                // must not leave those handles for the next job to adopt, but
                // a capability rejection (bad plan/unsupported feature) never
                // touched the device and must keep the warm session.
                const bool device_state_poisoned =
                    video_execution->render_aborted.load(std::memory_order_acquire) ||
                    (video_execution->export_failure.failure_class != media::VideoExportFailureClass::None &&
                     video_execution->export_failure.failure_class != media::VideoExportFailureClass::UnsupportedCapability);
                if (device_state_poisoned) {
                    drop_device_session(reserved_device);
                }
            }

            // Release execution context and reservation to return credits immediately
            video_execution.reset();
            clear_job_progress(job_id, job_attempt);

            // Wake any pending job waiting in admission
            m_admission_cv.notify_all();

            // TICKET-OVERLAY-THROUGHPUT fix 1: release the execution lock NOW
            // and only afterwards run the deferred receipt step. Receipt
            // verification (probe + sha256 + full-decode gate, ~0,9 s per
            // item) verifies an already-finished render — it must not hold the
            // render lane. The next job is admitted and renders while this
            // one's receipt is still being verified; the reply below still
            // returns only after the step completed, so the worker's
            // ReadMediaReceipt stays deterministic.
            admission.reset();
            if (deferred_receipt_step) {
                try {
                    deferred_receipt_step();
                } catch (const std::exception& e) {
                    spdlog::warn("[daemon] deferred receipt step failed: {}",
                                 e.what());
                }
            }

            update_job_status(job_id,
                reply.status == ipc::Status::Ok ? JobState::Completed : JobState::Failed,
                reply.message, job_attempt);

            return reply;
}

ipc::Reply DaemonService::ipc_render_batch(const std::string& payload) {
    std::vector<std::pair<runtime::job::RenderJobRequest, std::string>> jobs;
    try {
        auto decoded_jobs = decode_render_batch_payload(payload);
        jobs.reserve(decoded_jobs.size());
        for (auto& decoded : decoded_jobs) {
            jobs.emplace_back(std::move(decoded.request), std::move(decoded.job_id));
        }
    } catch (const std::exception& e) {
        return ipc::Reply{ipc::Status::BadRequest,
            std::string{"RENDER_BATCH parse failed: "} + e.what()};
    }

    // Once admitted, the sequence is one render-domain transaction: a
    // standalone RENDER_JOB waits until all batch outputs finish, so device
    // and renderer warm state stays useful across adjacent jobs.
    std::unique_lock<std::shared_mutex> batch_guard(m_render_batch_domain_mutex);
    nlohmann::json results = nlohmann::json::array();
    bool all_ok = true;
    for (std::size_t i = 0; i < jobs.size(); ++i) {
        ipc::Reply reply;
        try {
            reply = handle_render_job_request(
                std::move(jobs[i].first), std::move(jobs[i].second), true);
        } catch (const std::exception& e) {
            reply = ipc::Reply{ipc::Status::Error,
                std::string{"RENDER_BATCH job failed: "} + e.what()};
        } catch (...) {
            reply = ipc::Reply{ipc::Status::Error,
                "RENDER_BATCH job failed with an unknown exception"};
        }
        all_ok = all_ok && reply.status == ipc::Status::Ok;
        results.push_back({
            {"index", i},
            {"status", reply.status == ipc::Status::Ok ? "ok" : "error"},
            {"message", std::move(reply.message)}});
    }
    return ipc::Reply{all_ok ? ipc::Status::Ok : ipc::Status::Error,
        nlohmann::json{{"results", std::move(results)}}.dump()};
}

} // namespace chronon3d::cli
