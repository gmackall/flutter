// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/pipeline_compile_queue_vulkan.h"

#include "flutter/fml/closure.h"
#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"

namespace impeller {

std::shared_ptr<PipelineCompileQueueVulkan> PipelineCompileQueueVulkan::Create(
    std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
    fml::closure on_all_jobs_drained,
    bool gate_normal_priority_until_released) {
  if (!worker_task_runner) {
    return nullptr;
  }
  return std::shared_ptr<PipelineCompileQueueVulkan>(
      new PipelineCompileQueueVulkan(std::move(worker_task_runner),
                                     std::move(on_all_jobs_drained),
                                     gate_normal_priority_until_released));
}

PipelineCompileQueueVulkan::PipelineCompileQueueVulkan(
    std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
    fml::closure on_all_jobs_drained,
    bool gate_normal_priority_until_released)
    : worker_task_runner_(std::move(worker_task_runner)),
      on_all_jobs_drained_(std::move(on_all_jobs_drained)),
      normal_priority_released_(!gate_normal_priority_until_released) {}

PipelineCompileQueueVulkan::~PipelineCompileQueueVulkan() {
  // Flush any jobs still pending. Tasks already posted to the worker only hold
  // a weak reference to the queue and become no-ops.
  while (auto job = TakeNextJob()) {
    job();
  }
}

bool PipelineCompileQueueVulkan::PostJobForDescriptor(
    const PipelineDescriptor& desc,
    const fml::closure& job,
    bool low_priority) {
  if (!job) {
    return false;
  }

  if (low_priority) {
    size_t drainers_to_post = 0u;
    {
      Lock lock(mutex_);
      if (high_priority_jobs_.find(desc) != high_priority_jobs_.end() ||
          normal_priority_jobs_.find(desc) != normal_priority_jobs_.end()) {
        return true;
      }
      normal_priority_jobs_.insert({desc, job});
      if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      }
    }
    PostNormalPriorityDrainers(drainers_to_post);
    return true;
  }

  bool inserted = false;
  {
    Lock lock(mutex_);
    // If already queued at low priority, promote it to high priority.
    auto normal_it = normal_priority_jobs_.find(desc);
    if (normal_it != normal_priority_jobs_.end()) {
      normal_priority_jobs_.erase(normal_it);
    }
    inserted = high_priority_jobs_.insert({desc, job}).second;
  }

  if (!inserted) {
    // This bit is being extremely conservative. If insertion did not take
    // place, someone gave the compile queue a job for the same description.
    // This is highly unusual but technically not impossible. Just run the job
    // eagerly.
    FML_LOG(WARNING) << "Got multiple compile jobs for the same descriptor. "
                        "Running eagerly.";
    worker_task_runner_->PostTask(job);
    return true;
  }

  worker_task_runner_->PostTask([weak_queue = weak_from_this()]() {
    if (auto queue = weak_queue.lock()) {
      queue->DrainOneHighPriorityJob();
    }
  });
  return true;
}

void PipelineCompileQueueVulkan::DrainOneHighPriorityJob() {
  fml::closure job;
  size_t drainers_to_post = 0u;
  {
    Lock lock(mutex_);
    if (high_priority_jobs_.empty()) {
      if (high_priority_in_flight_ == 0u && !normal_priority_jobs_.empty()) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      }
    } else {
      auto it = high_priority_jobs_.begin();
      job = std::move(it->second);
      high_priority_jobs_.erase(it);
      ++high_priority_in_flight_;
    }
  }
  if (!job) {
    PostNormalPriorityDrainers(drainers_to_post);
    return;
  }

  job();

  bool notify_drained = false;
  {
    Lock lock(mutex_);
    --high_priority_in_flight_;
    if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u) {
      if (!normal_priority_jobs_.empty()) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      } else if (normal_priority_in_flight_ == 0u) {
        notify_drained = true;
      }
    }
  }
  PostNormalPriorityDrainers(drainers_to_post);
  if (notify_drained && on_all_jobs_drained_) {
    on_all_jobs_drained_();
  }
}

