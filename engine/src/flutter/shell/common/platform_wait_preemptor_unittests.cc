// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/common/platform_wait_preemptor.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "flutter/common/task_runners.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_impl.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/task_runner.h"
#include "flutter/fml/thread.h"
#include "flutter/fml/time/time_delta.h"
#include "gtest/gtest.h"

namespace flutter {
namespace testing {

namespace {

constexpr fml::TimeDelta kWaitTimeout = fml::TimeDelta::FromSeconds(5);

bool WaitUntilHasActiveWaiter(
    const std::shared_ptr<PlatformWaitPreemptor>& preemptor) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!preemptor->HasActiveWaiters()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

class CustomTestTaskRunner final : public fml::TaskRunner {
 public:
  enum class Mode {
    kRunSynchronously,
    kDropTasks,
  };

  explicit CustomTestTaskRunner(Mode mode)
      : fml::TaskRunner(nullptr), mode_(mode) {}

  void PostTask(const fml::closure& task) override {
    if (mode_ == Mode::kRunSynchronously) {
      task();
    }
    // In kDropTasks mode, intentionally drop |task| without running it.
  }

  bool RunsTasksOnCurrentThread() override { return false; }

 private:
  const Mode mode_;
};

// Custom runner that queues tasks until DropAllWhileHoldingQueueLock() clears
// them while holding its non-recursive |queue_mutex_| (modeling
// fml::MessageLoopTaskQueues::DisposeTasks -> TaskSource::ShutDown).
class DeferredDropTaskRunner final : public fml::TaskRunner {
 public:
  DeferredDropTaskRunner() : fml::TaskRunner(nullptr) {}

  void PostTask(const fml::closure& task) override {
    std::lock_guard lock(queue_mutex_);
    if (closed_) {
      return;
    }
    queued_.push_back(task);
  }

  bool RunsTasksOnCurrentThread() override { return false; }

  void DropAllWhileHoldingQueueLock() {
    std::lock_guard lock(queue_mutex_);
    queued_.clear();
  }

  void CloseAndDropAllWhileHoldingQueueLock() {
    std::lock_guard lock(queue_mutex_);
    closed_ = true;
    queued_.clear();
  }

  size_t QueuedCount() {
    std::lock_guard lock(queue_mutex_);
    return queued_.size();
  }

 private:
  std::mutex queue_mutex_;
  bool closed_ = false;
  std::vector<fml::closure> queued_;
};

// Tracks which thread destroyed a closure capture, verifying synchronous
// destruction contracts. Non-copyable so make_shared constructs it in-place
// without destroying a temporary.
class DestructionTracker {
 public:
  DestructionTracker(std::atomic<bool>* destroyed,
                     std::atomic<std::thread::id>* destroy_thread,
                     fml::closure on_destroy = nullptr)
      : destroyed_(destroyed),
        destroy_thread_(destroy_thread),
        on_destroy_(std::move(on_destroy)) {}

  ~DestructionTracker() {
    if (on_destroy_) {
      on_destroy_();
    }
    if (destroy_thread_) {
      destroy_thread_->store(std::this_thread::get_id(),
                             std::memory_order_release);
    }
    if (destroyed_) {
      destroyed_->store(true, std::memory_order_release);
    }
  }

 private:
  std::atomic<bool>* destroyed_;
  std::atomic<std::thread::id>* destroy_thread_;
  fml::closure on_destroy_;

  FML_DISALLOW_COPY_AND_ASSIGN(DestructionTracker);
};

// Small (<= 24 bytes, fits in libc++ std::function SBO), noexcept-copyable
// functor whose copy constructor posts to a live FML TaskRunner. If passed
// unboxed into fml::TaskRunner::PostTask(), RegisterTask() copies it while
// holding non-recursive MessageLoopTaskQueues::queue_mutex_ and deadlocks.
struct SmallCopyPostingFunctor {
  fml::TaskRunner* target_runner;
  std::atomic<int>* run_count;

  SmallCopyPostingFunctor(fml::TaskRunner* runner, std::atomic<int>* count)
      : target_runner(runner), run_count(count) {}

