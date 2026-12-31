// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/common/platform_wait_preemptor.h"

#include <utility>

#include "flutter/fml/logging.h"

namespace flutter {

struct PlatformWaitPreemptor::WaitState {
  enum class Status {
    kPending,
    kRunning,
    kCompleted,
    kCancelled,
    kDropped,
  };

  WaitState(std::shared_ptr<PlatformWaitPreemptor> preemptor_in,
            std::unique_ptr<fml::closure> task_in,
            PlatformWaitPreemptionAction action_in)
      : preemptor(std::move(preemptor_in)),
        task(std::move(task_in)),
        action(action_in) {}

  std::shared_ptr<PlatformWaitPreemptor> preemptor;
  // Heap-boxed via unique_ptr so transferring ownership out under |mutex_| is
  // a pointer move that always clears |task| without invoking user closure
  // copy/move constructors or destructors (libc++'s SBO std::function move
  // clones and leaves the moved-from functor alive).
  std::unique_ptr<fml::closure> task;
  const PlatformWaitPreemptionAction action;
  Status status = Status::kPending;
  bool caller_waiting = true;
};

class PlatformWaitPreemptor::DropGuard {
 public:
  explicit DropGuard(std::shared_ptr<WaitState> state)
      : state_(std::move(state)) {}

  ~DropGuard() {
    if (!state_) {
      return;
    }
    const auto& preemptor = state_->preemptor;
    std::unique_ptr<fml::closure> task_to_destroy;
    bool should_notify = false;
    {
      std::lock_guard lock(preemptor->mutex_);
      if (state_->status == WaitState::Status::kPending) {
        state_->status = WaitState::Status::kDropped;
        if (state_->caller_waiting) {
          // Leave |state_->task| in WaitState for both kCancelTask and
          // kRunAsynchronously so the waking caller destroys it on the caller
          // thread outside fml::MessageLoopTaskQueues::queue_mutex_.
          should_notify = true;
        } else {
          // Caller already returned (preempted kRunAsynchronously). Take
          // ownership to destroy outside |preemptor->mutex_|.
          task_to_destroy = std::move(state_->task);
        }
      }
    }
    if (should_notify) {
      preemptor->cv_.notify_all();
    }
    task_to_destroy.reset();
  }

  void Run() {
    const auto& preemptor = state_->preemptor;
    std::unique_ptr<fml::closure> task_to_run;
    const bool track_cancellable =
        state_->action == PlatformWaitPreemptionAction::kCancelTask;
    {
      std::lock_guard lock(preemptor->mutex_);
      if (state_->status != WaitState::Status::kPending) {
        return;
      }
      state_->status = WaitState::Status::kRunning;
      task_to_run = std::move(state_->task);
      if (track_cancellable) {
        preemptor->running_cancellable_tasks_++;
        preemptor->running_cancellable_task_thread_id_ =
            std::this_thread::get_id();
      }
    }

    if (task_to_run && *task_to_run) {
      (*task_to_run)();
    }
    // Destroy the user closure outside the mutex so any destructors run
    // without holding the leaf lock (and while track_cancellable is still
    // active to catch illegal blocking waits in destructors).
    task_to_run.reset();

    {
      std::lock_guard lock(preemptor->mutex_);
      if (track_cancellable) {
        FML_DCHECK(preemptor->running_cancellable_tasks_ > 0);
        preemptor->running_cancellable_tasks_--;
        if (preemptor->running_cancellable_tasks_ == 0) {
          preemptor->running_cancellable_task_thread_id_ = std::thread::id();
        }
      }
      state_->status = WaitState::Status::kCompleted;
    }
    preemptor->cv_.notify_all();
  }

 private:
  std::shared_ptr<WaitState> state_;

