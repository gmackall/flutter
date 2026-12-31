// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_FML_TASK_RUNNER_H_
#define FLUTTER_FML_TASK_RUNNER_H_

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>

#include "flutter/fml/closure.h"
#include "flutter/fml/macros.h"
#include "flutter/fml/memory/ref_counted.h"
#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/message_loop_task_queues.h"
#include "flutter/fml/time/time_point.h"

namespace fml {

class MessageLoopImpl;

/// Result of |TaskRunner::RunNowOrPostTaskAndWaitWithPreemption|.
enum class PreemptibleWaitResult {
  /// The task completed on the target task runner before returning.
  kCompleted,
  /// The wait returned without completing the task, either because the target
  /// task runner's thread entered (or was already in) a blocking
  /// synchronization wait, or because the target message loop terminated and
  /// dropped the task before execution.
  kPreempted,
};

/// Action to take on the posted task if a wait in
/// |TaskRunner::RunNowOrPostTaskAndWaitWithPreemption| is preempted.
enum class PreemptionAction {
  /// If preempted before the target thread begins executing the task, cancel
  /// the task so it will not run later. Once execution has started on the
  /// target thread (or if the target loop drops the task on shutdown and is
  /// destroying the closure), the caller remains blocked until completion so
  /// the closure may safely capture stack variables from the calling frame by
  /// reference.
  ///
  /// CONTRACT: Neither a |kCancelTask| closure nor its destructor (when run on
  /// the target thread) may enter a blocking synchronization wait (enforced
  /// via |FML_CHECK|).
  kCancelTask,
  /// If preempted before the target thread begins executing the task, cancel
  /// the task so it will not run later. If preempted after execution has
  /// already started on the target thread, detach and return |kPreempted|
  /// immediately while the task finishes asynchronously on the target thread.
  ///
  /// Unlike |kCancelTask|, |kCancelIfPending| permits the running closure to
  /// enter blocking synchronization waits on the target thread without
  /// deadlocking or tripping |FML_CHECK|.
  ///
  /// WARNING: Because the task may still be executing (or its closure may still
  /// be destroyed on the target thread) after
  /// |RunNowOrPostTaskAndWaitWithPreemption| returns |kPreempted|, the task
  /// closure MUST NOT capture stack variables from the calling frame by
  /// reference.
  kCancelIfPending,
  /// If preempted, stop waiting on the calling thread immediately, but still
  /// execute the task asynchronously on the target task runner once it
  /// unblocks.
  ///
  /// WARNING: Because the task may execute (or its closure may be destroyed)
  /// after |RunNowOrPostTaskAndWaitWithPreemption| returns |kPreempted|, the
  /// task closure MUST NOT capture stack variables from the calling frame by
  /// reference.
  kRunAsynchronously,
};

/// Coordinates preemption of blocking waits from a non-main/worker thread
/// (such as the raster thread) onto a target MessageLoop-backed task runner
/// (typically the main/platform thread) whenever that target thread enters a
/// blocking synchronization wait.
class TaskRunnerWaitPreemptor {
 public:
  TaskRunnerWaitPreemptor() = default;
  ~TaskRunnerWaitPreemptor() = default;

  void BeginPreemption();

  void EndPreemption();

  bool IsPreempted() const {
    std::lock_guard lock(mutex_);
    return preempt_count_ > 0;
  }

  bool HasWaitersForTesting() const {
    std::lock_guard lock(mutex_);
    return waiting_count_ > 0;
  }

  static std::shared_ptr<TaskRunnerWaitPreemptor> GetCurrentThreadPreemptor();

 private:
  friend class TaskRunner;

  bool IsPreemptedLocked() const { return preempt_count_ > 0; }

  // Strict leaf mutex: never acquire another lock, run user callbacks, destroy
  // user closures, or call cv_.notify_all() while holding mutex_.
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  size_t preempt_count_ = 0;
  size_t waiting_count_ = 0;

