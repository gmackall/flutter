// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include "flutter/fml/closure.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_impl.h"
#include "flutter/fml/message_loop_task_queues.h"
#include "flutter/fml/raster_thread_merger.h"
#include "flutter/fml/synchronization/count_down_latch.h"
#include "flutter/fml/synchronization/sync_switch.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/task_runner.h"
#include "flutter/fml/task_runner_util.h"
#include "flutter/fml/thread.h"
#include "gtest/gtest.h"

namespace fml {
namespace testing {

namespace {

template <typename Predicate>
bool WaitUntil(Predicate&& pred,
               std::chrono::seconds timeout = std::chrono::seconds(5)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!pred()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

class ScopedDeathTestStyle {
 public:
  explicit ScopedDeathTestStyle(const char* style)
      : previous_style_(GTEST_FLAG_GET(death_test_style)) {
    GTEST_FLAG_SET(death_test_style, style);
  }
  ~ScopedDeathTestStyle() { GTEST_FLAG_SET(death_test_style, previous_style_); }

 private:
  std::string previous_style_;
};

}  // namespace

TEST(TaskRunnerUtilTests, WrapperBasicTaskRunnerPostTask) {
  fml::Thread thread;

  WrapperBasicTaskRunner wrapper(thread.GetTaskRunner());

  std::thread::id wrapper_thread_id;
  wrapper.PostTask([&]() { wrapper_thread_id = std::this_thread::get_id(); });

  thread.Join();

  EXPECT_NE(wrapper_thread_id, std::this_thread::get_id());
}

TEST(TaskRunnerUtilTests, ConditionalBasicTaskRunnerPostTask) {
  fml::Thread thread;
  std::atomic_bool active = true;
  ConditionalBasicTaskRunner runner(thread.GetTaskRunner(),
                                    [&active]() -> bool { return active; });

  fml::AutoResetWaitableEvent latch;
  std::atomic_bool task1_called = false;
  runner.PostTask([&]() {
    task1_called.store(true);
    latch.Signal();
  });
  latch.Wait();

  active.store(false);

  std::atomic_bool task2_called = false;
  runner.PostTask([&]() { task2_called.store(true); });

  thread.GetTaskRunner()->PostTask([&]() { latch.Signal(); });
  latch.Wait();

  thread.Join();

  EXPECT_TRUE(task1_called.load());
  EXPECT_FALSE(task2_called.load());
}

TEST(TaskRunnerPreemptionTests, CompletesWhenTargetNotPreempted) {
  std::atomic<bool> ran_cancelable{false};
  std::atomic<bool> ran_cancel_if_pending{false};
  std::atomic<bool> ran_async{false};
  std::atomic<bool> ran_inline{false};
  PreemptibleWaitResult cancelable_result = PreemptibleWaitResult::kPreempted;
  PreemptibleWaitResult cancel_if_pending_result =
      PreemptibleWaitResult::kPreempted;
  PreemptibleWaitResult async_result = PreemptibleWaitResult::kPreempted;
  PreemptibleWaitResult inline_result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent done;
  fml::Thread target("target");
  fml::Thread worker("worker");

  worker.GetTaskRunner()->PostTask([&]() {
    cancelable_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { ran_cancelable.store(true); },
        PreemptionAction::kCancelTask);
    cancel_if_pending_result =
        fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target.GetTaskRunner(),
            [&]() { ran_cancel_if_pending.store(true); },
            PreemptionAction::kCancelIfPending);
    async_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { ran_async.store(true); },
        PreemptionAction::kRunAsynchronously);
    inline_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        worker.GetTaskRunner(), [&]() { ran_inline.store(true); },
        PreemptionAction::kCancelTask);
    done.Signal();
  });

  ASSERT_FALSE(done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(cancelable_result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(cancel_if_pending_result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(async_result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(inline_result, PreemptibleWaitResult::kCompleted);
  EXPECT_TRUE(ran_cancelable.load());
  EXPECT_TRUE(ran_cancel_if_pending.load());
  EXPECT_TRUE(ran_async.load());
  EXPECT_TRUE(ran_inline.load());
}

TEST(TaskRunnerPreemptionTests, InlineCancelTaskMayEnterBlockingWait) {
  fml::AutoResetWaitableEvent release;
  fml::AutoResetWaitableEvent done;
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::Thread target("target");
  fml::Thread helper("helper");
  fml::ScopedCleanupClosure cleanup([&]() { release.Signal(); });

  target.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [&]() {
          helper.GetTaskRunner()->PostTask([&]() { release.Signal(); });
          release.Wait();
        },
        PreemptionAction::kCancelTask);
    done.Signal();
  });

  ASSERT_FALSE(done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
}

TEST(TaskRunnerPreemptionTests, FastPathWhenTargetAlreadyPreempted) {
  struct Shared {
    fml::AutoResetWaitableEvent target_blocked;
    fml::ManualResetWaitableEvent release_target;
    fml::AutoResetWaitableEvent worker_done;
    std::atomic<bool> cancel_task_ran{false};
    std::atomic<bool> cancel_if_pending_ran{false};
    std::atomic<bool> async_task_ran{false};
    fml::AutoResetWaitableEvent async_task_done;
    std::atomic<PreemptibleWaitResult> cancel_result{
        PreemptibleWaitResult::kCompleted};
    std::atomic<PreemptibleWaitResult> cancel_if_pending_result{
        PreemptibleWaitResult::kCompleted};
    std::atomic<PreemptibleWaitResult> async_result{
        PreemptibleWaitResult::kCompleted};
  };
  auto shared = std::make_shared<Shared>();

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() { shared->release_target.Signal(); });

  target.GetTaskRunner()->PostTask([shared]() {
    shared->target_blocked.Signal();
    shared->release_target.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
  });
  ASSERT_FALSE(
      shared->target_blocked.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  ASSERT_TRUE(
      WaitUntil([&]() { return target.GetTaskRunner()->IsPreempted(); }));

  worker.GetTaskRunner()->PostTask([shared,
                                    target_runner = target.GetTaskRunner()]() {
    shared->cancel_result.store(
        fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target_runner, [shared]() { shared->cancel_task_ran.store(true); },
            PreemptionAction::kCancelTask));
    shared->cancel_if_pending_result.store(
        fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target_runner,
            [shared]() { shared->cancel_if_pending_ran.store(true); },
            PreemptionAction::kCancelIfPending));
    shared->async_result.store(
        fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target_runner,
            [shared]() {
              shared->async_task_ran.store(true);
              shared->async_task_done.Signal();
            },
            PreemptionAction::kRunAsynchronously));
    shared->worker_done.Signal();
  });

  EXPECT_FALSE(
      shared->worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(shared->cancel_result.load(), PreemptibleWaitResult::kPreempted);
  EXPECT_EQ(shared->cancel_if_pending_result.load(),
            PreemptibleWaitResult::kPreempted);
  EXPECT_EQ(shared->async_result.load(), PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(shared->async_task_ran.load());

  shared->release_target.Signal();
  EXPECT_FALSE(
      shared->async_task_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_TRUE(shared->async_task_ran.load());

  // Drain target queue to verify neither canceled task ran.
  auto drained = std::make_shared<fml::AutoResetWaitableEvent>();
  target.GetTaskRunner()->PostTask([drained]() { drained->Signal(); });
  EXPECT_FALSE(drained->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(shared->cancel_task_ran.load());
  EXPECT_FALSE(shared->cancel_if_pending_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     AutoAndManualResetWaitableEventWaitPreemptPendingTask) {
  for (bool use_manual_reset : {false, true}) {
    fml::AutoResetWaitableEvent target_busy;
    fml::ManualResetWaitableEvent proceed_to_wait;
    fml::AutoResetWaitableEvent auto_release;
    fml::ManualResetWaitableEvent manual_release;
    fml::AutoResetWaitableEvent worker_done;
    fml::AutoResetWaitableEvent drained;
    std::atomic<bool> task_ran{false};
    PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;

    fml::Thread target("target");
    fml::Thread worker("worker");
    fml::ScopedCleanupClosure cleanup([&]() {
      proceed_to_wait.Signal();
      auto_release.Signal();
      manual_release.Signal();
    });

    // Hold target busy (not yet waiting) so the worker posts and waits.
    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      if (!WaitUntil([&]() { return proceed_to_wait.IsSignaledForTest(); })) {
        return;
      }
      if (use_manual_reset) {
        manual_release.Wait();
      } else {
        auto_release.Wait();
      }
    });
    ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    worker.GetTaskRunner()->PostTask([&]() {
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [&]() { task_ran.store(true); },
          PreemptionAction::kCancelTask);
      worker_done.Signal();
    });

    ASSERT_TRUE(WaitUntil([&]() {
      return target.GetTaskRunner()
          ->GetWaitPreemptorForTesting()
          ->HasWaitersForTesting();
    }));
    proceed_to_wait.Signal();

    const bool timed_out =
        worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    auto_release.Signal();
    manual_release.Signal();
    if (timed_out) {
      EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    }
    ASSERT_FALSE(timed_out);
    EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran.load());

    target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
    ASSERT_FALSE(drained.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_FALSE(task_ran.load());
  }
}

TEST(TaskRunnerPreemptionTests,
     AlreadySignaledAndNonPositiveTimeoutWaitableEventsDoNotPreempt) {
  fml::AutoResetWaitableEvent target_in_loop;
  fml::ManualResetWaitableEvent allow_target_to_continue;
  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup(
      [&]() { allow_target_to_continue.Signal(); });

  target.GetTaskRunner()->PostTask([&]() {
    target_in_loop.Signal();
    ASSERT_TRUE(WaitUntil(
        [&]() { return allow_target_to_continue.IsSignaledForTest(); }));

    fml::AutoResetWaitableEvent already_signaled;
    already_signaled.Signal();
    already_signaled.Wait();

    fml::AutoResetWaitableEvent unsignaled;
    EXPECT_TRUE(unsignaled.WaitWithTimeout(fml::TimeDelta::Zero()));
    EXPECT_TRUE(
        unsignaled.WaitWithTimeout(fml::TimeDelta::FromMilliseconds(-1)));

    fml::ManualResetWaitableEvent manual_signaled;
    manual_signaled.Signal();
    manual_signaled.Wait();

    fml::ManualResetWaitableEvent manual_unsignaled;
    EXPECT_TRUE(manual_unsignaled.WaitWithTimeout(fml::TimeDelta::Zero()));
    EXPECT_TRUE(manual_unsignaled.WaitWithTimeout(
        fml::TimeDelta::FromMilliseconds(-1)));
  });
  ASSERT_FALSE(target_in_loop.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  allow_target_to_continue.Signal();

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
  EXPECT_TRUE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     ThreeThreadPlatformIoRasterCyclePreemptsWithoutDeadlock) {
  // Models the 3-thread cycle:
  //   Platform/UI -> waits on IO (ManualResetWaitableEvent)
  //   IO -> blocks waiting for a task queued on Raster
  //   Raster -> runs RunNowOrPostTaskAndWaitWithPreemption(platform, ...) ahead
  //     of IO's Raster task.
  struct Shared {
    fml::AutoResetWaitableEvent io_blocked_on_raster;
    fml::ManualResetWaitableEvent platform_proceed;
    fml::ManualResetWaitableEvent image_decoded;
    fml::AutoResetWaitableEvent platform_done;
    fml::AutoResetWaitableEvent raster_done;
    std::promise<int> raster_context_promise;
    std::shared_future<int> raster_context_future =
        raster_context_promise.get_future().share();
    std::atomic<bool> promise_fulfilled{false};
    std::atomic<PreemptibleWaitResult> raster_result{
        PreemptibleWaitResult::kCompleted};
    std::atomic<bool> raster_platform_task_ran{false};
  };
  auto shared = std::make_shared<Shared>();

  fml::Thread platform("platform");
  fml::Thread io("io");
  fml::Thread raster("raster");
  fml::ScopedCleanupClosure cleanup([&]() {
    shared->platform_proceed.Signal();
    if (!shared->promise_fulfilled.exchange(true)) {
      shared->raster_context_promise.set_value(0);
    }
    shared->image_decoded.Signal();
  });

  io.GetTaskRunner()->PostTask([shared]() {
    shared->io_blocked_on_raster.Signal();
    (void)shared->raster_context_future.wait_for(std::chrono::seconds(10));
  });
  ASSERT_FALSE(shared->io_blocked_on_raster.WaitWithTimeout(
      fml::TimeDelta::FromSeconds(5)));

  auto platform_busy = std::make_shared<fml::AutoResetWaitableEvent>();
  platform.GetTaskRunner()->PostTask(
      [shared, platform_busy, io_runner = io.GetTaskRunner()]() {
        platform_busy->Signal();
        if (!WaitUntil([shared]() {
              return shared->platform_proceed.IsSignaledForTest();
            })) {
          return;
        }
        io_runner->PostTask([shared]() { shared->image_decoded.Signal(); });
        shared->image_decoded.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
        shared->platform_done.Signal();
      });
  ASSERT_FALSE(platform_busy->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  raster.GetTaskRunner()->PostTask(
      [shared, platform_runner = platform.GetTaskRunner()]() {
        shared->raster_result.store(
            fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
                platform_runner,
                [shared]() { shared->raster_platform_task_ran.store(true); },
                PreemptionAction::kCancelIfPending));
        shared->raster_done.Signal();
      });
  raster.GetTaskRunner()->PostTask([shared]() {
    if (!shared->promise_fulfilled.exchange(true)) {
      shared->raster_context_promise.set_value(42);
    }
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return platform.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  shared->platform_proceed.Signal();

  EXPECT_FALSE(
      shared->raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(
      shared->platform_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(shared->raster_result.load(), PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(shared->raster_platform_task_ran.load());

  // Also verify ScopedTaskRunnerWaitPreemption guarding std::shared_future::get
  // (Shell::CreateShellOnPlatformThread / UIDartState::GetRuntimeStageBackend
  // pattern) preempts Raster cleanly without deadlocking.
  auto fut_promise = std::make_shared<std::promise<int>>();
  std::shared_future<int> sf = fut_promise->get_future().share();
  auto fut_fulfilled = std::make_shared<std::atomic<bool>>(false);
  auto fut_platform_done = std::make_shared<fml::AutoResetWaitableEvent>();
  auto fut_raster_done = std::make_shared<fml::AutoResetWaitableEvent>();
  auto fut_raster_result = std::make_shared<std::atomic<PreemptibleWaitResult>>(
      PreemptibleWaitResult::kCompleted);
  auto fut_platform_busy = std::make_shared<fml::AutoResetWaitableEvent>();
  auto fut_platform_proceed = std::make_shared<fml::ManualResetWaitableEvent>();
  fml::ScopedCleanupClosure fut_cleanup([&]() {
    fut_platform_proceed->Signal();
    if (!fut_fulfilled->exchange(true)) {
      fut_promise->set_value(0);
    }
  });

  platform.GetTaskRunner()->PostTask(
      [fut_platform_busy, fut_platform_proceed, sf, fut_platform_done]() {
        fut_platform_busy->Signal();
        if (!WaitUntil([fut_platform_proceed]() {
              return fut_platform_proceed->IsSignaledForTest();
            })) {
          return;
        }
        if (sf.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
          fml::ScopedTaskRunnerWaitPreemption preemption;
          (void)sf.wait_for(std::chrono::seconds(10));
        }
        fut_platform_done->Signal();
      });
  ASSERT_FALSE(
      fut_platform_busy->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  raster.GetTaskRunner()->PostTask(
      [fut_raster_result, fut_raster_done,
       platform_runner = platform.GetTaskRunner()]() {
        fut_raster_result->store(
            fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
                platform_runner, []() {}, PreemptionAction::kCancelIfPending));
        fut_raster_done->Signal();
      });
  raster.GetTaskRunner()->PostTask([fut_promise, fut_fulfilled]() {
    if (!fut_fulfilled->exchange(true)) {
      fut_promise->set_value(7);
    }
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return platform.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  fut_platform_proceed->Signal();

  EXPECT_FALSE(
      fut_raster_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(
      fut_platform_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(fut_raster_result->load(), PreemptibleWaitResult::kPreempted);
}

TEST(TaskRunnerPreemptionTests, CountDownLatchPreemptsPendingTask) {
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent enter_latch;
  fml::CountDownLatch release_latch(1);
  std::atomic<bool> latch_counted_down{false};
  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  fml::AutoResetWaitableEvent drained;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_latch.Signal();
    if (!latch_counted_down.exchange(true)) {
      release_latch.CountDown();
    }
  });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return enter_latch.IsSignaledForTest(); })) {
      return;
    }
    release_latch.Wait();
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_latch.Signal();

  const bool timed_out =
      worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (!latch_counted_down.exchange(true)) {
    release_latch.CountDown();
  }
  if (timed_out) {
    EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
  ASSERT_FALSE(timed_out);
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());

  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  ASSERT_FALSE(drained.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests, ContendedSyncSwitchPreemptsPendingTask) {
  fml::SyncSwitch sync_switch(false);
  // Worker holds the SyncSwitch shared lock while actively waiting inside
  // RunNowOrPostTaskAndWaitWithPreemption onto target; once worker is parked
  // on target's preemptor, target calls SetSwitch(true), contending on the
  // exclusive lock and deterministically waking worker.
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent proceed_to_set_switch;
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> task_ran{false};
  fml::AutoResetWaitableEvent worker_done;
  fml::AutoResetWaitableEvent set_switch_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() { proceed_to_set_switch.Signal(); });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil(
            [&]() { return proceed_to_set_switch.IsSignaledForTest(); })) {
      return;
    }
    sync_switch.SetSwitch(true);
    set_switch_done.Signal();
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    sync_switch.Execute(fml::SyncSwitch::Handlers().SetIfFalse([&]() {
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [&]() { task_ran.store(true); },
          PreemptionAction::kCancelTask);
    }));
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  proceed_to_set_switch.Signal();

  const bool timed_out =
      worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (timed_out) {
    fml::ScopedTaskRunnerWaitPreemption escape(
        target.GetTaskRunner()->GetWaitPreemptorForTesting());
    EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
  ASSERT_FALSE(timed_out);
  ASSERT_FALSE(set_switch_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     ContendedSyncSwitchAddObserverPreemptsPendingTask) {
  fml::SyncSwitch sync_switch(false);
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent proceed_to_add_observer;
  fml::AutoResetWaitableEvent worker_done;
  fml::AutoResetWaitableEvent observer_done;
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> task_ran{false};

  class NoopObserver final : public fml::SyncSwitch::Observer {
   public:
    void OnSyncSwitchUpdate(bool new_is_disabled) override {}
  } observer;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup(
      [&]() { proceed_to_add_observer.Signal(); });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil(
            [&]() { return proceed_to_add_observer.IsSignaledForTest(); })) {
      return;
    }
    sync_switch.AddObserver(&observer);
    sync_switch.RemoveObserver(&observer);
    observer_done.Signal();
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    sync_switch.Execute(fml::SyncSwitch::Handlers().SetIfFalse([&]() {
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [&]() { task_ran.store(true); },
          PreemptionAction::kCancelTask);
    }));
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  proceed_to_add_observer.Signal();

  const bool timed_out =
      worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (timed_out) {
    fml::ScopedTaskRunnerWaitPreemption escape(
        target.GetTaskRunner()->GetWaitPreemptorForTesting());
    EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
  ASSERT_FALSE(timed_out);
  ASSERT_FALSE(observer_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     SharedMessageLoopImplTaskRunnersSharePreemptor) {
  fml::RefPtr<fml::MessageLoopImpl> loop_impl;
  fml::AutoResetWaitableEvent got_loop;
  fml::AutoResetWaitableEvent released;
  fml::Thread target("target");
  target.GetTaskRunner()->PostTask([&]() {
    loop_impl = fml::MessageLoopImpl::Create();
    got_loop.Signal();
  });
  ASSERT_FALSE(got_loop.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  class WrapperRunner final : public fml::TaskRunner {
   public:
    explicit WrapperRunner(fml::RefPtr<fml::MessageLoopImpl> loop)
        : fml::TaskRunner(std::move(loop)) {}
  };
  auto runner_a = fml::MakeRefCounted<WrapperRunner>(loop_impl);
  auto runner_b = fml::MakeRefCounted<WrapperRunner>(loop_impl);
  EXPECT_EQ(runner_a->GetWaitPreemptorForTesting(),
            runner_b->GetWaitPreemptorForTesting());
  EXPECT_FALSE(runner_b->IsPreempted());
  {
    fml::ScopedTaskRunnerWaitPreemption guard(
        runner_a->GetWaitPreemptorForTesting());
    EXPECT_TRUE(runner_b->IsPreempted());
  }
  EXPECT_FALSE(runner_b->IsPreempted());

  // Release loop_impl on the thread that created it.
  runner_a = nullptr;
  runner_b = nullptr;
  target.GetTaskRunner()->PostTask([&]() {
    loop_impl = nullptr;
    released.Signal();
  });
  ASSERT_FALSE(released.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
}

TEST(TaskRunnerPreemptionTests,
     UncontendedSyncSwitchExecuteDoesNotSpuriouslyPreempt) {
  fml::SyncSwitch sync_switch(false);
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent run_execute;
  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() { run_execute.Signal(); });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return run_execute.IsSignaledForTest(); })) {
      return;
    }
    sync_switch.Execute(fml::SyncSwitch::Handlers().SetIfFalse([]() {}));
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  run_execute.Signal();

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
  EXPECT_TRUE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     RasterThreadMergerWaitUntilMergedPreemptsPendingTask) {
  fml::AutoResetWaitableEvent platform_busy;
  fml::ManualResetWaitableEvent enter_wait;
  fml::ManualResetWaitableEvent platform_done;
  fml::ManualResetWaitableEvent raster_done;
  std::atomic<bool> raster_posted{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> task_ran{false};
  fml::RefPtr<fml::RasterThreadMerger> merger;
  fml::Thread platform("platform");
  fml::Thread raster("raster");
  auto platform_runner = platform.GetTaskRunner();
  merger = fml::RasterThreadMerger::CreateOrShareThreadMerger(
      nullptr, platform_runner->GetTaskQueueId(),
      raster.GetTaskRunner()->GetTaskQueueId());
  // Sole unmerge site: wait for posted tasks to exit before unmerging so
  // UnMergeNowIfLastOne() can never be invoked twice or race MergeWithLease().
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_wait.Signal();
    if (raster_posted.load(std::memory_order_acquire)) {
      fml::ScopedTaskRunnerWaitPreemption escape(
          platform_runner->GetWaitPreemptorForTesting());
      (void)raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    }
    if (!platform_done.IsSignaledForTest()) {
      merger->MergeWithLease(1);
      (void)platform_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    }
    if (merger->IsMerged()) {
      merger->UnMergeNowIfLastOne();
    }
  });

  platform_runner->PostTask([&, merger]() {
    fml::ScopedCleanupClosure signal_done([&]() { platform_done.Signal(); });
    platform_busy.Signal();
    if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
      return;
    }
    merger->WaitUntilMerged();
  });
  ASSERT_FALSE(platform_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  raster_posted.store(true, std::memory_order_release);
  raster.GetTaskRunner()->PostTask([&, merger, platform_runner]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        platform_runner, [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    // Unblock platform's WaitUntilMerged() once preempted.
    merger->MergeWithLease(1);
    raster_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return platform_runner->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_wait.Signal();

  const bool timed_out =
      raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (timed_out) {
    fml::ScopedTaskRunnerWaitPreemption escape(
        platform_runner->GetWaitPreemptorForTesting());
    EXPECT_FALSE(raster_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
  ASSERT_FALSE(timed_out);
  ASSERT_FALSE(platform_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     RunAsynchronouslyStillExecutesTaskAfterPreemption) {
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent enter_wait;
  fml::ManualResetWaitableEvent release_target;
  auto task_ran = std::make_shared<std::atomic<bool>>(false);
  auto task_done = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_wait.Signal();
    release_target.Signal();
  });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
      return;
    }
    release_target.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [task_ran, task_done]() {
          task_ran->store(true);
          task_done->Signal();
        },
        PreemptionAction::kRunAsynchronously);
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_wait.Signal();

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran->load());

  release_target.Signal();
  ASSERT_FALSE(task_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_TRUE(task_ran->load());
}

TEST(TaskRunnerPreemptionTests, CancelTaskWaitsForCompletionOnceRunning) {
  fml::AutoResetWaitableEvent task_started;
  fml::ManualResetWaitableEvent finish_task;
  int stack_value = 0;
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() { finish_task.Signal(); });

  worker.GetTaskRunner()->PostTask([&]() {
    int local_value = 0;
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [&]() {
          task_started.Signal();
          if (!WaitUntil([&]() { return finish_task.IsSignaledForTest(); })) {
            return;
          }
          local_value = 42;
        },
        PreemptionAction::kCancelTask);
    stack_value = local_value;
    worker_done.Signal();
  });

  ASSERT_FALSE(task_started.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  // Preempt target's preemptor externally while the kCancelTask closure is
  // already running. Worker must not return early and destroy local_value.
  {
    fml::ScopedTaskRunnerWaitPreemption external_preempt(
        target.GetTaskRunner()->GetWaitPreemptorForTesting());
    EXPECT_TRUE(
        worker_done.WaitWithTimeout(fml::TimeDelta::FromMilliseconds(50)));
    finish_task.Signal();
    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }

  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(stack_value, 42);
}

TEST(TaskRunnerPreemptionTests, TransitivePreemptionBreaksThreeThreadCycle) {
  fml::AutoResetWaitableEvent a_busy;
  fml::ManualResetWaitableEvent release_a;
  fml::AutoResetWaitableEvent b_done;
  PreemptibleWaitResult b_result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent c_done;
  PreemptibleWaitResult c_result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> c_task_ran{false};

  fml::Thread thread_a("thread_a");
  fml::Thread thread_b("thread_b");
  fml::Thread thread_c("thread_c");
  fml::ScopedCleanupClosure cleanup([&]() { release_a.Signal(); });

  thread_a.GetTaskRunner()->PostTask([&]() {
    a_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return release_a.IsSignaledForTest(); }));
  });
  ASSERT_FALSE(a_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  thread_b.GetTaskRunner()->PostTask([&]() {
    b_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        thread_a.GetTaskRunner(), []() {}, PreemptionAction::kCancelTask);
    b_done.Signal();
  });

  ASSERT_TRUE(
      WaitUntil([&]() { return thread_b.GetTaskRunner()->IsPreempted(); }));

  thread_c.GetTaskRunner()->PostTask([&]() {
    c_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        thread_b.GetTaskRunner(), [&]() { c_task_ran.store(true); },
        PreemptionAction::kCancelTask);
    c_done.Signal();
  });

  ASSERT_FALSE(c_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(c_result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(c_task_ran.load());

  release_a.Signal();
  ASSERT_FALSE(b_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(b_result, PreemptibleWaitResult::kCompleted);
}

TEST(TaskRunnerPreemptionTests, CanceledClosureDestroyedOutsidePreemptorLock) {
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent enter_wait;
  fml::ManualResetWaitableEvent release_target;
  std::atomic<bool> destroyed{false};
  std::atomic<bool> destroyed_before_call{true};
  std::atomic<bool> destroyed_before_return{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  fml::AutoResetWaitableEvent drained;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_wait.Signal();
    release_target.Signal();
  });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
      return;
    }
    release_target.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  struct DestructorChecksPreemptor {
    DestructorChecksPreemptor(
        std::shared_ptr<TaskRunnerWaitPreemptor> preemptor,
        std::atomic<bool>* destroyed)
        : preemptor(std::move(preemptor)), destroyed(destroyed) {}

    std::shared_ptr<TaskRunnerWaitPreemptor> preemptor;
    std::atomic<bool>* destroyed;
    ~DestructorChecksPreemptor() {
      (void)preemptor->IsPreempted();
      destroyed->store(true);
    }
  };

  worker.GetTaskRunner()->PostTask([&]() {
    auto guard = std::make_shared<DestructorChecksPreemptor>(
        target.GetTaskRunner()->GetWaitPreemptorForTesting(), &destroyed);
    destroyed_before_call.store(destroyed.load());
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [guard = std::move(guard)]() {},
        PreemptionAction::kCancelTask);
    destroyed_before_return.store(destroyed.load());
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_wait.Signal();

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(destroyed_before_call.load());
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_TRUE(destroyed_before_return.load());

  release_target.Signal();
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  ASSERT_FALSE(drained.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_TRUE(destroyed.load());
}

TEST(TaskRunnerPreemptionTests,
     CancelTaskDroppedOnShutdownWaitsForDestructorBeforeReturning) {
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent dispose_now;
  fml::AutoResetWaitableEvent dtor_entered;
  fml::ManualResetWaitableEvent finish_dtor;
  fml::AutoResetWaitableEvent worker_done;
  std::atomic<bool> dtor_finished{false};
  std::atomic<bool> dtor_finished_before_return{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::Thread target("target_drop_dtor");
  fml::Thread worker("worker");
  auto target_runner = target.GetTaskRunner();
  fml::ScopedCleanupClosure cleanup([&]() {
    dispose_now.Signal();
    finish_dtor.Signal();
  });

  struct SlowDestructor {
    SlowDestructor(fml::AutoResetWaitableEvent* entered,
                   fml::ManualResetWaitableEvent* finish,
                   std::atomic<bool>* finished,
                   std::shared_ptr<TaskRunnerWaitPreemptor> preemptor)
        : entered(entered),
          finish(finish),
          finished(finished),
          preemptor(std::move(preemptor)) {}

    fml::AutoResetWaitableEvent* entered;
    fml::ManualResetWaitableEvent* finish;
    std::atomic<bool>* finished;
    std::shared_ptr<TaskRunnerWaitPreemptor> preemptor;

    ~SlowDestructor() {
      entered->Signal();
      // Busy-wait without entering an instrumented blocking wait (respecting
      // the kCancelTask contract) while the test asserts worker has not
      // returned yet.
      (void)WaitUntil([&]() { return finish->IsSignaledForTest(); });
      // Also confirm target_preemptor->mutex_ is not held during destruction.
      (void)preemptor->IsPreempted();
      finished->store(true, std::memory_order_release);
    }

    FML_DISALLOW_COPY_AND_ASSIGN(SlowDestructor);
  };

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return dispose_now.IsSignaledForTest(); })) {
      return;
    }
    fml::MessageLoopTaskQueues::GetInstance()->DisposeTasks(
        target.GetTaskRunner()->GetTaskQueueId());
    fml::MessageLoop::GetCurrent().Terminate();
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&, target_runner]() {
    auto guard = std::make_shared<SlowDestructor>(
        &dtor_entered, &finish_dtor, &dtor_finished,
        target_runner->GetWaitPreemptorForTesting());
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target_runner, [guard = std::move(guard)]() {},
        PreemptionAction::kCancelTask);
    dtor_finished_before_return.store(
        dtor_finished.load(std::memory_order_acquire));
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  dispose_now.Signal();
  ASSERT_FALSE(dtor_entered.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  // Even under concurrent preemption, worker must remain blocked until the
  // dropped kCancelTask closure finishes destroying on the target thread so
  // stack-reference captures cannot be destroyed prematurely.
  {
    fml::ScopedTaskRunnerWaitPreemption external_preempt(
        target.GetTaskRunner()->GetWaitPreemptorForTesting());
    EXPECT_TRUE(
        worker_done.WaitWithTimeout(fml::TimeDelta::FromMilliseconds(50)));
    finish_dtor.Signal();
    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }

  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_TRUE(dtor_finished_before_return.load());
}