  SmallCopyPostingFunctor(const SmallCopyPostingFunctor& other) noexcept
      : target_runner(other.target_runner), run_count(other.run_count) {
    if (target_runner != nullptr) {
      target_runner->PostTask([]() {});
    }
  }

  SmallCopyPostingFunctor(SmallCopyPostingFunctor&& other) noexcept
      : target_runner(other.target_runner), run_count(other.run_count) {
    other.target_runner = nullptr;
  }

  SmallCopyPostingFunctor& operator=(
      const SmallCopyPostingFunctor& other) noexcept = default;
  SmallCopyPostingFunctor& operator=(SmallCopyPostingFunctor&& other) noexcept =
      default;

  void operator()() const {
    if (run_count != nullptr) {
      run_count->fetch_add(1, std::memory_order_acq_rel);
    }
  }
};

static_assert(sizeof(SmallCopyPostingFunctor) <= 3 * sizeof(void*),
              "Functor must fit inside libc++ std::function SBO.");
static_assert(std::is_nothrow_copy_constructible_v<SmallCopyPostingFunctor>,
              "Functor must be nothrow copy-constructible for SBO.");

}  // namespace

TEST(PlatformWaitPreemptorTest, InlineExecutionOnPlatformThread) {
  fml::AutoResetWaitableEvent done;
  int ran_count = 0;

  fml::Thread platform_thread("platform");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), platform_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), platform_thread.GetTaskRunner());

  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { done.Signal(); });
    // Inline execution succeeds for both actions even when a blocking-wait
    // scope is active on the platform thread.
    auto blocking_wait = task_runners.EnterPlatformBlockingWait();
    EXPECT_TRUE(blocking_wait.IsActive());
    EXPECT_TRUE(task_runners.GetPlatformWaitPreemptor()->IsPlatformBlocked());

    EXPECT_EQ(
        task_runners.RunOnPlatformThreadWithPreemption(
            [&]() { ran_count++; }, PlatformWaitPreemptionAction::kCancelTask),
        PlatformWaitResult::kCompleted);
    EXPECT_EQ(task_runners.RunOnPlatformThreadWithPreemption(
                  [&]() { ran_count++; },
                  PlatformWaitPreemptionAction::kRunAsynchronously),
              PlatformWaitResult::kCompleted);
  });

  ASSERT_FALSE(done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(ran_count, 2);
}

TEST(PlatformWaitPreemptorTest, UncontendedOffThreadWaitCompletes) {
  std::atomic<bool> ran_on_platform{false};
  PlatformWaitResult result = PlatformWaitResult::kPreempted;
  fml::AutoResetWaitableEvent done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { done.Signal(); });
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [&ran_on_platform,
         platform_runner = task_runners.GetPlatformTaskRunner()]() {
          ran_on_platform.store(platform_runner->RunsTasksOnCurrentThread());
        },
        PlatformWaitPreemptionAction::kCancelTask);
  });

  ASSERT_FALSE(done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(result, PlatformWaitResult::kCompleted);
  EXPECT_TRUE(ran_on_platform.load());
}

TEST(PlatformWaitPreemptorTest,
     PreemptedBeforePostingCancelTaskDestroysClosureOnCallerThread) {
  fml::AutoResetWaitableEvent platform_blocked;
  fml::AutoResetWaitableEvent release_platform;
  fml::AutoResetWaitableEvent platform_done;
  std::atomic<bool> task_ran{false};
  std::atomic<bool> destroyed_before_return{false};
  std::atomic<bool> tracker_destroyed{false};
  std::atomic<std::thread::id> destroy_thread;
  std::thread::id raster_thread_id;
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;
  fml::AutoResetWaitableEvent flushed;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup([&]() { release_platform.Signal(); });

  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    auto preemption = task_runners.EnterPlatformBlockingWait();
    platform_blocked.Signal();
    EXPECT_FALSE(release_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_blocked.WaitWithTimeout(kWaitTimeout));

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
    raster_thread_id = std::this_thread::get_id();
    auto tracker = std::make_shared<DestructionTracker>(&tracker_destroyed,
                                                        &destroy_thread);
    EXPECT_FALSE(tracker_destroyed.load(std::memory_order_acquire));
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [&task_ran, tracker = std::move(tracker)]() { task_ran.store(true); },
        PlatformWaitPreemptionAction::kCancelTask);
    destroyed_before_return.store(
        tracker_destroyed.load(std::memory_order_acquire));
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  release_platform.Signal();
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));

  // Flush the platform queue to confirm the cancelled task never runs.
  platform_thread.GetTaskRunner()->PostTask([&]() { flushed.Signal(); });
  ASSERT_FALSE(flushed.WaitWithTimeout(kWaitTimeout));

  EXPECT_EQ(result, PlatformWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
  EXPECT_TRUE(destroyed_before_return.load());
  EXPECT_EQ(destroy_thread.load(), raster_thread_id);
}

