#include "daemon_service.hpp"
#include "daemon_service_internal.hpp"
#include "../commands/dev/doctor_report.hpp"
#include "chronon_ipc.hpp"

#include <unistd.h>

#include <chronon3d/api/render_engine.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <vector>

namespace chronon3d::cli {

ipc::Reply DaemonService::ipc_prefetch_asset(const std::string& path) {
    if (path.empty()) {
        return ipc::Reply{ipc::Status::BadRequest, "PREFETCH_ASSET requires an asset path"};
    }
    std::lock_guard<std::mutex> engine_lock(m_engine_mutex);
    const auto id = m_engine->assets().import_by_extension(path);
    if (!id) {
        return ipc::Reply{ipc::Status::NotFound,
                          "unrecognized asset extension: '" + path + "'"};
    }
    spdlog::info("📦 PREFETCH_ASSET {} (id {})", path, *id);
    return ipc::Reply{ipc::Status::Ok, "prefetched"};
}

ipc::Reply DaemonService::ipc_prepare_plan(const std::string& comp_id) {
    (void)comp_id;
    return ipc::Reply{ipc::Status::Error,
        "PREPARE_PLAN was retired with the legacy Composition executor; "
        "submit a chronon.render-plan.v2 job through RENDER_JOB"};
}

ipc::Reply DaemonService::ipc_render_overlay(const std::string& args) {
    (void)args;
    return ipc::Reply{ipc::Status::Error,
        "RENDER_OVERLAY was retired with the legacy Composition executor; "
        "submit a chronon.render-plan.v2 job through RENDER_JOB"};
}

ipc::Reply DaemonService::ipc_status() {
    std::ostringstream ss;
    ss << "frames_rendered=" << m_render_count.load(std::memory_order_relaxed)
       << " total_ms=" << m_total_render_ms.load(std::memory_order_relaxed);
    return ipc::Reply{ipc::Status::Ok, ss.str()};
}

ipc::Reply DaemonService::ipc_cache_stats() {
    return ipc::Reply{ipc::Status::Ok, format_cache_stats()};
}

// CAPABILITIES: the running daemon declares itself. The declaration body is the
// canonical doctor report (same producer as `doctor --json`); the envelope adds
// only facts that belong to the LIVE process and that no on-disk snapshot can
// prove: the wire protocol this daemon speaks, its pid, and how many jobs it is
// currently executing (so a producer can distinguish "capable but busy" from
// "incapable").
ipc::Reply DaemonService::ipc_capabilities() {
    DoctorOptions options;
    options.json = true;
    const DoctorReport report = run_doctor(options);
    nlohmann::json envelope = doctor_report_json(report);
    envelope["declaration"] = "daemon_runtime";
    envelope["protocol_version"] = ipc::kProtocolVersion;
    envelope["pid"] = static_cast<long long>(::getpid());
    std::size_t active_jobs = 0;
    {
        std::lock_guard lock(m_job_status_mutex);
        for (const auto& [id, record] : m_job_statuses) {
            (void)id;
            if (record.state == JobState::Prepared || record.state == JobState::Running) {
                ++active_jobs;
            }
        }
    }
    envelope["active_jobs"] = active_jobs;
    envelope["frames_rendered"] = m_render_count.load(std::memory_order_relaxed);
    envelope["total_render_ms"] = m_total_render_ms.load(std::memory_order_relaxed);
    return ipc::Reply{ipc::Status::Ok, envelope.dump()};
}

DaemonService::JobAdmissionResult DaemonService::begin_job_status(std::string_view job_id) {
    if (job_id.empty()) return JobAdmissionResult{JobAdmission::Admitted, {}};
    std::lock_guard lock(m_job_status_mutex);
    const std::string id{job_id};
    const auto [it, inserted] = m_job_statuses.try_emplace(
        id, JobStatusRecord{JobState::Prepared, "prepared", nullptr, 1});
    if (inserted) {
        return JobAdmissionResult{JobAdmission::Admitted, {}, it->second.attempt};
    }
    switch (it->second.state) {
    case JobState::Prepared:
    case JobState::Running:
        return JobAdmissionResult{JobAdmission::Busy,
            "RENDER_JOB duplicate active job_id '" + id +
                "' (state=running); wait for it or retry after it fails",
            it->second.attempt};
    case JobState::Completed:
        // A completed content-addressed job is a CACHE HIT, not an error.
        // The record already holds the successful reply (update_job_status
        // stores reply.message on completion), so the retry can return that
        // exact payload and the caller reuses the certified artifact instead
        // of failing a job that has nothing left to render.
        return JobAdmissionResult{JobAdmission::AlreadyCompleted,
            it->second.message, it->second.attempt};
    case JobState::Failed:
        // The retained entry is the record of the PREVIOUS attempt, not an
        // admission decision. Drop it from the terminal ring and let the
        // retry run; the failure message is preserved in the reply of the
        // call that failed and in the daemon log. The attempt increments so
        // a late terminal update from the old request cannot overwrite the
        // retry's lifecycle record.
        std::erase(m_terminal_job_history, id);
        it->second = JobStatusRecord{JobState::Prepared,
            "retry after failed attempt", nullptr, it->second.attempt + 1};
        return JobAdmissionResult{JobAdmission::Admitted, {}, it->second.attempt};
    }
    return JobAdmissionResult{JobAdmission::Busy,
        "RENDER_JOB duplicate job_id '" + id + "' in an unknown state",
        it->second.attempt};
}

void DaemonService::attach_job_progress(
    std::string_view job_id,
    std::shared_ptr<media::VideoJobExecutionContext> progress,
    std::uint64_t attempt) {
    if (job_id.empty() || !progress) return;
    std::lock_guard lock(m_job_status_mutex);
    const auto it = m_job_statuses.find(job_id);
    if (it == m_job_statuses.end() || it->second.attempt != attempt) return;
    it->second.progress = std::move(progress);
}

void DaemonService::clear_job_progress(
    std::string_view job_id, std::uint64_t attempt) {
    if (job_id.empty()) return;
    std::lock_guard lock(m_job_status_mutex);
    const auto it = m_job_statuses.find(job_id);
    if (it == m_job_statuses.end() || it->second.attempt != attempt) return;
    // Do not extend the execution context past its render: it may still own
    // device credits, and the receipt step deliberately runs after they are
    // released.
    it->second.progress.reset();
}

void DaemonService::update_job_status(
    std::string_view job_id, JobState state, std::string message,
    std::uint64_t attempt) {
    if (job_id.empty()) return;
    std::lock_guard lock(m_job_status_mutex);
    const auto it = m_job_statuses.find(job_id);
    if (it == m_job_statuses.end() || it->second.attempt != attempt) return;
    // A lifecycle transition (Prepared → Running) must not drop the counters
    // the render loop has already published. A terminal state ends the
    // watchdog's interest in them, so it releases the execution context.
    auto progress = std::move(it->second.progress);
    it->second = JobStatusRecord{state, std::move(message),
                                 std::move(progress), attempt};
    if (state != JobState::Completed && state != JobState::Failed) return;
    it->second.progress.reset();
    // A duplicate RENDER_JOB may be attached to this attempt (ticket 21);
    // it replays the terminal record instead of polling or failing.
    m_job_status_cv.notify_all();

    std::erase(m_terminal_job_history, std::string{job_id});
    m_terminal_job_history.emplace_back(job_id);
    while (m_terminal_job_history.size() > kRetainedTerminalJobStatuses) {
        const auto oldest = std::move(m_terminal_job_history.front());
        m_terminal_job_history.pop_front();
        const auto expired = m_job_statuses.find(oldest);
        if (expired != m_job_statuses.end() &&
            (expired->second.state == JobState::Completed ||
             expired->second.state == JobState::Failed)) {
            m_job_statuses.erase(expired);
        }
    }
}

ipc::Reply DaemonService::await_job_terminal(std::string_view job_id,
                                             std::uint64_t attempt) {
    std::unique_lock lock(m_job_status_mutex);
    m_job_status_cv.wait(lock, [&] {
        const auto it = m_job_statuses.find(job_id);
        return it == m_job_statuses.end() ||
               it->second.attempt != attempt ||
               it->second.state == JobState::Completed ||
               it->second.state == JobState::Failed;
    });
    const auto it = m_job_statuses.find(job_id);
    if (it == m_job_statuses.end() || it->second.attempt != attempt) {
        return ipc::Reply{ipc::Status::Error,
            "RENDER_JOB job_id '" + std::string{job_id} +
                "' completed but its status expired"};
    }
    if (it->second.state == JobState::Completed) {
        return ipc::Reply{ipc::Status::Ok, it->second.message};
    }
    return ipc::Reply{ipc::Status::Error, it->second.message};
}

ipc::Reply DaemonService::ipc_get_job_status(const std::string& job_id) {
    if (job_id.empty()) {
        return ipc::Reply{ipc::Status::BadRequest,
                          "GET_JOB_STATUS requires a job_id"};
    }
    std::lock_guard lock(m_job_status_mutex);
    const auto it = m_job_statuses.find(job_id);
    if (it == m_job_statuses.end()) {
        return ipc::Reply{ipc::Status::NotFound,
                          "unknown or expired job_id '" + job_id + "'"};
    }
    const char* state = "unknown";
    switch (it->second.state) {
    case JobState::Prepared: state = "prepared"; break;
    case JobState::Running: state = "running"; break;
    case JobState::Completed: state = "completed"; break;
    case JobState::Failed: state = "failed"; break;
    }
    nlohmann::json body{{"job_id", job_id}, {"state", state},
                        {"message", it->second.message}};
    if (it->second.progress) {
        // Optional on the wire: absent means "this daemon does not report
        // frame milestones", never "zero frames rendered".
        body["frames_done"] = it->second.progress->frames_done.load(
            std::memory_order_relaxed);
        body["frames_total"] = it->second.progress->frames_total.load(
            std::memory_order_relaxed);
    }
    return ipc::Reply{ipc::Status::Ok, body.dump()};
}

} // namespace chronon3d::cli
