// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include "flutter/fml/task_runner.h"
#include "flutter/fml/memory/task_runner_checker.h"

#include <thread>
#include <utility>

#include "flutter/fml/logging.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_impl.h"
#include "flutter/fml/message_loop_task_queues.h"

namespace fml {

namespace {

// Tracks whether the current thread is actively executing (or dropping) a
// PreemptionAction::kCancelTask closure inside
// RunNowOrPostTaskAndWaitWithPreemption.
thread_local size_t tls_cancelable_preemptible_task_depth = 0;

class ScopedCancelablePreemptibleTaskGuard {
 public:
  explicit ScopedCancelablePreemptibleTaskGuard(bool active) : active_(active) {
    if (active_) {
      ++tls_cancelable_preemptible_task_depth;
    }
  }

  ~ScopedCancelablePreemptibleTaskGuard() {
    if (active_) {
      --tls_cancelable_preemptible_task_depth;
    }
  }

 private:
  const bool active_;
};

// State machine for RunNowOrPostTaskAndWaitWithPreemption (all transitions
// serialized under target_preemptor->mutex_):
// - The target thread transitions kPending -> kRunning -> kDone.
// - The waiting thread (on preemption) or PreemptibleTaskDropGuard (if the
//   target loop drops the pending task on termination) transitions
//   kPending -> kAbandoned.
enum class Phase {
  kPending,
  kRunning,
  kDone,
  kAbandoned,
};

struct PreemptibleTaskState {
  Phase phase = Phase::kPending;
  bool dropped = false;
  // Heap-boxed so transferring ownership under target_preemptor->mutex_ only
  // moves a raw pointer; libc++'s std::function::swap can clone and destroy
  // small inline (SBO) callables during swap.
  std::unique_ptr<fml::closure> task;
};

}  // namespace

void TaskRunnerWaitPreemptor::BeginPreemption() {
  FML_CHECK(tls_cancelable_preemptible_task_depth == 0)
      << "A PreemptionAction::kCancelTask closure must not enter a blocking "
         "synchronization wait on the target thread.";
  bool should_notify = false;
  {
    std::lock_guard lock(mutex_);
    ++preempt_count_;
    should_notify = (waiting_count_ > 0);
  }
  if (should_notify) {
    cv_.notify_all();
  }
}

void TaskRunnerWaitPreemptor::EndPreemption() {
  std::lock_guard lock(mutex_);
  FML_DCHECK(preempt_count_ > 0);
  --preempt_count_;
}

std::shared_ptr<TaskRunnerWaitPreemptor>
TaskRunnerWaitPreemptor::GetCurrentThreadPreemptor() {
  if (MessageLoop::IsInitializedForCurrentThread()) {
    return MessageLoop::GetCurrent().GetLoopImpl()->GetWaitPreemptor();
  }
  return nullptr;
}

TaskRunner::TaskRunner(fml::RefPtr<MessageLoopImpl> loop)
    : loop_(std::move(loop)),
      wait_preemptor_(loop_ ? loop_->GetWaitPreemptor()
                            : std::make_shared<TaskRunnerWaitPreemptor>()) {}

TaskRunner::~TaskRunner() = default;

void TaskRunner::PostTask(const fml::closure& task) {
  loop_->PostTask(task, fml::TimePoint::Now());
}

void TaskRunner::PostTaskForTime(const fml::closure& task,
                                 fml::TimePoint target_time) {
  loop_->PostTask(task, target_time);
}

void TaskRunner::PostDelayedTask(const fml::closure& task,
                                 fml::TimeDelta delay) {
  loop_->PostTask(task, fml::TimePoint::Now() + delay);
}

TaskQueueId TaskRunner::GetTaskQueueId() {
  FML_DCHECK(loop_);
  return loop_->GetTaskQueueId();
}

bool TaskRunner::RunsTasksOnCurrentThread() {
  if (!fml::MessageLoop::IsInitializedForCurrentThread()) {
    return false;
  }

  const auto current_queue_id = MessageLoop::GetCurrentTaskQueueId();
  const auto loop_queue_id = loop_->GetTaskQueueId();

  return TaskRunnerChecker::RunsOnTheSameThread(current_queue_id,
                                                loop_queue_id);
}

// static
void TaskRunner::RunNowOrPostTask(const fml::RefPtr<fml::TaskRunner>& runner,
                                  const fml::closure& task) {
  FML_DCHECK(runner);
  if (runner->RunsTasksOnCurrentThread()) {
    task();
  } else {
    runner->PostTask(task);
  }
}

// static
void TaskRunner::RunNowAndFlushMessages(
    const fml::RefPtr<fml::TaskRunner>& runner,
    const fml::closure& task) {
  FML_DCHECK(runner);
  if (runner->RunsTasksOnCurrentThread()) {
    task();
    // Post an empty task to make the UI message loop run its task observers.
    // The observers will execute any Dart microtasks queued by the platform
    // message handler.
    runner->PostTask([] {});
  } else {
    runner->PostTask(task);
  }
}

// static
PreemptibleWaitResult TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
    const fml::RefPtr<fml::TaskRunner>& target_task_runner,
    fml::closure task,
    PreemptionAction action) {
  FML_CHECK(target_task_runner);
  FML_CHECK(task) << "Task must not be null.";
  if (target_task_runner->RunsTasksOnCurrentThread()) {
    // Inline execution has no waiting thread to deadlock with, so do not
    // increment tls_cancelable_preemptible_task_depth.
    task();
    return PreemptibleWaitResult::kCompleted;
  }

  FML_CHECK(target_task_runner->loop_)
      << "RunNowOrPostTaskAndWaitWithPreemption requires a MessageLoop-backed "
         "TaskRunner.";
  FML_CHECK(!MessageLoopTaskQueues::GetInstance()->IsSubsumed(
      target_task_runner->GetTaskQueueId()))
      << "RunNowOrPostTaskAndWaitWithPreemption does not support targeting a "
         "dynamically subsumed task queue.";

  std::shared_ptr<TaskRunnerWaitPreemptor> target_preemptor =
      target_task_runner->wait_preemptor_;
  const bool cancel_if_pending = action == PreemptionAction::kCancelTask ||
                                 action == PreemptionAction::kCancelIfPending;
  const bool can_detach_while_running =
      action == PreemptionAction::kRunAsynchronously ||
      action == PreemptionAction::kCancelIfPending;

  if (target_preemptor->IsPreempted()) {
    if (action == PreemptionAction::kRunAsynchronously) {
      // Box behind shared_ptr so PostTask/RegisterTask only copy and destroy a
      // refcount wrapper under queue_mutex_, never the user callable itself.
      auto boxed = std::make_shared<fml::closure>();
      boxed->swap(task);
      target_task_runner->PostTask([boxed = std::move(boxed)]() {
        if (*boxed) {
          (*boxed)();
        }
      });
    }
    return PreemptibleWaitResult::kPreempted;
  }

  // Owned exclusively by the posted lambda so that if the target
  // MessageLoopImpl terminates and drops the task without running it, the
  // waiting thread is woken and returns PreemptibleWaitResult::kPreempted
  // instead of hanging.
  struct PreemptibleTaskDropGuard {
    std::shared_ptr<PreemptibleTaskState> state;
    std::shared_ptr<TaskRunnerWaitPreemptor> target_preemptor;
    PreemptionAction action;
    std::thread::id caller_thread_id;

    ~PreemptibleTaskDropGuard() {
      const bool wait_for_destruction = action == PreemptionAction::kCancelTask;
      std::unique_ptr<fml::closure> cancelled;
      bool should_notify = false;
      {
        std::lock_guard lock(target_preemptor->mutex_);
        if (state->phase != Phase::kPending) {
          return;
        }
        state->phase = Phase::kAbandoned;
        cancelled = std::move(state->task);
        if (!wait_for_destruction) {
          state->dropped = true;
          should_notify = (target_preemptor->waiting_count_ > 0);
        }
      }
      if (wait_for_destruction) {
        // Destroy the closure outside target_preemptor->mutex_ and before
        // publishing `dropped` so a kCancelTask caller capturing stack
        // variables by reference cannot return and unwind its stack while a
        // captured object's destructor is still running off-thread. Because
        // phase is already kAbandoned (not kPending) and `dropped` is still
        // false, concurrent preemption cannot wake the caller early. Only arm
        // the blocking-wait guard when dropping off the caller thread (not on
        // synchronous PostTask rejection on a terminated loop).
        {
          ScopedCancelablePreemptibleTaskGuard cancel_guard(
              std::this_thread::get_id() != caller_thread_id);
          cancelled.reset();
        }
        {
          std::lock_guard lock(target_preemptor->mutex_);
          state->dropped = true;
          should_notify = (target_preemptor->waiting_count_ > 0);
        }
      }
      if (should_notify) {
        target_preemptor->cv_.notify_all();
      }
      cancelled.reset();
    }
  };

  auto s = std::make_shared<PreemptibleTaskState>();
  // Box and swap outside all locks so the parameter `task` is guaranteed empty
  // immediately (even for SBO std::function) and moving ownership under
  // target_preemptor->mutex_ never invokes a user callable's destructor.
  s->task = std::make_unique<fml::closure>();
  s->task->swap(task);
  auto drop_guard = std::make_shared<PreemptibleTaskDropGuard>();
  drop_guard->state = s;
  drop_guard->target_preemptor = target_preemptor;
  drop_guard->action = action;
  drop_guard->caller_thread_id = std::this_thread::get_id();

  target_task_runner->PostTask([s, target_preemptor, action, cancel_if_pending,
                                drop_guard = std::move(drop_guard)]() {
    std::unique_ptr<fml::closure> to_run;
    {
      std::lock_guard lock(target_preemptor->mutex_);
      if (s->phase == Phase::kAbandoned && cancel_if_pending) {
        return;
      }
      if (s->phase == Phase::kPending) {
        s->phase = Phase::kRunning;
      }
      to_run = std::move(s->task);
    }

    if (to_run && *to_run) {
      ScopedCancelablePreemptibleTaskGuard cancel_guard(
          action == PreemptionAction::kCancelTask);
      (*to_run)();
      to_run.reset();
    }
    to_run.reset();

    bool should_notify = false;
    {
      std::lock_guard lock(target_preemptor->mutex_);
      if (s->phase == Phase::kRunning) {
        s->phase = Phase::kDone;
        should_notify = (target_preemptor->waiting_count_ > 0);
      }
    }
    if (should_notify) {
      target_preemptor->cv_.notify_all();
    }
  });

  // Mark the calling thread's own preemptor (if distinct from the target) as
  // preempted while waiting on target_preemptor, without ever nesting two
  // TaskRunnerWaitPreemptor mutexes.
  std::shared_ptr<TaskRunnerWaitPreemptor> caller_preemptor =
      TaskRunnerWaitPreemptor::GetCurrentThreadPreemptor();
  if (caller_preemptor == target_preemptor) {
    caller_preemptor.reset();
  }
  ScopedTaskRunnerWaitPreemption caller_preempt_guard(
      std::move(caller_preemptor));

  std::unique_lock lock(target_preemptor->mutex_);
  ++target_preemptor->waiting_count_;
  target_preemptor->cv_.wait(lock, [&]() {
    return s->phase == Phase::kDone || s->dropped ||
           (target_preemptor->IsPreemptedLocked() &&
            (s->phase == Phase::kPending || can_detach_while_running));
  });
  --target_preemptor->waiting_count_;

  if (s->phase == Phase::kDone) {
    lock.unlock();
    return PreemptibleWaitResult::kCompleted;
  }

  std::unique_ptr<fml::closure> cancelled;
  if (s->phase == Phase::kPending) {
    s->phase = Phase::kAbandoned;
    if (cancel_if_pending) {
      cancelled = std::move(s->task);
    }
  } else if (!s->dropped) {
    FML_DCHECK(s->phase == Phase::kRunning && can_detach_while_running);
  }
  lock.unlock();
  cancelled.reset();
  return PreemptibleWaitResult::kPreempted;
}

}  // namespace fml