TEST(PlatformWaitPreemptorTest,
     PreemptedBeforePostingRunAsynchronouslyRunsAfterPlatformUnblocks) {
  fml::AutoResetWaitableEvent platform_blocked;
  fml::AutoResetWaitableEvent release_platform;
  fml::AutoResetWaitableEvent platform_done;
  auto task_ran = std::make_shared<fml::AutoResetWaitableEvent>();
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup([&]() { release_platform.Signal(); });

  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    auto preemption = task_runners.EnterPlatformBlockingWait();
    platform_blocked.Signal();
    EXPECT_FALSE(release_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_blocked.WaitWithTimeout(kWaitTimeout));

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [task_ran]() { task_ran->Signal(); },
        PlatformWaitPreemptionAction::kRunAsynchronously);
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(result, PlatformWaitResult::kPreempted);

  release_platform.Signal();
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_FALSE(task_ran->WaitWithTimeout(kWaitTimeout));
}

TEST(
    PlatformWaitPreemptorTest,
    PreemptedBeforePostingRunAsynchronouslyDoesNotCopyUserFunctorUnderQueueMutex) {
  fml::AutoResetWaitableEvent platform_blocked;
  fml::AutoResetWaitableEvent release_platform;
  fml::AutoResetWaitableEvent platform_done;
  std::atomic<int> run_count{0};
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;
  fml::AutoResetWaitableEvent flushed;

  // Declare extra_thread before platform_thread and raster_thread so those
  // worker threads join before extra_thread is destroyed.
  fml::Thread extra_thread("extra");
  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup([&]() { release_platform.Signal(); });

  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    auto preemption = task_runners.EnterPlatformBlockingWait();
    platform_blocked.Signal();
    EXPECT_FALSE(release_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_blocked.WaitWithTimeout(kWaitTimeout));

  // If the already-blocked kRunAsynchronously fast path unboxes the user
  // closure before PostTask(), RegisterTask() copies SmallCopyPostingFunctor
  // while holding non-recursive MessageLoopTaskQueues::queue_mutex_, which
  // deadlocks when the copy constructor posts to extra_thread.
  raster_thread.GetTaskRunner()->PostTask(
      [&, task_runners, extra_runner = extra_thread.GetTaskRunner()]() {
        fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
        result = task_runners.RunOnPlatformThreadWithPreemption(
            SmallCopyPostingFunctor(extra_runner.get(), &run_count),
            PlatformWaitPreemptionAction::kRunAsynchronously);
      });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(result, PlatformWaitResult::kPreempted);

  release_platform.Signal();
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));

  platform_thread.GetTaskRunner()->PostTask([&]() { flushed.Signal(); });
  ASSERT_FALSE(flushed.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(run_count.load(std::memory_order_acquire), 1);
}

