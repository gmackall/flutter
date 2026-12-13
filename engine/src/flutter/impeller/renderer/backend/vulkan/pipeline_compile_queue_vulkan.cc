// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/pipeline_compile_queue_vulkan.h"

#include <iterator>

#include "flutter/fml/build_config.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"

#ifdef FML_OS_ANDROID
#include <cerrno>
#include <sys/resource.h>
#endif  // FML_OS_ANDROID

namespace impeller {

namespace {

enum class Wave2WorkerSchedulingMode {
  kDefault,
  kColdPreFirstFrame,
  kColdPostFirstFrame,
};

class ScopedWave2WorkerScheduling {
 public:
  explicit ScopedWave2WorkerScheduling(Wave2WorkerSchedulingMode mode)
      : mode_(mode) {
    if (mode_ == Wave2WorkerSchedulingMode::kDefault) {
      return;
    }
#ifdef FML_OS_ANDROID
    if (mode_ == Wave2WorkerSchedulingMode::kColdPreFirstFrame) {
      fml::RequestAffinity(fml::CpuAffinity::kEfficiency);
      errno = 0;
      const int prev_nice = ::getpriority(PRIO_PROCESS, 0);
      if (errno == 0 && prev_nice >= -20 && prev_nice < 10 &&
          CanRestoreNice(prev_nice)) {
        if (::setpriority(PRIO_PROCESS, 0, 10) == 0) {
          previous_nice_ = prev_nice;
          lowered_nice_ = true;
        }
      }
    } else if (mode_ == Wave2WorkerSchedulingMode::kColdPostFirstFrame) {
      // Allow post-first-frame cold Wave-2 compiles to use big+mid cores so
      // all remaining shaders finish warming in ~140 ms (before first user
      // interaction), then restore io.worker's kNotPerformance affinity.
      fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
    }
#endif  // FML_OS_ANDROID
  }

  ~ScopedWave2WorkerScheduling() {
    if (mode_ == Wave2WorkerSchedulingMode::kDefault) {
      return;
    }
#ifdef FML_OS_ANDROID
    if (lowered_nice_) {
      ::setpriority(PRIO_PROCESS, 0, previous_nice_);
    }
    fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
#endif  // FML_OS_ANDROID
  }

 private:
#ifdef FML_OS_ANDROID
  static bool CanRestoreNice(int target_nice) {
    static const rlim_t kNiceLimit = []() -> rlim_t {
      struct rlimit rl {};
      return ::getrlimit(RLIMIT_NICE, &rl) == 0 ? rl.rlim_cur : 0u;
    }();
    return kNiceLimit >= static_cast<rlim_t>(20 - target_nice);
  }

  int previous_nice_ = 0;
  bool lowered_nice_ = false;
#endif  // FML_OS_ANDROID
  const Wave2WorkerSchedulingMode mode_ = Wave2WorkerSchedulingMode::kDefault;
};

}  // namespace

std::shared_ptr<PipelineCompileQueueVulkan> PipelineCompileQueueVulkan::Create(
    std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
    fml::closure on_all_jobs_drained,
    bool gate_normal_priority_until_released,
    bool cold_cache) {
  if (!worker_task_runner) {
    return nullptr;
  }
  return std::shared_ptr<PipelineCompileQueueVulkan>(
      new PipelineCompileQueueVulkan(std::move(worker_task_runner),
                                     std::move(on_all_jobs_drained),
                                     gate_normal_priority_until_released,
                                     cold_cache));
}

PipelineCompileQueueVulkan::PipelineCompileQueueVulkan(
    std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
    fml::closure on_all_jobs_drained,
    bool gate_normal_priority_until_released,
    bool cold_cache)
    : worker_task_runner_(std::move(worker_task_runner)),
      on_all_jobs_drained_(std::move(on_all_jobs_drained)),
      cold_cache_(cold_cache),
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
  bool should_post = false;
  {
    Lock lock(mutex_);
    // If already queued at low priority, promote it to high priority.
    auto normal_it = normal_priority_jobs_.find(desc);
    if (normal_it != normal_priority_jobs_.end()) {
      normal_priority_jobs_.erase(normal_it);
    }
    inserted = high_priority_jobs_.insert({desc, job}).second;
    should_post = inserted && !warmup_barrier_active_;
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

  if (should_post) {
    worker_task_runner_->PostTask([weak_queue = weak_from_this()]() {
      if (auto queue = weak_queue.lock()) {
        queue->DrainOneHighPriorityJob();
      }
    });
  }
  return true;
}

void PipelineCompileQueueVulkan::DrainOneHighPriorityJob() {
  fml::closure job;
  size_t drainers_to_post = 0u;
  {
    Lock lock(mutex_);
    if (warmup_barrier_active_) {
      return;
    }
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
  while (true) {
    fml::closure job;
    bool notify_drained = false;
    Wave2WorkerSchedulingMode scheduling_mode =
        Wave2WorkerSchedulingMode::kDefault;
    bool yield_after_job = false;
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
        // When cold-caching before Frame 1 on the throttled efficiency lane,
        // pop from the tail of Wave 2 (rare filter/blend pipelines) so common
        // head-of-Wave-2 pipelines such as kTexture (used by Opacity/saveLayer/
        // ShaderMask and Frame-2 images) remain queued where 1.raster can steal
        // them immediately via PerformJobEagerly() instead of waiting behind a
        // little-core nice +10 compile — and then compile first at full speed
        // as soon as Frame 1 promotes Wave 2.
        const bool use_cold_pre_first_frame = cold_cache_ && !post_first_frame_;
        auto it = use_cold_pre_first_frame
                      ? std::prev(normal_priority_jobs_.end())
                      : normal_priority_jobs_.begin();
        job = std::move(it->second);
        normal_priority_jobs_.erase(it);
        if (cold_cache_) {
          if (use_cold_pre_first_frame) {
            scheduling_mode = Wave2WorkerSchedulingMode::kColdPreFirstFrame;
            yield_after_job = true;
          } else {
            scheduling_mode = Wave2WorkerSchedulingMode::kColdPostFirstFrame;
          }
        }
      }
    }
    if (!job) {
      if (notify_drained && on_all_jobs_drained_) {
        on_all_jobs_drained_();
      }
      return;
    }
    {
      ScopedWave2WorkerScheduling scheduling(scheduling_mode);
      job();
    }
    if (yield_after_job) {
      bool should_continue = false;
      bool should_repost = false;
      {
        Lock lock(mutex_);
        if (post_first_frame_) {
          // Frame 1 presented while this job ran; continue draining at full
          // post-first-frame speed without an extra repost hop.
          should_continue = true;
        } else if (high_priority_jobs_.empty() &&
                   high_priority_in_flight_ == 0u &&
                   !normal_priority_jobs_.empty() &&
                   normal_priority_in_flight_ <=
                       EffectiveMaxNormalPriorityConcurrencyLocked()) {
          // Keep our in-flight slot and yield to the tail of worker_task_runner_
          // so swapchain/texture prewarm tasks never queue behind Wave 2.
          should_repost = true;
        } else {
          --normal_priority_in_flight_;
          if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u &&
              normal_priority_jobs_.empty() &&
              normal_priority_in_flight_ == 0u) {
            notify_drained = true;
          }
        }
      }
      if (should_continue) {
        continue;
      }
      if (should_repost) {
        PostNormalPriorityDrainers(1u);
        return;
      }
      if (notify_drained && on_all_jobs_drained_) {
        on_all_jobs_drained_();
      }
      return;
    }
  }
}