TEST(TaskRunnerPreemptionTests,
     DisposeWithoutDoRunDestroysPendingTaskOutsideQueueMutex) {
  auto* queues = fml::MessageLoopTaskQueues::GetInstance();
  const TaskQueueId other_queue = queues->CreateTaskQueue();
  const TaskQueueId queue_to_dispose = queues->CreateTaskQueue();
  std::atomic<bool> destroyed{false};

  struct QueueProbingGuard {
    QueueProbingGuard(MessageLoopTaskQueues* queues,
                      TaskQueueId other_queue,
                      std::atomic<bool>* destroyed)
        : queues(queues), other_queue(other_queue), destroyed(destroyed) {}

    MessageLoopTaskQueues* queues;
    TaskQueueId other_queue;
    std::atomic<bool>* destroyed;
    ~QueueProbingGuard() {
      // Would self-deadlock if Dispose() erased the entry while holding
      // queue_mutex_.
      (void)queues->HasPendingTasks(other_queue);
      destroyed->store(true);
    }

    FML_DISALLOW_COPY_AND_ASSIGN(QueueProbingGuard);
  };

  {
    auto guard =
        std::make_shared<QueueProbingGuard>(queues, other_queue, &destroyed);
    queues->RegisterTask(
        queue_to_dispose, [guard = std::move(guard)]() {},
        fml::TimePoint::Now());
  }
  EXPECT_FALSE(destroyed.load());
  queues->Dispose(queue_to_dispose);
  EXPECT_TRUE(destroyed.load());
  queues->Dispose(other_queue);
}