TEST(PlatformWaitPreemptorTest, PreemptedMidWaitCancelTaskBreaksDeadlock) {
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent raster_unblocked_platform;
  fml::AutoResetWaitableEvent platform_done;
  std::atomic<bool> task_ran{false};
  std::atomic<bool> destroyed_before_return{false};
  std::atomic<bool> tracker_destroyed{false};
  std::atomic<std::thread::id> destroy_thread;
  std::thread::id raster_thread_id;
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;
  fml::AutoResetWaitableEvent flushed;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup(
      [&]() { raster_unblocked_platform.Signal(); });

  // Occupy the platform thread so the raster wait parks on the condition
  // variable, then enter a platform-to-raster blocking wait (the deadlock
  // cycle).
  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    platform_occupied.Signal();
    EXPECT_TRUE(
        WaitUntilHasActiveWaiter(task_runners.GetPlatformWaitPreemptor()));
    auto preemption = task_runners.EnterPlatformBlockingWait();
    // Blocks waiting on the raster thread, which can only signal once its
    // raster-to-platform wait is preempted.
    EXPECT_FALSE(raster_unblocked_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_occupied.WaitWithTimeout(kWaitTimeout));

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() {
      raster_unblocked_platform.Signal();
      raster_done.Signal();
    });
    raster_thread_id = std::this_thread::get_id();
    auto tracker = std::make_shared<DestructionTracker>(&tracker_destroyed,
                                                        &destroy_thread);
    EXPECT_FALSE(tracker_destroyed.load(std::memory_order_acquire));
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [&task_ran, tracker = std::move(tracker)]() { task_ran.store(true); },
        PlatformWaitPreemptionAction::kCancelTask);
    destroyed_before_return.store(
        tracker_destroyed.load(std::memory_order_acquire));
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));

  platform_thread.GetTaskRunner()->PostTask([&]() { flushed.Signal(); });
  ASSERT_FALSE(flushed.WaitWithTimeout(kWaitTimeout));

  EXPECT_EQ(result, PlatformWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
  EXPECT_TRUE(destroyed_before_return.load());
  EXPECT_EQ(destroy_thread.load(), raster_thread_id);
}

TEST(PlatformWaitPreemptorTest,
     PreemptedMidWaitRunAsynchronouslyBreaksDeadlockAndFinishesLater) {
  fml::AutoResetWaitableEvent platform_occupied;
  fml::AutoResetWaitableEvent raster_unblocked_platform;
  fml::AutoResetWaitableEvent platform_done;
  auto async_task_ran = std::make_shared<fml::AutoResetWaitableEvent>();
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup(
      [&]() { raster_unblocked_platform.Signal(); });

  platform_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    platform_occupied.Signal();
    EXPECT_TRUE(
        WaitUntilHasActiveWaiter(task_runners.GetPlatformWaitPreemptor()));
    auto preemption = task_runners.EnterPlatformBlockingWait();
    EXPECT_FALSE(raster_unblocked_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_occupied.WaitWithTimeout(kWaitTimeout));

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() {
      raster_unblocked_platform.Signal();
      raster_done.Signal();
    });
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [async_task_ran]() { async_task_ran->Signal(); },
        PlatformWaitPreemptionAction::kRunAsynchronously);
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(result, PlatformWaitResult::kPreempted);
  EXPECT_FALSE(async_task_ran->WaitWithTimeout(kWaitTimeout));
}

