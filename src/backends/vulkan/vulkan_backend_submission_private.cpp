// vulkan_backend_submission_private.cpp — VulkanBackend::Impl command buffer
// submission flow (begin, fence waits, timeline submit) and the legacy
// Framebuffer-based composite fallback.

#include "vulkan_backend_impl.hpp"
#include <cstring>
#include <vector>

namespace chronon3d::backends::vulkan {

void VulkanBackend::Impl::wait_for_standalone() {
    if (pending_timeline_value != 0) {
        const auto wait_start = profiling::now();
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX),
              "vkWaitForFences");
        const auto wait_us = static_cast<std::uint64_t>(
            profiling::elapsed_us(wait_start));
        stats.gpu_wait_cpu_us += wait_us;
        ++stats.standalone_wait_count;
        stats.standalone_wait_us += wait_us;
        check(vkResetFences(device, 1, &fence), "vkResetFences");
        pending_timeline_value = 0;
    }
}

void VulkanBackend::Impl::begin_command_buffer() {
    wait_for_standalone();
    const VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    check(vkResetCommandBuffer(command_buffer, 0), "vkResetCommandBuffer");
    check(vkBeginCommandBuffer(command_buffer, &begin), "vkBeginCommandBuffer");
}

void VulkanBackend::Impl::wait_for_pending() {
    wait_for_standalone();
    for (std::size_t i = 0; i < FrameBatchState::kSlotCount; ++i) {
        if (!frame_batch.in_flight[i]) continue;
        const auto wait_start = profiling::now();
        const VkResult wait_result = vkWaitForFences(
            device, 1, &frame_batch.fences[i], VK_TRUE, UINT64_MAX);
        if (wait_result == VK_ERROR_DEVICE_LOST) {
            std::string in_flight_states;
            for (std::size_t s = 0; s < FrameBatchState::kSlotCount; ++s) {
                in_flight_states += s == 0 ? "[" : ",";
                in_flight_states += frame_batch.in_flight[s] ? "1" : "0";
            }
            in_flight_states += "]";
            spdlog::error(
                "[vulkan] DEVICE LOST REPORT phase=wait_for_pending slot={} "
                "in_flight_slots={} pending_timeline={}",
                i, in_flight_states, pending_timeline_value);
        }
        check(wait_result, "vkWaitForFences(frame batch slot)");
        const auto wait_us = static_cast<std::uint64_t>(
            profiling::elapsed_us(wait_start));
        stats.gpu_wait_cpu_us += wait_us;
        ++stats.frame_batch_drain_wait_count;
        stats.frame_batch_drain_wait_us += wait_us;
        check(vkResetFences(device, 1, &frame_batch.fences[i]),
              "vkResetFences(frame batch slot)");
        frame_batch.in_flight[i] = false;
        read_gpu_timestamps(i);
        retire_frame_slot_transient_surfaces(i);
    }
    for (auto& slot : uploads.slots) wait_upload_slot(slot);
}

void VulkanBackend::Impl::wait_for_surface_idle(
    runtime::RenderSurfaceHandle handle) {
    // P1: a recyclable native-import slot only needs the frame-batch slots
    // whose recorded commands referenced that surface.  wait_for_pending()
    // drains all six slots and therefore serializes five frames that are still
    // legitimately in flight; the per-surface mask keeps them running.
    wait_for_standalone();
    const auto slot_mask = surfaces.recording_slot_mask(handle);
    if (slot_mask == 0) return;
    for (std::size_t i = 0; i < FrameBatchState::kSlotCount; ++i) {
        if ((slot_mask & static_cast<std::uint8_t>(1u << i)) == 0) continue;
        if (!frame_batch.in_flight[i]) continue;
        const auto wait_start = profiling::now();
        check(vkWaitForFences(device, 1, &frame_batch.fences[i], VK_TRUE,
                              UINT64_MAX),
              "vkWaitForFences(surface idle)");
        const auto wait_us = static_cast<std::uint64_t>(
            profiling::elapsed_us(wait_start));
        stats.gpu_wait_cpu_us += wait_us;
        stats.frame_slot_wait_us += wait_us;
        ++stats.frame_slot_wait_count;
        check(vkResetFences(device, 1, &frame_batch.fences[i]),
              "vkResetFences(surface idle)");
        frame_batch.in_flight[i] = false;
        read_gpu_timestamps(i);
        retire_frame_slot_transient_surfaces(i);
    }
}