size_t PipelineCompileQueueVulkan::EffectiveMaxNormalPriorityConcurrencyLocked()
    const {
  if (!post_first_frame_) {
    return cold_cache_ ? kColdPreFirstFrameNormalConcurrency
                       : kWarmPreFirstFrameNormalConcurrency;
  }
  return kMaxNormalPriorityConcurrency;
}

size_t PipelineCompileQueueVulkan::ClaimNormalPriorityDrainersLocked() {
  const size_t max_concurrency = EffectiveMaxNormalPriorityConcurrencyLocked();
  if (warmup_barrier_active_ || !normal_priority_released_ ||
      normal_priority_in_flight_ >= max_concurrency ||
      normal_priority_jobs_.empty()) {
    return 0u;
  }
  const size_t available = max_concurrency - normal_priority_in_flight_;
  const size_t count = std::min(available, normal_priority_jobs_.size());
  normal_priority_in_flight_ += count;
  return count;
}

void PipelineCompileQueueVulkan::ReleaseNormalPriorityJobs() {
  size_t drainers_to_post = 0u;
  bool notify_drained = false;
  {
    Lock lock(mutex_);
    if (normal_priority_released_ && post_first_frame_) {
      return;
    }
    const bool was_released = normal_priority_released_;
    normal_priority_released_ = true;
    post_first_frame_ = true;
    if (high_priority_jobs_.empty() && high_priority_in_flight_ == 0u) {
      if (!normal_priority_jobs_.empty()) {
        drainers_to_post = ClaimNormalPriorityDrainersLocked();
      } else if (!was_released && normal_priority_in_flight_ == 0u) {
        notify_drained = true;
      }
    }
  }
  PostNormalPriorityDrainers(drainers_to_post);
  if (notify_drained && on_all_jobs_drained_) {
    on_all_jobs_drained_();
  }
}

void PipelineCompileQueueVulkan::SetWarmupBarrier() {
  Lock lock(mutex_);
  warmup_barrier_active_ = true;
}

void PipelineCompileQueueVulkan::ReleaseWarmupBarrier() {
  size_t high_to_post = 0u;
  size_t normal_to_post = 0u;
  {
    Lock lock(mutex_);
    if (!warmup_barrier_active_) {
      return;
    }
    warmup_barrier_active_ = false;
    high_to_post = high_priority_jobs_.size();
    if (high_to_post == 0u && high_priority_in_flight_ == 0u) {
      normal_to_post = ClaimNormalPriorityDrainersLocked();
    }
  }
  for (size_t i = 0; i < high_to_post; ++i) {
    worker_task_runner_->PostTask([weak_queue = weak_from_this()]() {
      if (auto queue = weak_queue.lock()) {
        queue->DrainOneHighPriorityJob();
      }
    });
  }
  PostNormalPriorityDrainers(normal_to_post);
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