TEST(PlatformWaitPreemptorTest,
     CancelTaskAlreadyRunningCompletesAndDestroysBeforeReturning) {
  fml::AutoResetWaitableEvent task_started;
  fml::AutoResetWaitableEvent allow_task_finish;
  std::atomic<bool> tracker_destroyed{false};
  std::atomic<std::thread::id> destroy_thread;
  std::atomic<std::thread::id> platform_thread_id;
  std::atomic<bool> destroyed_before_return{false};
  PlatformWaitResult result = PlatformWaitResult::kPreempted;
  fml::AutoResetWaitableEvent raster_done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());

  fml::ScopedCleanupClosure cleanup([&]() { allow_task_finish.Signal(); });

  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
    auto tracker = std::make_shared<DestructionTracker>(&tracker_destroyed,
                                                        &destroy_thread);
    EXPECT_FALSE(tracker_destroyed.load(std::memory_order_acquire));
    result = task_runners.RunOnPlatformThreadWithPreemption(
        [&task_started, &allow_task_finish, &platform_thread_id,
         tracker = std::move(tracker)]() {
          platform_thread_id.store(std::this_thread::get_id(),
                                   std::memory_order_release);
          task_started.Signal();
          EXPECT_FALSE(allow_task_finish.WaitWithTimeout(kWaitTimeout));
        },
        PlatformWaitPreemptionAction::kCancelTask);
    destroyed_before_return.store(
        tracker_destroyed.load(std::memory_order_acquire));
  });

  ASSERT_FALSE(task_started.WaitWithTimeout(kWaitTimeout));
  // Even if another thread enters a blocking wait directly on the preemptor
  // while the kCancelTask is already running on the platform thread, the
  // waiter waits for the running task to complete rather than returning early.
  {
    auto external_wait =
        task_runners.GetPlatformWaitPreemptor()->EnterBlockingWait();
    allow_task_finish.Signal();
    ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  }

  EXPECT_EQ(result, PlatformWaitResult::kCompleted);
  EXPECT_TRUE(destroyed_before_return.load());
  EXPECT_EQ(destroy_thread.load(), platform_thread_id.load());
}

TEST(PlatformWaitPreemptorTest,
     NestedScopesMoveSemanticsAndNonPlatformNoOpGuard) {
  fml::AutoResetWaitableEvent done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());
  const auto& preemptor = task_runners.GetPlatformWaitPreemptor();

  // Calling EnterPlatformBlockingWait() off the platform thread is a no-op.
  {
    auto non_platform_guard = task_runners.EnterPlatformBlockingWait();
    EXPECT_FALSE(non_platform_guard.IsActive());
    EXPECT_FALSE(preemptor->IsPlatformBlocked());
  }

  platform_thread.GetTaskRunner()->PostTask([&, task_runners, preemptor]() {
    fml::ScopedCleanupClosure signal_done([&]() { done.Signal(); });
    EXPECT_FALSE(preemptor->IsPlatformBlocked());
    {
      auto outer = task_runners.EnterPlatformBlockingWait();
      EXPECT_TRUE(outer.IsActive());
      EXPECT_TRUE(preemptor->IsPlatformBlocked());

      // Move construction transfers ownership without decrementing early.
      ScopedPlatformBlockingWait moved_outer(std::move(outer));
      EXPECT_FALSE(outer.IsActive());
      EXPECT_TRUE(moved_outer.IsActive());
      EXPECT_TRUE(preemptor->IsPlatformBlocked());

      {
        auto inner = task_runners.EnterPlatformBlockingWait();
        EXPECT_TRUE(inner.IsActive());
        EXPECT_TRUE(preemptor->IsPlatformBlocked());

        // Move assignment releases the previous guard and keeps depth == 1.
        moved_outer = std::move(inner);
        EXPECT_FALSE(inner.IsActive());
        EXPECT_TRUE(moved_outer.IsActive());
        EXPECT_TRUE(preemptor->IsPlatformBlocked());
      }
      EXPECT_TRUE(preemptor->IsPlatformBlocked());
    }
    EXPECT_FALSE(preemptor->IsPlatformBlocked());
  });

  ASSERT_FALSE(done.WaitWithTimeout(kWaitTimeout));
}

