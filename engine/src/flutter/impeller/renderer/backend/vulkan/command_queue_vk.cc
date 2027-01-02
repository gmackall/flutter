// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "third_party/abseil-cpp/absl/status/status.h"

#include "impeller/renderer/backend/vulkan/command_queue_vk.h"

#include "flutter/fml/build_config.h"
#include "flutter/fml/trace_event.h"
#include "impeller/base/validation.h"
#include "impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"
#include "impeller/renderer/backend/vulkan/external_frame_sync_vk.h"
#include "impeller/renderer/backend/vulkan/fence_waiter_vk.h"
#include "impeller/renderer/backend/vulkan/tracked_objects_vk.h"
#include "impeller/renderer/command_buffer.h"

namespace impeller {

CommandQueueVK::CommandQueueVK(const std::weak_ptr<ContextVK>& context)
    : context_(context) {}

CommandQueueVK::~CommandQueueVK() = default;

absl::Status CommandQueueVK::Submit(
    const std::vector<std::shared_ptr<CommandBuffer>>& buffers,
    const CompletionCallback& completion_callback) {
  TRACE_EVENT0("impeller", "CommandQueueVK::Submit");
  if (buffers.empty()) {
    return absl::Status(absl::StatusCode::kInvalidArgument,
                        "No command buffers provided.");
  }
  // Success or failure, you only get to submit once.
  fml::ScopedCleanupClosure reset([&]() {
    if (completion_callback) {
      completion_callback(CommandBuffer::Status::kError);
    }
  });

  std::vector<vk::CommandBuffer> vk_buffers;
  std::vector<std::shared_ptr<TrackedObjectsVK>> tracked_objects;
  vk_buffers.reserve(buffers.size());
  tracked_objects.reserve(buffers.size());
  for (const std::shared_ptr<CommandBuffer>& buffer : buffers) {
    CommandBufferVK& command_buffer = CommandBufferVK::Cast(*buffer);
    if (!command_buffer.EndCommandBuffer()) {
      return absl::Status(absl::StatusCode::kCancelled,
                          "Failed to end command buffer.");
    }
    vk_buffers.push_back(command_buffer.GetCommandBuffer());
    tracked_objects.push_back(std::move(command_buffer.tracked_objects_));
  }

  auto context = context_.lock();
  if (!context) {
    VALIDATION_LOG << "Device lost.";
    return absl::Status(absl::StatusCode::kCancelled, "Device lost.");
  }
  auto [fence_result, fence] = context->GetDevice().createFenceUnique({});
  if (fence_result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Failed to create fence: " << vk::to_string(fence_result);
    return absl::Status(absl::StatusCode::kCancelled,
                        "Failed to create fence.");
  }

  // Optional Pattern F external sync_file wait fences (e.g. offscreen passes
  // sampling a Sink-2 AImageReader AHardwareBuffer).
  std::vector<vk::Semaphore> wait_semaphores_raw;
  std::vector<vk::PipelineStageFlags> wait_stages;
  auto wait_semaphores =
      std::make_shared<std::vector<vk::UniqueSemaphore>>();
  std::vector<std::shared_ptr<void>> external_resources;
  if (ExternalFrameSyncVK::HasAny()) {
    std::vector<fml::UniqueFD> wait_fds;
    ExternalFrameSyncVK::Dup(context.get(), wait_fds, external_resources);
#if FML_OS_ANDROID
    for (auto& fd : wait_fds) {
      if (!fd.is_valid()) {
        continue;
      }
      auto [sem_res, sem] = context->GetDevice().createSemaphoreUnique({});
      if (sem_res != vk::Result::eSuccess) {
        continue;
      }
      vk::ImportSemaphoreFdInfoKHR import_info;
      import_info.semaphore = *sem;
      import_info.fd = fd.get();
      import_info.handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd;
      import_info.flags = vk::SemaphoreImportFlagBitsKHR::eTemporary;
      if (context->GetDevice().importSemaphoreFdKHR(import_info) ==
          vk::Result::eSuccess) {
        [[maybe_unused]] int released = fd.release();
        wait_semaphores_raw.push_back(*sem);
        wait_stages.push_back(vk::PipelineStageFlagBits::eFragmentShader |
                              vk::PipelineStageFlagBits::eTransfer);
        wait_semaphores->push_back(std::move(sem));
      }
    }
#endif
  }

  // This will be called immediately by FenceWaiterVK::AddFence.
  auto submit_callback = [&context, &vk_buffers, &wait_semaphores_raw,
                          &wait_stages](vk::Fence submit_fence) {
    vk::SubmitInfo submit_info;
    submit_info.setCommandBuffers(vk_buffers);
    if (!wait_semaphores_raw.empty()) {
      submit_info.setWaitSemaphores(wait_semaphores_raw);
      submit_info.setWaitDstStageMask(wait_stages);
    }
    auto status =
        context->GetGraphicsQueue()->Submit(submit_info, submit_fence);
    if (status != vk::Result::eSuccess) {
      std::string submit_error =
          "Failed to submit command: " + vk::to_string(status);
      VALIDATION_LOG << submit_error;
      return absl::Status(absl::StatusCode::kCancelled, submit_error);
    }
    return absl::OkStatus();
  };

  std::shared_ptr<GpuSubmissionTracker> tracker =
      context->GetMutableSubmissionTracker();
  uint64_t submission_id = tracker->RecordSubmission();

  // This will be called later when the command completes.
  auto fence_complete_callback =
      [completion_callback, tracker, submission_id,
       tracked_objects = std::move(tracked_objects),
       wait_semaphores = std::move(wait_semaphores),
       external_resources = std::move(external_resources)]() mutable {
        // Ensure tracked objects are destructed before calling any final
        // callbacks.
        tracked_objects.clear();
        wait_semaphores.reset();
        external_resources.clear();
        tracker->RecordCompletion(submission_id);
        if (completion_callback) {
          completion_callback(CommandBuffer::Status::kCompleted);
        }
      };

  // Submit will proceed, call callback with true when it is done and do not
  // call when `reset` is collected.
  auto fence_status = context->GetFenceWaiter()->AddFence(
      std::move(fence), submit_callback, std::move(fence_complete_callback));
  if (!fence_status.ok()) {
    tracker->RecordCompletion(submission_id);
    return fence_status;
  }
  reset.Release();
  return absl::OkStatus();
}

CommandQueue::SubmitResult CommandQueueVK::SubmitWithReceipt(
    const std::shared_ptr<CommandBuffer>& buffer,
    const CompletionCallback& completion_callback) {
  return {
      .status = Submit({buffer}, completion_callback),
  };
}

}  // namespace impeller