TEST(TaskRunnerPreemptionTests,
     CancelIfPendingCancelsWhenPendingAndDetachesWhenRunning) {
  fml::AutoResetWaitableEvent target_busy;
  fml::ManualResetWaitableEvent enter_wait;
  fml::ManualResetWaitableEvent release_target;
  auto pending_ran = std::make_shared<std::atomic<bool>>(false);
  PreemptibleWaitResult pending_result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done_1;
  fml::AutoResetWaitableEvent drained;
  auto running_unblock = std::make_shared<fml::ManualResetWaitableEvent>();
  auto running_finished = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult running_result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done_2;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_wait.Signal();
    release_target.Signal();
    running_unblock->Signal();
  });

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
      return;
    }
    release_target.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
  });
  ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    pending_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [pending_ran]() { pending_ran->store(true); },
        PreemptionAction::kCancelIfPending);
    worker_done_1.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_wait.Signal();

  ASSERT_FALSE(worker_done_1.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(pending_result, PreemptibleWaitResult::kPreempted);
  release_target.Signal();
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  ASSERT_FALSE(drained.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_FALSE(pending_ran->load());

  // Entering a blocking wait inside a running kCancelIfPending closure detaches
  // the worker with kPreempted while the closure completes once unblocked.
  worker.GetTaskRunner()->PostTask([&]() {
    running_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [running_unblock, running_finished]() {
          running_unblock->WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
          running_finished->Signal();
        },
        PreemptionAction::kCancelIfPending);
    worker_done_2.Signal();
  });

  ASSERT_FALSE(worker_done_2.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(running_result, PreemptibleWaitResult::kPreempted);
  running_unblock->Signal();
  ASSERT_FALSE(
      running_finished->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
}

TEST(TaskRunnerPreemptionTests,
     RunAsynchronouslyPreemptedWhileRunningDetachesAndCompletes) {
  auto running_unblock = std::make_shared<fml::ManualResetWaitableEvent>();
  auto running_finished = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;

  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::ScopedCleanupClosure cleanup([&]() { running_unblock->Signal(); });

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [running_unblock, running_finished]() {
          running_unblock->WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
          running_finished->Signal();
        },
        PreemptionAction::kRunAsynchronously);
    worker_done.Signal();
  });

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  running_unblock->Signal();
  ASSERT_FALSE(
      running_finished->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
}