  FML_DISALLOW_COPY_AND_ASSIGN(TaskRunnerWaitPreemptor);
};

/// An interface over the ability to schedule tasks on a \p TaskRunner.
class BasicTaskRunner {
 public:
  /// Schedules \p task to be executed on the TaskRunner's associated event
  /// loop.
  virtual void PostTask(const fml::closure& task) = 0;
};

/// The object for scheduling tasks on a \p fml::MessageLoop.
///
/// Typically there is one \p TaskRunner associated with each thread.  When one
/// wants to execute an operation on that thread they post a task to the
/// TaskRunner.
///
/// \see fml::MessageLoop
class TaskRunner : public fml::RefCountedThreadSafe<TaskRunner>,
                   public BasicTaskRunner {
 public:
  virtual ~TaskRunner();

  virtual void PostTask(const fml::closure& task) override;

  virtual void PostTaskForTime(const fml::closure& task,
                               fml::TimePoint target_time);

  /// Schedules a task to be run on the MessageLoop after the time \p delay has
  /// passed.
  /// \note There is latency between when the task is schedule and actually
  /// executed so that the actual execution time is: now + delay +
  /// message_loop_latency, where message_loop_latency is undefined and could be
  /// tens of milliseconds.
  virtual void PostDelayedTask(const fml::closure& task, fml::TimeDelta delay);

  /// Returns \p true when the current executing thread's TaskRunner matches
  /// this instance.
  virtual bool RunsTasksOnCurrentThread();

  /// Returns the unique identifier associated with the TaskRunner.
  /// \see fml::MessageLoopTaskQueues
  ///
  /// Will be TaskQueueId::kInvalid for embedder supplied task runners
  /// that are not associated with a task queue.
  virtual TaskQueueId GetTaskQueueId();

  /// Executes the \p task directly if the TaskRunner \p runner is the
  /// TaskRunner associated with the current executing thread.
  static void RunNowOrPostTask(const fml::RefPtr<fml::TaskRunner>& runner,
                               const fml::closure& task);

  /// Like RunNowOrPostTask, except that if the task can be immediately
  /// executed, an empty task will still be posted to the runner afterwards.
  ///
  /// This is used to ensure that messages posted to Dart from the platform
  /// thread always flush the Dart event loop.
  static void RunNowAndFlushMessages(const fml::RefPtr<fml::TaskRunner>& runner,
                                     const fml::closure& task);

  /// Runs |task| synchronously on |target_task_runner| (inline if already on
  /// |target_task_runner|, or by posting and waiting), UNLESS
  /// |target_task_runner|'s thread is currently in (or enters) a blocking
  /// synchronization wait, in which case the wait is immediately preempted
  /// and returns |PreemptibleWaitResult::kPreempted|.
  ///
  /// Intended for use by non-main threads (such as the raster thread) when
  /// posting a task to and waiting on the main/platform thread. While the
  /// calling thread is blocked waiting for |target_task_runner|, the calling
  /// thread's own |TaskRunnerWaitPreemptor| (if any) is also marked as
  /// preempted so transitive multi-thread wait cycles cannot deadlock.
  ///
  /// Requires a non-null |task| and a |MessageLoop|-backed
  /// |target_task_runner| when posting off-thread (enforced via |FML_CHECK|).
  /// Wait preemption targets |target_task_runner|'s own |MessageLoopImpl| and
  /// does not redirect across dynamically merged/subsumed task queues. If the
  /// target |MessageLoopImpl| terminates and drops the posted task before it
  /// runs, returns |PreemptibleWaitResult::kPreempted| rather than hanging.
  ///
  /// Deadlock freedom relies on blocking waits on |target_task_runner|'s
  /// thread going through instrumented |fml| synchronization primitives
  /// (|WaitableEvent|, |CountDownLatch|, |SyncSwitch|,
  /// |RasterThreadMerger::WaitUntilMerged|, |Thread::Join|) or an explicit
  /// |ScopedTaskRunnerWaitPreemption|.
  ///
  /// CONTRACT: Every caller MUST handle |PreemptibleWaitResult::kPreempted|
  /// and MUST be able to safely continue execution on the calling thread
  /// without the return value or side effects of |task|. When |action| is
  /// |PreemptionAction::kCancelTask|, neither |task| nor its destructor (when
  /// run on the target thread) may enter a blocking synchronization wait
  /// (enforced via |FML_CHECK|).
  [[nodiscard]] static PreemptibleWaitResult
  RunNowOrPostTaskAndWaitWithPreemption(
      const fml::RefPtr<fml::TaskRunner>& target_task_runner,
      fml::closure task,
      PreemptionAction action = PreemptionAction::kCancelTask);

  /// Returns true if this task runner's thread is currently inside a
  /// |ScopedTaskRunnerWaitPreemption| wait.
  bool IsPreempted() const {
    return wait_preemptor_ && wait_preemptor_->IsPreempted();
  }

  const std::shared_ptr<TaskRunnerWaitPreemptor>& GetWaitPreemptorForTesting()
      const {
    return wait_preemptor_;
  }

 protected:
  explicit TaskRunner(fml::RefPtr<MessageLoopImpl> loop);

 private:
  fml::RefPtr<MessageLoopImpl> loop_;
  std::shared_ptr<TaskRunnerWaitPreemptor> wait_preemptor_;

  FML_FRIEND_MAKE_REF_COUNTED(TaskRunner);
  FML_FRIEND_REF_COUNTED_THREAD_SAFE(TaskRunner);
  FML_DISALLOW_COPY_AND_ASSIGN(TaskRunner);
};

/// RAII scope guard that marks the current thread's (or a specified)
/// |TaskRunnerWaitPreemptor| as currently in a blocking synchronization wait,
/// preempting any synchronous wait targeting that task runner via
/// |TaskRunner::RunNowOrPostTaskAndWaitWithPreemption|.
class ScopedTaskRunnerWaitPreemption {
 public:
  ScopedTaskRunnerWaitPreemption()
      : ScopedTaskRunnerWaitPreemption(
            TaskRunnerWaitPreemptor::GetCurrentThreadPreemptor()) {}

  explicit ScopedTaskRunnerWaitPreemption(
      std::shared_ptr<TaskRunnerWaitPreemptor> preemptor)
      : preemptor_(std::move(preemptor)) {
    if (preemptor_) {
      preemptor_->BeginPreemption();
    }
  }

  ~ScopedTaskRunnerWaitPreemption() {
    if (preemptor_) {
      preemptor_->EndPreemption();
    }
  }

 private:
  std::shared_ptr<TaskRunnerWaitPreemptor> preemptor_;

  FML_DISALLOW_COPY_AND_ASSIGN(ScopedTaskRunnerWaitPreemption);
};

}  // namespace fml

#endif  // FLUTTER_FML_TASK_RUNNER_H_