void VulkanBackend::Impl::wait_for_oldest_in_flight_slot() {
    // P3: overflow of the deferred-release queue must buy exactly one retired
    // slot, not a full pipeline drain.  submitted_frame_indices identifies the
    // oldest in-flight submission; ties fall back to the ring index.
    std::size_t oldest = FrameBatchState::kSlotCount;
    std::uint64_t oldest_index = 0;
    bool have_valid_index = false;
    for (std::size_t i = 0; i < FrameBatchState::kSlotCount; ++i) {
        if (!frame_batch.in_flight[i]) continue;
        const bool valid = frame_batch.submitted_frame_valid[i];
        const auto index = frame_batch.submitted_frame_indices[i];
        if (oldest == FrameBatchState::kSlotCount) {
            oldest = i;
            oldest_index = index;
            have_valid_index = valid;
            continue;
        }
        // Prefer a slot with a real frame index over one without; among equals
        // keep the earliest submitted frame.
        if (have_valid_index && valid && index < oldest_index) {
            oldest = i;
            oldest_index = index;
        } else if (!have_valid_index && valid) {
            oldest = i;
            oldest_index = index;
            have_valid_index = true;
        }
    }
    if (oldest == FrameBatchState::kSlotCount) {
        wait_for_standalone();
        return;
    }
    const auto wait_start = profiling::now();
    check(vkWaitForFences(device, 1, &frame_batch.fences[oldest], VK_TRUE,
                          UINT64_MAX),
          "vkWaitForFences(oldest in-flight slot)");
    const auto oldest_wait_us = static_cast<std::uint64_t>(
        profiling::elapsed_us(wait_start));
    stats.gpu_wait_cpu_us += oldest_wait_us;
    stats.frame_slot_wait_us += oldest_wait_us;
    ++stats.frame_slot_wait_count;
    check(vkResetFences(device, 1, &frame_batch.fences[oldest]),
          "vkResetFences(oldest in-flight slot)");
    frame_batch.in_flight[oldest] = false;
    read_gpu_timestamps(oldest);
    retire_frame_slot_transient_surfaces(oldest);
}