  FML_DISALLOW_COPY_AND_ASSIGN(DropGuard);
};

// ScopedPlatformBlockingWait --------------------------------------------------

ScopedPlatformBlockingWait::ScopedPlatformBlockingWait(
    std::shared_ptr<PlatformWaitPreemptor> preemptor)
    : preemptor_(std::move(preemptor)) {
  if (preemptor_) {
    preemptor_->BeginBlockingWait();
  }
}

ScopedPlatformBlockingWait::ScopedPlatformBlockingWait(
    ScopedPlatformBlockingWait&& other) noexcept
    : preemptor_(std::move(other.preemptor_)) {}

ScopedPlatformBlockingWait& ScopedPlatformBlockingWait::operator=(
    ScopedPlatformBlockingWait&& other) noexcept {
  if (this != &other) {
    if (preemptor_) {
      preemptor_->EndBlockingWait();
    }
    preemptor_ = std::move(other.preemptor_);
  }
  return *this;
}

ScopedPlatformBlockingWait::~ScopedPlatformBlockingWait() {
  if (preemptor_) {
    preemptor_->EndBlockingWait();
  }
}

// PlatformWaitPreemptor -------------------------------------------------------

std::shared_ptr<PlatformWaitPreemptor> PlatformWaitPreemptor::Create() {
  return std::shared_ptr<PlatformWaitPreemptor>(new PlatformWaitPreemptor());
}

PlatformWaitPreemptor::PlatformWaitPreemptor() = default;

PlatformWaitPreemptor::~PlatformWaitPreemptor() = default;

ScopedPlatformBlockingWait PlatformWaitPreemptor::EnterBlockingWait() {
  return ScopedPlatformBlockingWait(shared_from_this());
}

void PlatformWaitPreemptor::BeginBlockingWait() {
  bool should_notify = false;
  {
    std::lock_guard lock(mutex_);
    FML_CHECK(running_cancellable_tasks_ == 0 ||
              running_cancellable_task_thread_id_ != std::this_thread::get_id())
        << "A PlatformWaitPreemptionAction::kCancelTask task must not enter a "
           "platform blocking wait while executing.";
    blocking_wait_depth_++;
    should_notify = (blocking_wait_depth_ == 1);
  }
  if (should_notify) {
    cv_.notify_all();
  }
}

void PlatformWaitPreemptor::EndBlockingWait() {
  std::lock_guard lock(mutex_);
  FML_DCHECK(blocking_wait_depth_ > 0);
  blocking_wait_depth_--;
}

bool PlatformWaitPreemptor::IsPlatformBlocked() const {
  std::lock_guard lock(mutex_);
  return blocking_wait_depth_ > 0;
}

bool PlatformWaitPreemptor::HasActiveWaiters() const {
  std::lock_guard lock(mutex_);
  return active_waiter_count_ > 0;
}

PlatformWaitResult PlatformWaitPreemptor::RunNowOrPostTaskAndWait(
    const fml::RefPtr<fml::TaskRunner>& platform_task_runner,
    std::unique_ptr<fml::closure> task,
    PlatformWaitPreemptionAction action) {
  FML_CHECK(platform_task_runner);
  FML_CHECK(task != nullptr && *task != nullptr);

  if (platform_task_runner->RunsTasksOnCurrentThread()) {
    (*task)();
    task.reset();
    return PlatformWaitResult::kCompleted;
  }

  // Fast path: if the platform thread is already inside a blocking wait, avoid
  // allocating WaitState or parking on the condition variable.
  bool already_blocked = false;
  {
    std::lock_guard lock(mutex_);
    already_blocked = (blocking_wait_depth_ > 0);
  }
  if (already_blocked) {
    if (action == PlatformWaitPreemptionAction::kRunAsynchronously) {
      // Keep the user closure heap-boxed in shared_ptr so RegisterTask only
      // copies a shared_ptr refcount under queue_mutex_ and never invokes user
      // functor copy constructors or destructors while queue_mutex_ is held.
      std::shared_ptr<fml::closure> shared_task(std::move(task));
      platform_task_runner->PostTask(
          [shared_task = std::move(shared_task)]() { (*shared_task)(); });
    } else {
      task.reset();
    }
    return PlatformWaitResult::kPreempted;
  }

  auto state =
      std::make_shared<WaitState>(shared_from_this(), std::move(task), action);
  {
    // Scope |guard| so the only remaining reference after PostTask() lives
    // inside the platform task queue (or is already destroyed synchronously if
    // the platform loop dropped the task).
    auto guard = std::make_shared<DropGuard>(state);
    platform_task_runner->PostTask(
        [guard = std::move(guard)]() { guard->Run(); });
  }

  std::unique_ptr<fml::closure> task_to_destroy;
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  {
    std::unique_lock lock(mutex_);
    auto is_ready = [&]() {
      if (state->status == WaitState::Status::kCompleted ||
          state->status == WaitState::Status::kDropped) {
        return true;
      }
      if (blocking_wait_depth_ > 0) {
        if (action == PlatformWaitPreemptionAction::kRunAsynchronously ||
            state->status == WaitState::Status::kPending) {
          return true;
        }
      }
      return false;
    };

    if (!is_ready()) {
      active_waiter_count_++;
      cv_.wait(lock, is_ready);
      FML_DCHECK(active_waiter_count_ > 0);
      active_waiter_count_--;
    }

    state->caller_waiting = false;
    if (state->status == WaitState::Status::kCompleted) {
      result = PlatformWaitResult::kCompleted;
    } else if (state->status == WaitState::Status::kDropped) {
      task_to_destroy = std::move(state->task);
      result = PlatformWaitResult::kPreempted;
    } else {
      FML_DCHECK(blocking_wait_depth_ > 0);
      if (action == PlatformWaitPreemptionAction::kCancelTask) {
        FML_DCHECK(state->status == WaitState::Status::kPending);
        state->status = WaitState::Status::kCancelled;
        task_to_destroy = std::move(state->task);
      }
      result = PlatformWaitResult::kPreempted;
    }
  }
  task_to_destroy.reset();
  return result;
}

}  // namespace flutter
