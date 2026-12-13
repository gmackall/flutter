// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_COMPILE_QUEUE_VULKAN_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_COMPILE_QUEUE_VULKAN_H_

#include <memory>

#include "flutter/fml/closure.h"
#include "flutter/fml/task_runner.h"
#include "impeller/base/comparable.h"
#include "impeller/base/thread.h"
#include "impeller/renderer/pipeline_descriptor.h"
#include "third_party/abseil-cpp/absl/container/linked_hash_map.h"

namespace impeller {

//------------------------------------------------------------------------------
/// @brief      A task queue designed for managing compilation of pipeline state
///             objects for Vulkan backend.
///
///             Every job added to the queue posts a task to the (typically
///             concurrent) worker task runner, so compile jobs may run in
///             parallel. Each task performs the oldest pending job at the time
///             it runs.
///
class PipelineCompileQueueVulkan final
    : public std::enable_shared_from_this<PipelineCompileQueueVulkan> {
 public:
  static std::shared_ptr<PipelineCompileQueueVulkan> Create(
      std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
      fml::closure on_all_jobs_drained = nullptr,
      bool gate_normal_priority_until_released = false,
      bool cold_cache = false);

  ~PipelineCompileQueueVulkan();

  PipelineCompileQueueVulkan(const PipelineCompileQueueVulkan&) = delete;

  PipelineCompileQueueVulkan& operator=(const PipelineCompileQueueVulkan&) =
      delete;

  //----------------------------------------------------------------------------
  /// @brief      Post a compile job for the specified descriptor.
  ///
  /// @param[in]  desc          The description
  /// @param[in]  job           The job
  /// @param[in]  low_priority  When true, compiles eagerly in Wave 2 right
  ///                           after all high-priority (Wave 1) jobs finish,
  ///                           using bounded background concurrency so Wave 1
  ///                           and first-frame rasterization are never starved.
  ///
  /// @return     If the job was successfully posted to the worker task runner.
  ///
  bool PostJobForDescriptor(const PipelineDescriptor& desc,
                            const fml::closure& job,
                            bool low_priority = false);

  //----------------------------------------------------------------------------
  /// @brief      If the task has not yet been done, perform it eagerly on the
  ///             calling thread. This can be used in lieu of an idle wait for
  ///             the task completion on the calling thread.
  ///
  /// @param[in]  desc  The description
  ///
  void PerformJobEagerly(const PipelineDescriptor& desc);

  //----------------------------------------------------------------------------
  /// @brief      Releases gated normal-priority (Wave 2) jobs so they drain
  ///             concurrently once high-priority jobs finish.
  ///
  void ReleaseNormalPriorityJobs();

  //----------------------------------------------------------------------------
  /// @brief      Holds asynchronous worker dispatch of queued compile jobs
  ///             until |ReleaseWarmupBarrier| is called (for example, while the
  ///             default compatible render pass is warming), preventing sibling
  ///             workers from parking behind the in-flight render pass creation.
  ///             Synchronous |PerformJobEagerly| bypasses this barrier.
  ///
  void SetWarmupBarrier();

  //----------------------------------------------------------------------------
  /// @brief      Releases the warmup barrier set by |SetWarmupBarrier| and
  ///             dispatches any queued jobs onto the worker task runner.
  ///
  void ReleaseWarmupBarrier();

 private:
  using JobMap = absl::linked_hash_map<PipelineDescriptor,
                                       fml::closure,
                                       ComparableHash<PipelineDescriptor>,
                                       ComparableEqual<PipelineDescriptor>>;

  static constexpr size_t kMaxNormalPriorityConcurrency = 4u;
  static constexpr size_t kWarmPreFirstFrameNormalConcurrency = 2u;
  static constexpr size_t kColdPreFirstFrameNormalConcurrency = 1u;

  explicit PipelineCompileQueueVulkan(
      std::shared_ptr<fml::BasicTaskRunner> worker_task_runner,
      fml::closure on_all_jobs_drained,
      bool gate_normal_priority_until_released,
      bool cold_cache);

  void DrainOneHighPriorityJob();
  void DrainNormalPriorityJobs();
  size_t EffectiveMaxNormalPriorityConcurrencyLocked() const
      IPLR_REQUIRES(mutex_);
  size_t ClaimNormalPriorityDrainersLocked() IPLR_REQUIRES(mutex_);
  void PostNormalPriorityDrainers(size_t count);

  /// Removes and returns the next pending job (high priority first), or null.
  fml::closure TakeNextJob();

  std::shared_ptr<fml::BasicTaskRunner> worker_task_runner_;
  fml::closure on_all_jobs_drained_;
  const bool cold_cache_ = false;
  Mutex mutex_;
  JobMap high_priority_jobs_ IPLR_GUARDED_BY(mutex_);
  JobMap normal_priority_jobs_ IPLR_GUARDED_BY(mutex_);
  size_t high_priority_in_flight_ IPLR_GUARDED_BY(mutex_) = 0;
  size_t normal_priority_in_flight_ IPLR_GUARDED_BY(mutex_) = 0;
  size_t priorities_elevated_ IPLR_GUARDED_BY(mutex_) = 0;
  bool normal_priority_released_ IPLR_GUARDED_BY(mutex_) = true;
  bool post_first_frame_ IPLR_GUARDED_BY(mutex_) = false;
  bool warmup_barrier_active_ IPLR_GUARDED_BY(mutex_) = false;
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_COMPILE_QUEUE_VULKAN_H_