TEST(PlatformWaitPreemptorTest, CopiedTaskRunnersSharePreemptor) {
  fml::AutoResetWaitableEvent platform_blocked;
  fml::AutoResetWaitableEvent release_platform;
  fml::AutoResetWaitableEvent platform_done;
  PlatformWaitResult result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;

  fml::Thread platform_thread("platform");
  fml::Thread raster_thread("raster");
  TaskRunners parent_runners(
      "parent", platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread.GetTaskRunner(), raster_thread.GetTaskRunner());
  TaskRunners child_runners(parent_runners);
  EXPECT_EQ(parent_runners.GetPlatformWaitPreemptor(),
            child_runners.GetPlatformWaitPreemptor());

  fml::ScopedCleanupClosure cleanup([&]() { release_platform.Signal(); });

  platform_thread.GetTaskRunner()->PostTask([&, child_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    auto preemption = child_runners.EnterPlatformBlockingWait();
    platform_blocked.Signal();
    EXPECT_FALSE(release_platform.WaitWithTimeout(kWaitTimeout));
  });
  ASSERT_FALSE(platform_blocked.WaitWithTimeout(kWaitTimeout));

  raster_thread.GetTaskRunner()->PostTask([&, parent_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
    result = parent_runners.RunOnPlatformThreadWithPreemption(
        []() { ADD_FAILURE() << "Cancelled task should not run"; },
        PlatformWaitPreemptionAction::kCancelTask);
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  release_platform.Signal();
  ASSERT_FALSE(platform_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(result, PlatformWaitResult::kPreempted);
}

TEST(PlatformWaitPreemptorTest,
     PostToAlreadyTerminatedLoopReturnsPreemptedAndDestroysCancelTaskOnCaller) {
  std::atomic<bool> tracker_destroyed{false};
  std::atomic<bool> destroyed_before_return{false};
  std::atomic<std::thread::id> destroy_thread;
  std::thread::id raster_thread_id;
  std::atomic<bool> task_ran{false};
  PlatformWaitResult cancel_result = PlatformWaitResult::kCompleted;
  PlatformWaitResult async_result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent raster_done;

  auto platform_thread = std::make_unique<fml::Thread>("platform");
  fml::Thread raster_thread("raster");
  TaskRunners task_runners(
      "test", platform_thread->GetTaskRunner(), raster_thread.GetTaskRunner(),
      platform_thread->GetTaskRunner(), raster_thread.GetTaskRunner());

  // Shut down the platform thread so its MessageLoop is terminated.
  platform_thread.reset();

  // Posting to an already-terminated MessageLoop drops the task synchronously
  // without hanging and destroys a kCancelTask closure on the caller thread.
  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { raster_done.Signal(); });
    raster_thread_id = std::this_thread::get_id();
    auto tracker = std::make_shared<DestructionTracker>(&tracker_destroyed,
                                                        &destroy_thread);
    EXPECT_FALSE(tracker_destroyed.load(std::memory_order_acquire));
    cancel_result = task_runners.RunOnPlatformThreadWithPreemption(
        [&task_ran, tracker = std::move(tracker)]() { task_ran.store(true); },
        PlatformWaitPreemptionAction::kCancelTask);
    destroyed_before_return.store(
        tracker_destroyed.load(std::memory_order_acquire));

    async_result = task_runners.RunOnPlatformThreadWithPreemption(
        [&task_ran]() { task_ran.store(true); },
        PlatformWaitPreemptionAction::kRunAsynchronously);
  });

  ASSERT_FALSE(raster_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(cancel_result, PlatformWaitResult::kPreempted);
  EXPECT_EQ(async_result, PlatformWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
  EXPECT_TRUE(destroyed_before_return.load());
  EXPECT_EQ(destroy_thread.load(), raster_thread_id);
}

TEST(PlatformWaitPreemptorTest,
     CustomNonMessageLoopTaskRunnerCompletesAndHandlesDrops) {
  auto sync_runner = fml::MakeRefCounted<CustomTestTaskRunner>(
      CustomTestTaskRunner::Mode::kRunSynchronously);
  TaskRunners sync_runners("sync", sync_runner, sync_runner, sync_runner,
                           sync_runner);
  bool ran = false;
  EXPECT_EQ(
      sync_runners.RunOnPlatformThreadWithPreemption(
          [&]() { ran = true; }, PlatformWaitPreemptionAction::kCancelTask),
      PlatformWaitResult::kCompleted);
  EXPECT_TRUE(ran);

  auto dropping_runner = fml::MakeRefCounted<CustomTestTaskRunner>(
      CustomTestTaskRunner::Mode::kDropTasks);
  TaskRunners dropping_runners("drop", dropping_runner, dropping_runner,
                               dropping_runner, dropping_runner);
  std::atomic<bool> cancel_destroyed{false};
  std::atomic<std::thread::id> cancel_destroy_thread;
  {
    auto tracker = std::make_shared<DestructionTracker>(&cancel_destroyed,
                                                        &cancel_destroy_thread);
    EXPECT_FALSE(cancel_destroyed.load(std::memory_order_acquire));
    EXPECT_EQ(dropping_runners.RunOnPlatformThreadWithPreemption(
                  [tracker = std::move(tracker)]() {
                    ADD_FAILURE() << "Dropped task must not run";
                  },
                  PlatformWaitPreemptionAction::kCancelTask),
              PlatformWaitResult::kPreempted);
    EXPECT_TRUE(cancel_destroyed.load());
    EXPECT_EQ(cancel_destroy_thread.load(), std::this_thread::get_id());
  }

  std::atomic<bool> async_destroyed{false};
  std::atomic<std::thread::id> async_destroy_thread;
  {
    auto tracker = std::make_shared<DestructionTracker>(&async_destroyed,
                                                        &async_destroy_thread);
    EXPECT_FALSE(async_destroyed.load(std::memory_order_acquire));
    EXPECT_EQ(dropping_runners.RunOnPlatformThreadWithPreemption(
                  [tracker = std::move(tracker)]() {
                    ADD_FAILURE() << "Dropped task must not run";
                  },
                  PlatformWaitPreemptionAction::kRunAsynchronously),
              PlatformWaitResult::kPreempted);
    EXPECT_TRUE(async_destroyed.load());
    EXPECT_EQ(async_destroy_thread.load(), std::this_thread::get_id());
  }
}

TEST(PlatformWaitPreemptorTest,
     TasksDroppedMidWaitDestroyOnCallerThreadOutsideQueueMutex) {
  auto runner = fml::MakeRefCounted<DeferredDropTaskRunner>();
  TaskRunners task_runners("deferred_drop", runner, runner, runner, runner);

  // Declare all shared state before raster_thread so raster_thread joins
  // before any stack synchronization primitives are destroyed.
  std::atomic<bool> cancel_destroyed{false};
  std::atomic<bool> cancel_destroyed_before_return{false};
  std::atomic<std::thread::id> cancel_destroy_thread;
  std::thread::id cancel_raster_thread_id;
  PlatformWaitResult cancel_result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent cancel_done;

  std::atomic<bool> async_destroyed{false};
  std::atomic<bool> async_destroyed_before_return{false};
  std::atomic<std::thread::id> async_destroy_thread;
  std::atomic<bool> async_dtor_posted_to_fml{false};
  std::thread::id async_raster_thread_id;
  PlatformWaitResult async_result = PlatformWaitResult::kCompleted;
  fml::AutoResetWaitableEvent async_done;
  fml::AutoResetWaitableEvent fml_post_ran;

  // Declare live_fml_thread before raster_thread so raster_thread joins before
  // live_fml_thread is destroyed.
  fml::Thread live_fml_thread("live_fml");
  fml::Thread raster_thread("raster");

  fml::ScopedCleanupClosure cleanup(
      [&]() { runner->CloseAndDropAllWhileHoldingQueueLock(); });

  // 1) kCancelTask dropped mid-wait while holding queue_mutex_: wakes caller
  //    and destroys on caller thread outside queue_mutex_ before returning.
  raster_thread.GetTaskRunner()->PostTask([&, task_runners]() {
    fml::ScopedCleanupClosure signal_done([&]() { cancel_done.Signal(); });
    cancel_raster_thread_id = std::this_thread::get_id();
    auto tracker = std::make_shared<DestructionTracker>(
        &cancel_destroyed, &cancel_destroy_thread,
        [runner]() { runner->PostTask([]() {}); });
    EXPECT_FALSE(cancel_destroyed.load(std::memory_order_acquire));
    cancel_result = task_runners.RunOnPlatformThreadWithPreemption(
        [tracker = std::move(tracker)]() {
          ADD_FAILURE() << "Dropped task must not run";
        },
        PlatformWaitPreemptionAction::kCancelTask);
    cancel_destroyed_before_return.store(
        cancel_destroyed.load(std::memory_order_acquire));
  });

  ASSERT_TRUE(
      WaitUntilHasActiveWaiter(task_runners.GetPlatformWaitPreemptor()));
  runner->DropAllWhileHoldingQueueLock();
  ASSERT_FALSE(cancel_done.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(cancel_result, PlatformWaitResult::kPreempted);
  EXPECT_TRUE(cancel_destroyed_before_return.load());
  EXPECT_EQ(cancel_destroy_thread.load(), cancel_raster_thread_id);
  // Clear the task posted by the cancel destructor.
  runner->DropAllWhileHoldingQueueLock();

  // 2) kRunAsynchronously dropped mid-wait while caller is still waiting and
  //    queue_mutex_ is held: must NOT destroy the closure under queue_mutex_
  //    (otherwise posting back into runner's queue_mutex_ or a live FML queue
  //    deadlocks!). Instead, wakes caller so destruction runs on caller thread
  //    outside queue_mutex_.
  raster_thread.GetTaskRunner()->PostTask(
      [&, task_runners, live_runner = live_fml_thread.GetTaskRunner()]() {
        fml::ScopedCleanupClosure signal_done([&]() { async_done.Signal(); });
        async_raster_thread_id = std::this_thread::get_id();
        auto tracker = std::make_shared<DestructionTracker>(
            &async_destroyed, &async_destroy_thread,
            [runner, live_runner, &async_dtor_posted_to_fml, &fml_post_ran]() {
              // Re-entering runner->PostTask() would deadlock immediately if
              // run inside DropAllWhileHoldingQueueLock() under queue_mutex_.
              runner->PostTask([]() {});
              live_runner->PostTask([&]() {
                async_dtor_posted_to_fml.store(true, std::memory_order_release);
                fml_post_ran.Signal();
              });
            });
        EXPECT_FALSE(async_destroyed.load(std::memory_order_acquire));
        async_result = task_runners.RunOnPlatformThreadWithPreemption(
            [tracker = std::move(tracker)]() {
              ADD_FAILURE() << "Dropped task must not run";
            },
            PlatformWaitPreemptionAction::kRunAsynchronously);
        async_destroyed_before_return.store(
            async_destroyed.load(std::memory_order_acquire));
      });

  ASSERT_TRUE(
      WaitUntilHasActiveWaiter(task_runners.GetPlatformWaitPreemptor()));
  runner->DropAllWhileHoldingQueueLock();
  ASSERT_FALSE(async_done.WaitWithTimeout(kWaitTimeout));
  ASSERT_FALSE(fml_post_ran.WaitWithTimeout(kWaitTimeout));
  EXPECT_EQ(async_result, PlatformWaitResult::kPreempted);
  EXPECT_TRUE(async_destroyed_before_return.load());
  EXPECT_EQ(async_destroy_thread.load(), async_raster_thread_id);
  EXPECT_TRUE(async_dtor_posted_to_fml.load(std::memory_order_acquire));
  EXPECT_EQ(runner->QueuedCount(), 1u);
}

#if !defined(OS_FUCHSIA)
TEST(PlatformWaitPreemptorDeathTest, CancelTaskEnteringBlockingWaitFailsCheck) {
  ASSERT_DEATH_IF_SUPPORTED(
      {
        fml::AutoResetWaitableEvent done;
        fml::Thread platform_thread("platform");
        fml::Thread raster_thread("raster");
        TaskRunners task_runners("test", platform_thread.GetTaskRunner(),
                                 raster_thread.GetTaskRunner(),
                                 platform_thread.GetTaskRunner(),
                                 raster_thread.GetTaskRunner());
        raster_thread.GetTaskRunner()->PostTask([&]() {
          (void)task_runners.RunOnPlatformThreadWithPreemption(
              [&]() {
                auto illegal = task_runners.EnterPlatformBlockingWait();
                (void)illegal;
              },
              PlatformWaitPreemptionAction::kCancelTask);
          done.Signal();
        });
        done.Wait();
      },
      "kCancelTask task must not enter a platform blocking wait");
}
#endif  // !defined(OS_FUCHSIA)

}  // namespace testing
}  // namespace flutter