TEST(TaskRunnerPreemptionTests, WaitWithPositiveTimeoutPreempts) {
  for (bool use_manual_reset : {false, true}) {
    fml::AutoResetWaitableEvent target_busy;
    fml::ManualResetWaitableEvent enter_wait;
    fml::AutoResetWaitableEvent auto_release;
    fml::ManualResetWaitableEvent manual_release;
    fml::AutoResetWaitableEvent target_done;
    std::atomic<bool> task_ran{false};
    PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;

    fml::Thread target("target");
    fml::Thread worker("worker");
    fml::ScopedCleanupClosure cleanup([&]() {
      enter_wait.Signal();
      auto_release.Signal();
      manual_release.Signal();
    });

    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
        return;
      }
      if (use_manual_reset) {
        EXPECT_FALSE(
            manual_release.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
      } else {
        EXPECT_FALSE(
            auto_release.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
      }
      target_done.Signal();
    });
    ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    worker.GetTaskRunner()->PostTask([&]() {
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [&]() { task_ran.store(true); },
          PreemptionAction::kCancelTask);
      worker_done.Signal();
    });

    ASSERT_TRUE(WaitUntil([&]() {
      return target.GetTaskRunner()
          ->GetWaitPreemptorForTesting()
          ->HasWaitersForTesting();
    }));
    enter_wait.Signal();

    const bool timed_out =
        worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    auto_release.Signal();
    manual_release.Signal();
    if (timed_out) {
      EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    }
    ASSERT_FALSE(timed_out);
    EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran.load());
    ASSERT_FALSE(target_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
}

