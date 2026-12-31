// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_COMMON_PLATFORM_WAIT_PREEMPTOR_H_
#define FLUTTER_COMMON_PLATFORM_WAIT_PREEMPTOR_H_

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <thread>

#include "flutter/fml/closure.h"
#include "flutter/fml/macros.h"
#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/task_runner.h"

namespace flutter {

/// Action to take on a posted platform task when a raster-to-platform wait is
/// preempted because the platform thread entered a blocking wait.
enum class PlatformWaitPreemptionAction {
  /// Cancel the posted platform task if it has not started running yet,
  /// destroying the closure on the calling thread before returning.
  ///
  /// Appropriate for resource-acquisition tasks (such as creating an overlay
  /// view) where the caller will skip work and retry on a subsequent frame.
  kCancelTask,

  /// Leave the posted platform task queued to execute asynchronously once the
  /// platform thread unblocks.
  ///
  /// Appropriate for cleanup tasks (such as destroying overlay surfaces) whose
  /// captures safely outlive the caller (e.g., via shared_ptr).
  ///
  /// Note: once a |kRunAsynchronously| wait has been preempted and the caller
  /// has returned, its closure may later be destroyed by
  /// |fml::TaskSource::ShutDown| while
  /// |fml::MessageLoopTaskQueues::queue_mutex_| is held. Such closures must
  /// therefore be drop-safe and must not re-enter FML task queue APIs from
  /// their destructors — including transitively releasing the last reference to
  /// another |fml::TaskRunner| or |fml::MessageLoopImpl|.
  kRunAsynchronously,
};

/// Result of |TaskRunners::RunOnPlatformThreadWithPreemption|.
enum class PlatformWaitResult {
  /// The task ran to completion on the platform thread (either inline if
  /// already on the platform thread, or asynchronously while waited on).
  kCompleted,

  /// The wait was preempted without waiting for the task to complete (either
  /// because the platform thread entered a blocking wait, or because the
  /// platform task runner destroyed the unexecuted task).
  ///
  /// For |PlatformWaitPreemptionAction::kCancelTask|, the task is guaranteed
  /// never to execute after |kPreempted| is returned, and the closure itself is
  /// always destroyed before returning (on completion, preemption, or task
  /// drop).
  /// For |PlatformWaitPreemptionAction::kRunAsynchronously|, the task remains
  /// queued to run once the platform thread unblocks (unless dropped on
  /// shutdown).
  kPreempted,
};

class PlatformWaitPreemptor;

/// Move-only RAII scope guard that marks the platform thread as blocked in a
/// synchronization wait (for example, waiting on the raster, UI, or IO thread).
///
/// Preemption is level-triggered on active guard depth: while at least one
/// guard is active for a |PlatformWaitPreemptor|, off-thread callers waiting in
/// |TaskRunners::RunOnPlatformThreadWithPreemption| are woken and preempted so
/// the platform thread can make progress without deadlocking. If the platform
/// thread enters and exits a blocking wait before a parked waiter reacquires
/// the preemptor lock, the platform thread is no longer blocked and the waiter
/// may complete normally.
class [[nodiscard]] ScopedPlatformBlockingWait {
 public:
  ScopedPlatformBlockingWait() = default;
  ScopedPlatformBlockingWait(ScopedPlatformBlockingWait&& other) noexcept;
  ScopedPlatformBlockingWait& operator=(
      ScopedPlatformBlockingWait&& other) noexcept;
  ~ScopedPlatformBlockingWait();

  bool IsActive() const { return preemptor_ != nullptr; }

 private:
  friend class PlatformWaitPreemptor;

  explicit ScopedPlatformBlockingWait(
      std::shared_ptr<PlatformWaitPreemptor> preemptor);

  std::shared_ptr<PlatformWaitPreemptor> preemptor_;