std::uint64_t VulkanBackend::Impl::submit(bool wait_for_completion) {
    emit_cuda_surface_releases(command_buffer);
    check(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer");
    const auto signal_value = ++next_timeline_value;
    // HOT-PATH TAX (TICKET-HOTPATH-ZERO-ALLOC-P1): the four vectors below
    // were rebuilt per submit (per frame). They now reuse the Impl-member
    // scratch (submit_wait_semaphores_ etc.), which is safe because Impl
    // methods are serialized on the single submission thread exactly like
    // transient_release_scratch_. Capacity is retained across frames.
    std::vector<VkSemaphore>& wait_semaphores = submit_wait_semaphores_;
    std::vector<VkPipelineStageFlags>& wait_stages = submit_wait_stages_;
    std::vector<VkSemaphore>& signal_semaphores = submit_signal_semaphores_;
    std::vector<std::uint64_t>& wait_values = submit_wait_values_;
    std::vector<std::uint64_t>& signal_values = submit_signal_values_;
    wait_semaphores.clear();
    wait_stages.clear();
    signal_semaphores.clear();
    wait_values.clear();
    signal_values.clear();
    signal_semaphores.push_back(timeline_semaphore);
    signal_values.push_back(signal_value);
    append_pending_upload_wait();
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
    for (const auto physical_slot : surfaces.cuda_ready_surfaces) {
        const auto it = surfaces.physical_surfaces.find(physical_slot);
        if (it == surfaces.physical_surfaces.end()) continue;
        auto& image = it->second.image;
        if (image.cuda_to_vulkan == VK_NULL_HANDLE ||
            image.vulkan_to_cuda == VK_NULL_HANDLE) {
            throw std::runtime_error(
                "[vulkan] CUDA interop semaphores missing for physical slot " +
                std::to_string(physical_slot) +
                " (ready=" + std::to_string(surfaces.cuda_ready_surfaces.contains(physical_slot)) +
                " export_ready=" + std::to_string(surfaces.cuda_export_ready_surfaces.contains(physical_slot)) +
                " exportable=" + std::to_string(image.exportable) +
                " initialized=" + std::to_string(image.initialized) + ")");
        }
        wait_semaphores.push_back(image.cuda_to_vulkan);
        // Reused encoder surfaces can be cleared/copied by transfer before
        // compute; the external ownership acquire covers both stages. Only
        // those two stages ever touch the image in Vulkan, so blocking the
        // whole top-of-pipe (ALL_COMMANDS_BIT) only widened the wait.
        wait_stages.push_back(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                              VK_PIPELINE_STAGE_TRANSFER_BIT);
        wait_values.push_back(image.cuda_timeline
            ? image.interop_generation->cuda_to_vulkan() : 0);
        signal_semaphores.push_back(image.vulkan_to_cuda);
        const auto value = image.cuda_timeline
            ? image.interop_generation->reserve_vulkan_to_cuda_signal() : 0;
        signal_values.push_back(value);
        image.last_vulkan_to_cuda_value = value;
        image.cuda_export_fence_slot.reset();
        image.cuda_export_standalone_fence = true;
    }
    for (const auto physical_slot : surfaces.cuda_export_ready_surfaces) {
        if (surfaces.cuda_ready_surfaces.contains(physical_slot)) continue;
        const auto it = surfaces.physical_surfaces.find(physical_slot);
        if (it == surfaces.physical_surfaces.end()) continue;
        auto& image = it->second.image;
        if (image.cuda_to_vulkan == VK_NULL_HANDLE ||
            image.vulkan_to_cuda == VK_NULL_HANDLE) {
            throw std::runtime_error(
                "[vulkan] CUDA interop semaphores missing for physical slot " +
                std::to_string(physical_slot) +
                " (ready=" + std::to_string(surfaces.cuda_ready_surfaces.contains(physical_slot)) +
                " export_ready=" + std::to_string(surfaces.cuda_export_ready_surfaces.contains(physical_slot)) +
                " exportable=" + std::to_string(image.exportable) +
                " initialized=" + std::to_string(image.initialized) + ")");
        }
        signal_semaphores.push_back(image.vulkan_to_cuda);
        const auto value = image.cuda_timeline
            ? image.interop_generation->reserve_vulkan_to_cuda_signal() : 0;
        signal_values.push_back(value);
        image.last_vulkan_to_cuda_value = value;
        image.cuda_export_fence_slot.reset();
        image.cuda_export_standalone_fence = true;
    }
#endif
    const VkTimelineSemaphoreSubmitInfo timeline_submit{
        VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr,
        static_cast<std::uint32_t>(wait_values.size()), wait_values.data(),
        static_cast<std::uint32_t>(signal_values.size()),
        signal_values.data()};
    const VkSubmitInfo submit_info{
        VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline_submit,
        static_cast<std::uint32_t>(wait_semaphores.size()),
        wait_semaphores.data(), wait_stages.data(), 1, &command_buffer,
        static_cast<std::uint32_t>(signal_semaphores.size()),
        signal_semaphores.data()};
    const auto submit_start = profiling::now();
    check(vkQueueSubmit(queue, 1, &submit_info, fence), "vkQueueSubmit");
    stats.gpu_submit_cpu_us += static_cast<std::uint64_t>(
        profiling::elapsed_us(submit_start));
    ++stats.submissions;
    pending_timeline_value = signal_value;
#ifdef CHRONON3D_ENABLE_CUDA_INTEROP
    // Only an encoder destination is handed off to CUDA by this submit. A
    // `cuda_ready` slot belongs to the decode-import lane: CUDA produced the
    // image and already signalled C2V, so Vulkan is its terminal consumer and
    // ownership must not be transferred back. Marking those slots
    // `export_handed_off` retained one 1080p external image per frame forever:
    // the framebuffer pool releases the import handle at the end of the frame,
    // but no CUDA consumer ever calls `acquire_pending_cuda_surface()` for it,
    // so the lazy prune could never destroy the backing.
    const auto mark_standalone_export = [this](const std::uint64_t physical_slot) {
        const auto it = surfaces.physical_surfaces.find(physical_slot);
        if (it == surfaces.physical_surfaces.end()) return;
        it->second.image.cuda_export_fence_slot.reset();
        it->second.image.cuda_export_standalone_fence = true;
        // The encoder consumer now owns the image as far as Vulkan ordering
        // goes: the lazy prune must retain the slot until it comes back.
        it->second.image.export_handed_off = true;
    };
    for (const auto physical_slot : surfaces.cuda_export_ready_surfaces)
        mark_standalone_export(physical_slot);
    surfaces.cuda_ready_surfaces.clear();
    surfaces.cuda_export_ready_surfaces.clear();
#endif
    if (wait_for_completion) wait_for_pending();
    return signal_value;
}
} // namespace chronon3d::backends::vulkan