void PipelineCompileQueueVulkan::DrainNormalPriorityJobs() {
  // Temporarily allow post-first-frame Wave-2 compilation to run on big+mid
  // cores so cold shader caches finish warming all remaining Impeller shaders
  // in ~140 ms (well before first user interaction), then restore io.worker's
  // default non-performance affinity on exit.
  fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
  fml::ScopedCleanupClosure restore_affinity([]() {
    fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
  });
  while (true) {
    fml::closure job;
    bool notify_drained = false;
    {
      Lock lock(mutex_);
      // Yield immediately if new high-priority work arrived; it will re-wake
      // normal-priority drainers when finished.
      if (!high_priority_jobs_.empty() || normal_priority_jobs_.empty()) {
        --normal_priority_in_flight_;
        if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u &&
            normal_priority_jobs_.empty() && normal_priority_in_flight_ == 0u) {
          notify_drained = true;
        }
      } else {
        auto it = normal_priority_jobs_.begin();
        job = std::move(it->second);
        normal_priority_jobs_.erase(it);
      }
    }
    if (!job) {
      if (notify_drained && on_all_jobs_drained_) {
        on_all_jobs_drained_();
      }
      return;
    }
    job();
  }
}

size_t PipelineCompileQueueVulkan::ClaimNormalPriorityDrainersLocked() {
  if (!normal_priority_released_ ||
      normal_priority_in_flight_ >= kMaxNormalPriorityConcurrency ||
      normal_priority_jobs_.empty()) {
    return 0u;
  }
  const size_t available =
      kMaxNormalPriorityConcurrency - normal_priority_in_flight_;
  const size_t count = std::min(available, normal_priority_jobs_.size());
  normal_priority_in_flight_ += count;
  return count;
}

void PipelineCompileQueueVulkan::ReleaseNormalPriorityJobs() {
  size_t drainers_to_post = 0u;
  bool notify_drained = false;
  {
    Lock lock(mutex_);
    if (normal_priority_released_) {
      return;
    }
    normal_priority_released_ = true;
    if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u) {
      if (!normal_priority_jobs_.empty()) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      } else if (normal_priority_in_flight_ == 0u) {
        notify_drained = true;
      }
    }
  }
  PostNormalPriorityDrainers(drainers_to_post);
  if (notify_drained && on_all_jobs_drained_) {
    on_all_jobs_drained_();
  }
}

void PipelineCompileQueueVulkan::PostNormalPriorityDrainers(size_t count) {
  for (size_t i = 0; i < count; ++i) {
    worker_task_runner_->PostTask([weak_queue = weak_from_this()]() {
      if (auto queue = weak_queue.lock()) {
        queue->DrainNormalPriorityJobs();
      }
    });
  }
}

void PipelineCompileQueueVulkan::PerformJobEagerly(
    const PipelineDescriptor& desc) {
  fml::closure job;
  {
    Lock lock(mutex_);
    auto found = high_priority_jobs_.find(desc);
    if (found != high_priority_jobs_.end()) {
      job = std::move(found->second);
      high_priority_jobs_.erase(found);
    } else {
      auto normal_found = normal_priority_jobs_.find(desc);
      if (normal_found == normal_priority_jobs_.end()) {
        return;
      }
      job = std::move(normal_found->second);
      normal_priority_jobs_.erase(normal_found);
    }
    // The pipeline compile job was somewhere in the task queue. However, a
    // rendering operation needed the job to be done ASAP. Instead of waiting
    // for the pipeline compile queue to eventually get to finishing job, the
    // thread waiting on the job just decided to take the job from the queue and
    // do it itself. If there were jobs ahead of this one, it means that they
    // were mis-prioritized. This counter dumps the number of job
    // re-prioritizations.
    priorities_elevated_++;
    FML_TRACE_COUNTER("impeller", "PipelineCompileQueue",
                      reinterpret_cast<int64_t>(this),  // Trace Counter ID
                      "PrioritiesElevated", priorities_elevated_);
  }
  job();

  size_t drainers_to_post = 0u;
  bool notify_drained = false;
  {
    Lock lock(mutex_);
    if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u) {
      if (!normal_priority_jobs_.empty()) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      } else if (normal_priority_in_flight_ == 0u) {
        notify_drained = true;
      }
    }
  }
  PostNormalPriorityDrainers(drainers_to_post);
  if (notify_drained && on_all_jobs_drained_) {
    on_all_jobs_drained_();
  }
}

fml::closure PipelineCompileQueueVulkan::TakeNextJob() {
  Lock lock(mutex_);
  if (!high_priority_jobs_.empty()) {
    auto it = high_priority_jobs_.begin();
    auto job = std::move(it->second);
    high_priority_jobs_.erase(it);
    return job;
  }
  if (!normal_priority_jobs_.empty()) {
    auto it = normal_priority_jobs_.begin();
    auto job = std::move(it->second);
    normal_priority_jobs_.erase(it);
    return job;
  }
  return nullptr;
}

}  // namespace impeller