  FML_DISALLOW_COPY_AND_ASSIGN(ScopedPlatformBlockingWait);
};

/// Coordinates platform-thread priority over non-platform (typically raster)
/// threads that synchronously post work to and wait on the platform
/// |fml::TaskRunner| via |TaskRunners::RunOnPlatformThreadWithPreemption|.
///
/// Scoped to a |TaskRunners| instance (and shared across copies, including
/// shells spawned via |Shell::Spawn|) rather than modifying global |fml|
/// synchronization primitives.
class PlatformWaitPreemptor
    : public std::enable_shared_from_this<PlatformWaitPreemptor> {
 public:
  static std::shared_ptr<PlatformWaitPreemptor> Create();

  ~PlatformWaitPreemptor();

  /// Enters a platform blocking-wait scope, waking any thread currently parked
  /// waiting on the platform runner (and immediately preempting new waits until
  /// all active scopes exit).
  ///
  /// Must be called on the platform thread. Reentrant (reference-counted).
  [[nodiscard]] ScopedPlatformBlockingWait EnterBlockingWait();

  /// Returns true if at least one |ScopedPlatformBlockingWait| is active.
  bool IsPlatformBlocked() const;

  /// Returns true if at least one off-thread caller is currently parked waiting
  /// for a platform task.
  bool HasActiveWaiters() const;

 private:
  friend class ScopedPlatformBlockingWait;
  friend class TaskRunners;
  struct WaitState;
  class DropGuard;

  PlatformWaitPreemptor();

  /// Runs |task| on |platform_task_runner| and waits for completion, unless
  /// |blocking_wait_depth_ > 0| (preempting the wait and returning
  /// |PlatformWaitResult::kPreempted|).
  ///
  /// If |platform_task_runner->RunsTasksOnCurrentThread()| is true, executes
  /// |task| inline and returns |PlatformWaitResult::kCompleted|.
  ///
  /// If |platform_task_runner| destroys the posted task without running it
  /// (for example, |fml::MessageLoopImpl::PostTask| after termination,
  /// |fml::MessageLoopImpl::DoRun| draining via |DisposeTasks|, or a custom
  /// runner dropping tasks), wakes the caller and returns
  /// |PlatformWaitResult::kPreempted|, destroying |task| on the caller thread
  /// outside |fml::MessageLoopTaskQueues::queue_mutex_|.
  ///
  /// Note: a runner that retains tasks without pumping them — such as an
  /// |fml::MessageLoopImpl| terminated before |Run()| starts, or a |PostTask|
  /// racing |DoRun()|'s |DisposeTasks()| — will not wake the caller until the
  /// queue is disposed or the platform thread enters a blocking wait. Owners
  /// relying on preemption must ensure the platform thread either continues
  /// pumping its loop or holds a |ScopedPlatformBlockingWait| across quiescing.
  /// TODO(https://github.com/flutter/flutter/issues/196508): Close the
  /// pre-existing |fml::MessageLoopImpl::PostTask| vs |DoRun| shutdown race if
  /// wait preemption is ever needed across unguarded platform loop termination.
  [[nodiscard]] PlatformWaitResult RunNowOrPostTaskAndWait(
      const fml::RefPtr<fml::TaskRunner>& platform_task_runner,
      std::unique_ptr<fml::closure> task,
      PlatformWaitPreemptionAction action);

  void BeginBlockingWait();
  void EndBlockingWait();

  // Strict leaf mutex: never acquire another lock, invoke |PostTask|, run user
  // callbacks, destroy user closures, or call |cv_.notify_all()| while holding
  // |mutex_|.
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  size_t blocking_wait_depth_ = 0;
  size_t active_waiter_count_ = 0;
  size_t running_cancellable_tasks_ = 0;
  std::thread::id running_cancellable_task_thread_id_;

  FML_DISALLOW_COPY_AND_ASSIGN(PlatformWaitPreemptor);
};

}  // namespace flutter

#endif  // FLUTTER_COMMON_PLATFORM_WAIT_PREEMPTOR_H_