TEST(TaskRunnerPreemptionTests,
     TerminatedTargetLoopDropsTaskAndReturnsPreemptedWithoutHanging) {
  // Case 1: Target loop's task queue is disposed while the worker is actively
  // waiting on a pending task.
  {
    fml::AutoResetWaitableEvent target_busy;
    fml::ManualResetWaitableEvent dispose_now;
    auto task_ran = std::make_shared<std::atomic<bool>>(false);
    PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;

    fml::Thread target("target_dispose");
    fml::Thread worker("worker_case1");
    fml::ScopedCleanupClosure cleanup([&]() { dispose_now.Signal(); });

    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      if (!WaitUntil([&]() { return dispose_now.IsSignaledForTest(); })) {
        return;
      }
      fml::MessageLoopTaskQueues::GetInstance()->DisposeTasks(
          target.GetTaskRunner()->GetTaskQueueId());
      fml::MessageLoop::GetCurrent().Terminate();
    });
    ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    worker.GetTaskRunner()->PostTask([&]() {
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [task_ran]() { task_ran->store(true); },
          PreemptionAction::kCancelTask);
      worker_done.Signal();
    });

    ASSERT_TRUE(WaitUntil([&]() {
      return target.GetTaskRunner()
          ->GetWaitPreemptorForTesting()
          ->HasWaitersForTesting();
    }));
    dispose_now.Signal();

    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran->load());
  }

  // Case 2: Posting to an already-terminated MessageLoop drops the task
  // synchronously inside PostTask and returns kPreempted immediately.
  {
    fml::RefPtr<fml::TaskRunner> target_runner;
    fml::AutoResetWaitableEvent loop_ready;
    std::thread target_thread([&]() {
      fml::MessageLoop::EnsureInitializedForCurrentThread();
      auto& loop = fml::MessageLoop::GetCurrent();
      target_runner = loop.GetTaskRunner();
      target_runner->PostTask(
          []() { fml::MessageLoop::GetCurrent().Terminate(); });
      loop_ready.Signal();
      loop.Run();
    });
    fml::ScopedCleanupClosure join_guard([&]() {
      if (target_thread.joinable()) {
        target_thread.join();
      }
    });
    ASSERT_FALSE(loop_ready.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    target_thread.join();

    auto task_ran = std::make_shared<std::atomic<bool>>(false);
    PreemptibleWaitResult after_term_result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;
    fml::Thread worker("worker_case2");
    worker.GetTaskRunner()->PostTask([&]() {
      after_term_result =
          fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
              target_runner, [task_ran]() { task_ran->store(true); },
              PreemptionAction::kCancelIfPending);
      worker_done.Signal();
    });
    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(after_term_result, PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran->load());
  }

  // Case 3: Deterministic barrier reproducing the PostTask vs DoRun shutdown
  // race where a poster reads `terminated_ == false`, pauses while DoRun calls
  // DisposeTasks(queue_id_), and then invokes RegisterTask.
  {
    struct SharedLoopState {
      std::mutex mutex;
      fml::RefPtr<fml::MessageLoopImpl> loop_impl;
      fml::AutoResetWaitableEvent loop_started;
      fml::ManualResetWaitableEvent terminate_loop;
      fml::ManualResetWaitableEvent target_exited;
    };
    auto shared = std::make_shared<SharedLoopState>();
    std::thread target_thread([shared]() {
      auto loop_impl = fml::MessageLoopImpl::Create();
      {
        std::lock_guard lock(shared->mutex);
        shared->loop_impl = loop_impl;
      }
      loop_impl->PostTask(
          [loop_impl, shared]() {
            shared->loop_started.Signal();
            shared->terminate_loop.WaitWithTimeout(
                fml::TimeDelta::FromSeconds(10));
            loop_impl->DoTerminate();
          },
          fml::TimePoint::Now());
      loop_impl->DoRun();
      shared->target_exited.Signal();
    });
    fml::ScopedCleanupClosure join_guard([&]() {
      shared->terminate_loop.Signal();
      if (target_thread.joinable()) {
        target_thread.join();
      }
    });

    ASSERT_FALSE(
        shared->loop_started.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    fml::RefPtr<fml::MessageLoopImpl> target_loop_impl;
    {
      std::lock_guard lock(shared->mutex);
      target_loop_impl = shared->loop_impl;
    }
    ASSERT_TRUE(static_cast<bool>(target_loop_impl));

    class BarrierRaceTaskRunner final : public fml::TaskRunner {
     public:
      BarrierRaceTaskRunner(fml::RefPtr<fml::MessageLoopImpl> loop,
                            fml::closure before_register)
          : fml::TaskRunner(std::move(loop)),
            before_register_(std::move(before_register)) {}

      void PostTask(const fml::closure& task) override {
        if (before_register_) {
          before_register_();
        }
        fml::MessageLoopTaskQueues::GetInstance()->RegisterTask(
            GetTaskQueueId(), task, fml::TimePoint::Now());
      }

     private:
      fml::closure before_register_;
    };

    auto racing_runner = fml::MakeRefCounted<BarrierRaceTaskRunner>(
        target_loop_impl, [shared]() {
          shared->terminate_loop.Signal();
          shared->target_exited.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
        });

    auto task_ran = std::make_shared<std::atomic<bool>>(false);
    auto race_result = std::make_shared<std::atomic<PreemptibleWaitResult>>(
        PreemptibleWaitResult::kCompleted);
    auto worker_done = std::make_shared<fml::AutoResetWaitableEvent>();
    fml::Thread worker("worker_case3");
    worker.GetTaskRunner()->PostTask([racing_runner, task_ran, race_result,
                                      worker_done]() {
      race_result->store(fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          racing_runner, [task_ran]() { task_ran->store(true); },
          PreemptionAction::kCancelTask));
      worker_done->Signal();
    });

    const bool timed_out =
        worker_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    if (timed_out) {
      fml::ScopedTaskRunnerWaitPreemption escape(
          racing_runner->GetWaitPreemptorForTesting());
      (void)worker_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    }
    EXPECT_FALSE(timed_out);
    EXPECT_EQ(race_result->load(), PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran->load());
  }
}

TEST(TaskRunnerPreemptionTests, DisposeTasksDoesNotShutDownSubsumedLiveQueue) {
  auto* queues = fml::MessageLoopTaskQueues::GetInstance();
  fml::AutoResetWaitableEvent merged;
  std::atomic<bool> needs_unmerge{false};
  std::atomic<bool> sub_task_ran{false};
  fml::AutoResetWaitableEvent sub_task_done;
  auto owner = std::make_unique<fml::Thread>("owner");
  fml::Thread sub("sub");
  fml::RefPtr<fml::TaskRunner> owner_runner = owner->GetTaskRunner();
  const TaskQueueId owner_id = owner_runner->GetTaskQueueId();
  const TaskQueueId sub_id = sub.GetTaskRunner()->GetTaskQueueId();
  fml::ScopedCleanupClosure unmerge_cleanup([&]() {
    if (needs_unmerge.load()) {
      (void)queues->Unmerge(owner_id, sub_id);
    }
  });

  // Keep |sub| merged into |owner| while |owner| terminates and runs
  // DisposeTasks(owner_id). Hold |owner_runner| so |owner|'s queue entry stays
  // alive until Unmerge(owner_id, sub_id).
  owner_runner->PostTask([&]() {
    const bool ok = queues->Merge(owner_id, sub_id);
    EXPECT_TRUE(ok);
    needs_unmerge.store(ok);
    merged.Signal();
  });
  ASSERT_FALSE(merged.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  owner->Join();
  owner.reset();
  ASSERT_TRUE(queues->Unmerge(owner_id, sub_id));
  needs_unmerge.store(false);

  // |sub| is still live and must continue accepting and running tasks
  // (including its own Terminate() during sub.Join()).
  sub.GetTaskRunner()->PostTask([&]() {
    sub_task_ran.store(true);
    sub_task_done.Signal();
  });
  ASSERT_FALSE(sub_task_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_TRUE(sub_task_ran.load());
  sub.Join();
}

TEST(TaskRunnerPreemptionTests, SmallValueCaptureDestructorRunsOutsideLocks) {
  // Uses an 8-byte inline value capture (strictly within libc++'s SBO
  // std::function buffer, NOT wrapped in shared_ptr) whose destructor probes
  // both TaskRunnerWaitPreemptor::mutex_ and MessageLoopTaskQueues::queue_mutex
  // so any hidden SBO clone+destroy under either lock would self-deadlock.
  struct ProbeContext {
    std::shared_ptr<TaskRunnerWaitPreemptor> preemptor;
    MessageLoopTaskQueues* queues = nullptr;
    TaskQueueId other_queue{TaskQueueId::kInvalid};
    std::atomic<int> dtor_calls{0};
    std::atomic<int> live_count{0};
  };
  struct Probe {
    ProbeContext* ctx;
    explicit Probe(ProbeContext* ctx) : ctx(ctx) {
      ctx->live_count.fetch_add(1);
    }
    Probe(const Probe& other) noexcept : ctx(other.ctx) {
      ctx->live_count.fetch_add(1);
    }
    Probe(Probe&& other) noexcept : ctx(other.ctx) {
      ctx->live_count.fetch_add(1);
    }
    ~Probe() {
      (void)ctx->preemptor->IsPreempted();
      (void)ctx->queues->HasPendingTasks(ctx->other_queue);
      ctx->dtor_calls.fetch_add(1);
      ctx->live_count.fetch_sub(1);
    }
  };
  static_assert(sizeof(Probe) == sizeof(void*));
  // libc++ ABI 1 __value_func uses SBO iff sizeof(__func<Fn>) <=
  // 3*sizeof(void*) (leaving one word for the vtable pointer) and Fn is nothrow
  // copyable.
  static_assert(std::is_nothrow_copy_constructible_v<Probe>);

  auto* queues = fml::MessageLoopTaskQueues::GetInstance();
  const TaskQueueId other_queue = queues->CreateTaskQueue();
  fml::ScopedCleanupClosure dispose_other(
      [&]() { queues->Dispose(other_queue); });

  // 1. Normal completion (kCancelTask).
  {
    auto ctx = std::make_shared<ProbeContext>();
    ctx->queues = queues;
    ctx->other_queue = other_queue;
    fml::AutoResetWaitableEvent done;
    PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
    std::atomic<bool> ran{false};
    fml::Thread target("target_sbo_ok");
    fml::Thread worker("worker_sbo_ok");
    ctx->preemptor = target.GetTaskRunner()->GetWaitPreemptorForTesting();

    worker.GetTaskRunner()->PostTask([&]() {
      auto fn = [probe = Probe(ctx.get()), &ran]() {
        (void)probe;
        ran.store(true);
      };
      static_assert(sizeof(fn) <= 2 * sizeof(void*));
      static_assert(std::is_nothrow_copy_constructible_v<decltype(fn)>);
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), std::move(fn), PreemptionAction::kCancelTask);
      done.Signal();
    });
    ASSERT_FALSE(done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
    EXPECT_TRUE(ran.load());
    worker.Join();
    target.Join();
    EXPECT_GT(ctx->dtor_calls.load(), 0);
    EXPECT_EQ(ctx->live_count.load(), 0);
  }

  // 2. Cancellation while pending (kCancelTask) and 3. Already-preempted
  // kRunAsynchronously fast-path posting.
  {
    auto ctx = std::make_shared<ProbeContext>();
    ctx->queues = queues;
    ctx->other_queue = other_queue;
    fml::AutoResetWaitableEvent target_busy;
    fml::ManualResetWaitableEvent enter_wait;
    fml::ManualResetWaitableEvent release_target;
    fml::AutoResetWaitableEvent cancel_done;
    fml::AutoResetWaitableEvent fast_done;
    fml::AutoResetWaitableEvent fast_ran_event;
    fml::AutoResetWaitableEvent drained;
    PreemptibleWaitResult cancel_result = PreemptibleWaitResult::kCompleted;
    PreemptibleWaitResult fast_result = PreemptibleWaitResult::kCompleted;
    fml::Thread target("target_sbo_cancel");
    fml::Thread worker("worker_sbo_cancel");
    ctx->preemptor = target.GetTaskRunner()->GetWaitPreemptorForTesting();
    fml::ScopedCleanupClosure cleanup([&]() {
      enter_wait.Signal();
      release_target.Signal();
    });

    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      if (!WaitUntil([&]() { return enter_wait.IsSignaledForTest(); })) {
        return;
      }
      release_target.WaitWithTimeout(fml::TimeDelta::FromSeconds(10));
    });
    ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    worker.GetTaskRunner()->PostTask([&]() {
      auto fn = [probe = Probe(ctx.get())]() { (void)probe; };
      static_assert(sizeof(fn) <= 2 * sizeof(void*));
      static_assert(std::is_nothrow_copy_constructible_v<decltype(fn)>);
      cancel_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), std::move(fn), PreemptionAction::kCancelTask);
      cancel_done.Signal();
    });
    ASSERT_TRUE(WaitUntil([&]() {
      return target.GetTaskRunner()
          ->GetWaitPreemptorForTesting()
          ->HasWaitersForTesting();
    }));
    enter_wait.Signal();
    ASSERT_FALSE(cancel_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(cancel_result, PreemptibleWaitResult::kPreempted);

    ASSERT_TRUE(target.GetTaskRunner()->IsPreempted());
    worker.GetTaskRunner()->PostTask([&]() {
      auto fn = [probe = Probe(ctx.get()), &fast_ran_event]() {
        (void)probe;
        fast_ran_event.Signal();
      };
      static_assert(sizeof(fn) <= 2 * sizeof(void*));
      static_assert(std::is_nothrow_copy_constructible_v<decltype(fn)>);
      fast_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), std::move(fn),
          PreemptionAction::kRunAsynchronously);
      fast_done.Signal();
    });
    ASSERT_FALSE(fast_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(fast_result, PreemptibleWaitResult::kPreempted);

    release_target.Signal();
    ASSERT_FALSE(
        fast_ran_event.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
    ASSERT_FALSE(drained.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    worker.Join();
    target.Join();
    EXPECT_GT(ctx->dtor_calls.load(), 0);
    EXPECT_EQ(ctx->live_count.load(), 0);
  }

  // 4. Drop on shutdown (kCancelTask).
  {
    auto drop_ctx = std::make_shared<ProbeContext>();
    drop_ctx->queues = queues;
    drop_ctx->other_queue = other_queue;
    fml::AutoResetWaitableEvent target_busy;
    fml::ManualResetWaitableEvent dispose_now;
    fml::AutoResetWaitableEvent drop_done;
    PreemptibleWaitResult drop_result = PreemptibleWaitResult::kCompleted;
    fml::Thread drop_target("drop_target_sbo");
    fml::Thread drop_worker("drop_worker_sbo");
    drop_ctx->preemptor =
        drop_target.GetTaskRunner()->GetWaitPreemptorForTesting();
    fml::ScopedCleanupClosure cleanup([&]() { dispose_now.Signal(); });

    drop_target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      if (!WaitUntil([&]() { return dispose_now.IsSignaledForTest(); })) {
        return;
      }
      queues->DisposeTasks(drop_target.GetTaskRunner()->GetTaskQueueId());
      fml::MessageLoop::GetCurrent().Terminate();
    });
    ASSERT_FALSE(target_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

    drop_worker.GetTaskRunner()->PostTask([&]() {
      auto fn = [probe = Probe(drop_ctx.get())]() { (void)probe; };
      static_assert(sizeof(fn) <= 2 * sizeof(void*));
      static_assert(std::is_nothrow_copy_constructible_v<decltype(fn)>);
      drop_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          drop_target.GetTaskRunner(), std::move(fn),
          PreemptionAction::kCancelTask);
      drop_done.Signal();
    });
    ASSERT_TRUE(WaitUntil([&]() {
      return drop_target.GetTaskRunner()
          ->GetWaitPreemptorForTesting()
          ->HasWaitersForTesting();
    }));
    dispose_now.Signal();
    ASSERT_FALSE(drop_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(drop_result, PreemptibleWaitResult::kPreempted);
    drop_worker.Join();
    drop_target.Join();
    EXPECT_GT(drop_ctx->dtor_calls.load(), 0);
    EXPECT_EQ(drop_ctx->live_count.load(), 0);
  }
}

TEST(TaskRunnerPreemptionTests, CancelTaskDroppedSynchronouslyOnCallerMayWait) {
  fml::RefPtr<fml::TaskRunner> terminated_runner;
  fml::AutoResetWaitableEvent ready;
  std::thread target_thread([&]() {
    fml::MessageLoop::EnsureInitializedForCurrentThread();
    auto& loop = fml::MessageLoop::GetCurrent();
    terminated_runner = loop.GetTaskRunner();
    terminated_runner->PostTask(
        []() { fml::MessageLoop::GetCurrent().Terminate(); });
    ready.Signal();
    loop.Run();
  });
  fml::ScopedCleanupClosure join_target([&]() {
    if (target_thread.joinable()) {
      target_thread.join();
    }
  });
  ASSERT_FALSE(ready.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  target_thread.join();

  auto unblock = std::make_shared<fml::ManualResetWaitableEvent>();
  auto dtor_waited = std::make_shared<std::atomic<bool>>(false);
  fml::AutoResetWaitableEvent dtor_started;
  fml::AutoResetWaitableEvent caller_done;
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::Thread caller("caller_sync_drop");
  fml::Thread helper("helper_sync_drop");
  fml::ScopedCleanupClosure cleanup([&]() { unblock->Signal(); });

  struct WaitingDestructor {
    WaitingDestructor(fml::AutoResetWaitableEvent* started,
                      std::shared_ptr<fml::ManualResetWaitableEvent> unblock,
                      std::shared_ptr<std::atomic<bool>> waited)
        : started(started),
          unblock(std::move(unblock)),
          waited(std::move(waited)) {}
    ~WaitingDestructor() {
      started->Signal();
      (void)unblock->WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
      waited->store(true);
    }
    fml::AutoResetWaitableEvent* started;
    std::shared_ptr<fml::ManualResetWaitableEvent> unblock;
    std::shared_ptr<std::atomic<bool>> waited;
    FML_DISALLOW_COPY_AND_ASSIGN(WaitingDestructor);
  };

  caller.GetTaskRunner()->PostTask([&]() {
    auto guard = std::make_shared<WaitingDestructor>(&dtor_started, unblock,
                                                     dtor_waited);
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        terminated_runner, [guard = std::move(guard)]() {},
        PreemptionAction::kCancelTask);
    caller_done.Signal();
  });

  ASSERT_FALSE(dtor_started.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  helper.GetTaskRunner()->PostTask([unblock]() { unblock->Signal(); });
  ASSERT_FALSE(caller_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_TRUE(dtor_waited->load());
}

TEST(TaskRunnerPreemptionTests,
     TerminateBeforeRunDropsPendingTaskWithoutHanging) {
  fml::RefPtr<fml::TaskRunner> pumped_runner;
  fml::AutoResetWaitableEvent loop_ready;
  fml::ManualResetWaitableEvent terminate_now;
  fml::AutoResetWaitableEvent terminated_event;
  fml::ManualResetWaitableEvent exit_thread;
  fml::ManualResetWaitableEvent worker_done;
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> task_ran{false};

  std::thread pumped_thread([&]() {
    fml::MessageLoop::EnsureInitializedForCurrentThread();
    auto& loop = fml::MessageLoop::GetCurrent();
    pumped_runner = loop.GetTaskRunner();
    loop_ready.Signal();
    // Wait without entering an instrumented wait so Terminate() — not
    // WaitableEvent preemption — is what wakes the worker.
    (void)WaitUntil([&]() { return terminate_now.IsSignaledForTest(); });
    loop.Terminate();
    // Calling Run() after Terminate() must be a no-op and return immediately.
    loop.Run();
    terminated_event.Signal();
    (void)WaitUntil([&]() { return exit_thread.IsSignaledForTest(); });
  });
  fml::Thread worker("worker_pumped");
  fml::ScopedCleanupClosure cleanup([&]() {
    terminate_now.Signal();
    exit_thread.Signal();
    if (pumped_thread.joinable()) {
      pumped_thread.join();
    }
    if (pumped_runner) {
      fml::ScopedTaskRunnerWaitPreemption escape(
          pumped_runner->GetWaitPreemptorForTesting());
      (void)worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
    }
  });

  ASSERT_FALSE(loop_ready.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        pumped_runner, [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return pumped_runner->GetWaitPreemptorForTesting()->HasWaitersForTesting();
  }));
  terminate_now.Signal();
  ASSERT_FALSE(
      terminated_event.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  const bool timed_out =
      worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (timed_out) {
    fml::ScopedTaskRunnerWaitPreemption escape(
        pumped_runner->GetWaitPreemptorForTesting());
    EXPECT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
  ASSERT_FALSE(timed_out);
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());

  exit_thread.Signal();
  pumped_thread.join();
}

TEST(TaskRunnerPreemptionTests, ThreadJoinPreemptsPendingTask) {
  fml::AutoResetWaitableEvent platform_busy;
  fml::ManualResetWaitableEvent enter_join;
  fml::ManualResetWaitableEvent join_done;
  std::atomic<bool> task_ran{false};
  std::atomic<PreemptibleWaitResult> result{PreemptibleWaitResult::kCompleted};
  // Declare |worker| before |platform| so |platform| joins first (completing
  // its sole worker->Join() call without racing worker's destructor).
  auto worker = std::make_unique<fml::Thread>("worker_join");
  fml::Thread platform("platform_join");
  fml::ScopedCleanupClosure cleanup([&]() {
    enter_join.Signal();
    fml::ScopedTaskRunnerWaitPreemption escape(
        platform.GetTaskRunner()->GetWaitPreemptorForTesting());
    (void)join_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  });

  platform.GetTaskRunner()->PostTask([&]() {
    platform_busy.Signal();
    if (!WaitUntil([&]() { return enter_join.IsSignaledForTest(); })) {
      return;
    }
    worker->Join();
    join_done.Signal();
  });
  ASSERT_FALSE(platform_busy.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  worker->GetTaskRunner()->PostTask([&]() {
    result.store(fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        platform.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask));
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return platform.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  enter_join.Signal();

  const bool timed_out =
      join_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  if (timed_out) {
    fml::ScopedTaskRunnerWaitPreemption escape(
        platform.GetTaskRunner()->GetWaitPreemptorForTesting());
    (void)join_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5));
  }
  EXPECT_FALSE(timed_out);
  EXPECT_EQ(result.load(), PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionDeathTest, CancelTaskEnteringBlockingWaitCrashes) {
  ScopedDeathTestStyle death_test_style("threadsafe");
  EXPECT_DEATH_IF_SUPPORTED(
      {
        fml::AutoResetWaitableEvent event;
        fml::Thread target("target");
        (void)fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target.GetTaskRunner(), [&]() { event.Wait(); },
            PreemptionAction::kCancelTask);
      },
      "kCancelTask");
}

TEST(TaskRunnerPreemptionDeathTest,
     NonMessageLoopBackedTaskRunnerOffThreadCrashes) {
  ScopedDeathTestStyle death_test_style("threadsafe");
  class FakeTaskRunner : public fml::TaskRunner {
   public:
    FakeTaskRunner() : fml::TaskRunner(nullptr) {}
    void PostTask(const fml::closure& task) override {}
    bool RunsTasksOnCurrentThread() override { return false; }
  };

  EXPECT_DEATH_IF_SUPPORTED(
      {
        auto fake_runner = fml::MakeRefCounted<FakeTaskRunner>();
        (void)fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            fake_runner, []() {}, PreemptionAction::kCancelTask);
      },
      "MessageLoop-backed");
}

TEST(TaskRunnerPreemptionDeathTest, SubsumedTargetQueueOffThreadCrashes) {
  ScopedDeathTestStyle death_test_style("threadsafe");
  EXPECT_DEATH_IF_SUPPORTED(
      {
        fml::AutoResetWaitableEvent merged;
        fml::AutoResetWaitableEvent done;
        fml::Thread owner("owner");
        fml::Thread subsumed("subsumed");
        fml::Thread worker("worker");
        owner.GetTaskRunner()->PostTask([&]() {
          fml::MessageLoopTaskQueues::GetInstance()->Merge(
              owner.GetTaskRunner()->GetTaskQueueId(),
              subsumed.GetTaskRunner()->GetTaskQueueId());
          merged.Signal();
        });
        merged.Wait();
        worker.GetTaskRunner()->PostTask([&]() {
          (void)fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
              subsumed.GetTaskRunner(), []() {}, PreemptionAction::kCancelTask);
          done.Signal();
        });
        done.Wait();
      },
      "subsumed");
}

TEST(TaskRunnerPreemptionDeathTest, NullTaskCrashes) {
  ScopedDeathTestStyle death_test_style("threadsafe");
  EXPECT_DEATH_IF_SUPPORTED(
      {
        fml::Thread target("target");
        (void)fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
            target.GetTaskRunner(), fml::closure(),
            PreemptionAction::kCancelTask);
      },
      "Task must not be null");
}

}  // namespace testing
}  // namespace fml
