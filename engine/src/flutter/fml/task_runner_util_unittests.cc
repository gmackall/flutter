// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_impl.h"
#include "flutter/fml/message_loop_task_queues.h"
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
  fml::Thread target("target");
  fml::Thread worker("worker");

  std::atomic<bool> ran_cancelable{false};
  std::atomic<bool> ran_async{false};
  std::atomic<bool> ran_inline{false};
  PreemptibleWaitResult cancelable_result = PreemptibleWaitResult::kPreempted;
  PreemptibleWaitResult async_result = PreemptibleWaitResult::kPreempted;
  PreemptibleWaitResult inline_result = PreemptibleWaitResult::kPreempted;

  fml::AutoResetWaitableEvent done;
  worker.GetTaskRunner()->PostTask([&]() {
    cancelable_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { ran_cancelable.store(true); },
        PreemptionAction::kCancelTask);
    async_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { ran_async.store(true); },
        PreemptionAction::kRunAsynchronously);
    inline_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        worker.GetTaskRunner(), [&]() { ran_inline.store(true); },
        PreemptionAction::kCancelTask);
    done.Signal();
  });

  done.Wait();
  EXPECT_EQ(cancelable_result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(async_result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(inline_result, PreemptibleWaitResult::kCompleted);
  EXPECT_TRUE(ran_cancelable.load());
  EXPECT_TRUE(ran_async.load());
  EXPECT_TRUE(ran_inline.load());
}

TEST(TaskRunnerPreemptionTests, FastPathWhenTargetAlreadyPreempted) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_blocked;
  fml::AutoResetWaitableEvent release_target;
  target.GetTaskRunner()->PostTask([&]() {
    // Enter a blocking fml wait on target (emulating platform->raster wait).
    target_blocked.Signal();
    release_target.Wait();
  });
  target_blocked.Wait();

  // Wait until target's Wait() has incremented preempt_count_.
  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()->GetWaitPreemptorForTesting()->IsPreempted();
  }));

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());

  release_target.Signal();
  // Drain target queue to verify the canceled task never runs.
  fml::AutoResetWaitableEvent drained;
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  drained.Wait();
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests, AutoResetWaitableEventPreemptsPendingTask) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  // Hold target busy (not yet waiting) so the worker posts and starts waiting.
  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent proceed_to_wait;
  fml::AutoResetWaitableEvent release_target;

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    // Spin until the worker is blocked waiting on target_preemptor.
    ASSERT_TRUE(
        WaitUntil([&]() { return proceed_to_wait.IsSignaledForTest(); }));
    // Entering AutoResetWaitableEvent::Wait() automatically preempts worker!
    release_target.Wait();
  });
  target_busy.Wait();

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(), [&]() { task_ran.store(true); },
        PreemptionAction::kCancelTask);
    worker_done.Signal();
  });

  // Wait until worker is actively waiting on target's preemptor.
  ASSERT_TRUE(WaitUntil([&]() {
    return target.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->HasWaitersForTesting();
  }));
  proceed_to_wait.Signal();

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());

  release_target.Signal();
  fml::AutoResetWaitableEvent drained;
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  drained.Wait();
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     AlreadySignaledAndZeroTimeoutWaitableEventsDoNotPreempt) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_in_loop;
  fml::AutoResetWaitableEvent allow_target_to_continue;

  target.GetTaskRunner()->PostTask([&]() {
    target_in_loop.Signal();
    ASSERT_TRUE(WaitUntil(
        [&]() { return allow_target_to_continue.IsSignaledForTest(); }));

    fml::AutoResetWaitableEvent already_signaled;
    already_signaled.Signal();
    already_signaled.Wait();

    fml::AutoResetWaitableEvent unsignaled;
    EXPECT_TRUE(unsignaled.WaitWithTimeout(fml::TimeDelta::Zero()));

    fml::ManualResetWaitableEvent manual_signaled;
    manual_signaled.Signal();
    manual_signaled.Wait();

    fml::ManualResetWaitableEvent manual_unsignaled;
    EXPECT_TRUE(manual_unsignaled.WaitWithTimeout(fml::TimeDelta::Zero()));
  });
  target_in_loop.Wait();

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;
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
     ManualResetWaitWithoutPreemptionDoesNotPreempt) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent start_no_preempt_wait;
  fml::ManualResetWaitableEvent release_target;

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(
        WaitUntil([&]() { return start_no_preempt_wait.IsSignaledForTest(); }));
    release_target.WaitWithoutPreemption();
  });
  target_busy.Wait();

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;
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
  start_no_preempt_wait.Signal();

  // Wait briefly: WaitWithoutPreemption must NOT preempt the worker.
  EXPECT_TRUE(
      worker_done.WaitWithTimeout(fml::TimeDelta::FromMilliseconds(50)));
  EXPECT_FALSE(
      target.GetTaskRunner()->GetWaitPreemptorForTesting()->IsPreempted());

  // Once released, the task completes normally.
  release_target.Signal();
  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
  EXPECT_TRUE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests, CountDownLatchPreemptsPendingTask) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent enter_latch;
  fml::CountDownLatch release_latch(1);

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return enter_latch.IsSignaledForTest(); }));
    release_latch.Wait();
  });
  target_busy.Wait();

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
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

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());

  release_latch.CountDown();
  fml::AutoResetWaitableEvent drained;
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  drained.Wait();
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests, ContendedSyncSwitchPreemptsPendingTask) {
  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::SyncSwitch sync_switch(false);

  // Worker holds the SyncSwitch shared lock while calling
  // RunNowOrPostTaskAndWaitWithPreemption onto target; target tries to call
  // SetSwitch(true) which contends on the exclusive lock and preempts worker!
  fml::AutoResetWaitableEvent worker_entered_execute;
  fml::AutoResetWaitableEvent target_queued_set_switch;
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> task_ran{false};
  fml::AutoResetWaitableEvent worker_done;

  worker.GetTaskRunner()->PostTask([&]() {
    sync_switch.Execute(fml::SyncSwitch::Handlers().SetIfFalse([&]() {
      worker_entered_execute.Signal();
      ASSERT_TRUE(WaitUntil(
          [&]() { return target_queued_set_switch.IsSignaledForTest(); }));
      result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          target.GetTaskRunner(), [&]() { task_ran.store(true); },
          PreemptionAction::kCancelTask);
    }));
    worker_done.Signal();
  });

  worker_entered_execute.Wait();
  fml::AutoResetWaitableEvent set_switch_done;
  target.GetTaskRunner()->PostTask([&]() {
    target_queued_set_switch.Signal();
    sync_switch.SetSwitch(true);
    set_switch_done.Signal();
  });

  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  ASSERT_FALSE(set_switch_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran.load());
}

TEST(TaskRunnerPreemptionTests,
     RunAsynchronouslyStillExecutesTaskAfterPreemption) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent enter_wait;
  fml::AutoResetWaitableEvent release_target;

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return enter_wait.IsSignaledForTest(); }));
    release_target.Wait();
  });
  target_busy.Wait();

  auto task_ran = std::make_shared<std::atomic<bool>>(false);
  auto task_done = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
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

  // Worker unblocks immediately without waiting for target.
  ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
  EXPECT_FALSE(task_ran->load());

  // Once target unblocks, the async task still runs on target.
  release_target.Signal();
  ASSERT_FALSE(task_done->WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  EXPECT_TRUE(task_ran->load());
}

TEST(TaskRunnerPreemptionTests, CancelTaskWaitsForCompletionOnceRunning) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent task_started;
  fml::AutoResetWaitableEvent finish_task;
  int stack_value = 0;
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;

  worker.GetTaskRunner()->PostTask([&]() {
    int local_value = 0;
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [&]() {
          task_started.Signal();
          ASSERT_TRUE(
              WaitUntil([&]() { return finish_task.IsSignaledForTest(); }));
          local_value = 42;
        },
        PreemptionAction::kCancelTask);
    stack_value = local_value;
    worker_done.Signal();
  });

  task_started.Wait();

  // Preempt target's preemptor from an external thread while the kCancelTask
  // closure is already running. Because phase == kRunning, worker MUST NOT
  // return early and destroy local_value before the closure finishes!
  {
    fml::ScopedTaskRunnerWaitPreemption external_preempt(
        target.GetTaskRunner()->GetWaitPreemptorForTesting().get());
    EXPECT_TRUE(
        worker_done.WaitWithTimeout(fml::TimeDelta::FromMilliseconds(50)));
    finish_task.Signal();
    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }

  EXPECT_EQ(result, PreemptibleWaitResult::kCompleted);
  EXPECT_EQ(stack_value, 42);
}

TEST(TaskRunnerPreemptionTests, TransitivePreemptionBreaksThreeThreadCycle) {
  fml::Thread thread_a("thread_a");
  fml::Thread thread_b("thread_b");
  fml::Thread thread_c("thread_c");

  // Thread A holds its loop, Thread B waits on Thread A via
  // RunNowOrPostTaskAndWaitWithPreemption (which marks Thread B's preemptor as
  // preempted), so Thread C's wait on Thread B is immediately preempted!
  fml::AutoResetWaitableEvent a_busy;
  fml::AutoResetWaitableEvent release_a;
  thread_a.GetTaskRunner()->PostTask([&]() {
    a_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return release_a.IsSignaledForTest(); }));
  });
  a_busy.Wait();

  fml::AutoResetWaitableEvent b_done;
  PreemptibleWaitResult b_result = PreemptibleWaitResult::kPreempted;
  thread_b.GetTaskRunner()->PostTask([&]() {
    b_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        thread_a.GetTaskRunner(), []() {}, PreemptionAction::kCancelTask);
    b_done.Signal();
  });

  ASSERT_TRUE(WaitUntil([&]() {
    return thread_b.GetTaskRunner()
        ->GetWaitPreemptorForTesting()
        ->IsPreempted();
  }));

  fml::AutoResetWaitableEvent c_done;
  PreemptibleWaitResult c_result = PreemptibleWaitResult::kCompleted;
  std::atomic<bool> c_task_ran{false};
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
  fml::Thread target("target");
  fml::Thread worker("worker");

  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent enter_wait;
  fml::AutoResetWaitableEvent release_target;

  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return enter_wait.IsSignaledForTest(); }));
    release_target.Wait();
  });
  target_busy.Wait();

  struct DestructorChecksPreemptor {
    DestructorChecksPreemptor(
        std::shared_ptr<TaskRunnerWaitPreemptor> preemptor,
        std::atomic<bool>* destroyed)
        : preemptor(std::move(preemptor)), destroyed(destroyed) {}

    std::shared_ptr<TaskRunnerWaitPreemptor> preemptor;
    std::atomic<bool>* destroyed;
    ~DestructorChecksPreemptor() {
      // Acquiring preemptor->mutex_ inside the closure destructor would
      // self-deadlock if RunNowOrPostTaskAndWaitWithPreemption destroyed the
      // canceled closure while holding target_preemptor->mutex_.
      (void)preemptor->IsPreempted();
      destroyed->store(true);
    }
  };

  std::atomic<bool> destroyed{false};
  std::atomic<bool> destroyed_before_call{true};
  std::atomic<bool> destroyed_before_return{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  worker.GetTaskRunner()->PostTask([&]() {
    // Pass the lambda directly (constructed in place with a sole shared_ptr
    // reference) so no temporary or local std::function keeps the guard alive
    // past cancellation inside RunNowOrPostTaskAndWaitWithPreemption.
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
  fml::AutoResetWaitableEvent drained;
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  drained.Wait();
  EXPECT_TRUE(destroyed.load());
}

TEST(TaskRunnerPreemptionTests,
     CancelIfPendingCancelsWhenPendingAndDetachesWhenRunning) {
  fml::Thread target("target");
  fml::Thread worker("worker");

  // Part 1: Preempted while kPending cancels the task so it never runs.
  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent enter_wait;
  fml::AutoResetWaitableEvent release_target;
  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return enter_wait.IsSignaledForTest(); }));
    release_target.Wait();
  });
  target_busy.Wait();

  auto pending_ran = std::make_shared<std::atomic<bool>>(false);
  PreemptibleWaitResult pending_result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done_1;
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
  fml::AutoResetWaitableEvent drained;
  target.GetTaskRunner()->PostTask([&]() { drained.Signal(); });
  drained.Wait();
  EXPECT_FALSE(pending_ran->load());

  // Part 2: Entering a blocking fml wait inside a running kCancelIfPending
  // closure must NOT crash; instead the worker detaches immediately with
  // kPreempted and the target closure completes once unblocked.
  auto running_unblock = std::make_shared<fml::AutoResetWaitableEvent>();
  auto running_finished = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult running_result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done_2;
  worker.GetTaskRunner()->PostTask([&]() {
    running_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [running_unblock, running_finished]() {
          running_unblock->Wait();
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
  fml::Thread target("target");
  fml::Thread worker("worker");

  auto running_unblock = std::make_shared<fml::AutoResetWaitableEvent>();
  auto running_finished = std::make_shared<fml::AutoResetWaitableEvent>();
  PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
  fml::AutoResetWaitableEvent worker_done;
  worker.GetTaskRunner()->PostTask([&]() {
    result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        target.GetTaskRunner(),
        [running_unblock, running_finished]() {
          running_unblock->Wait();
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
  fml::Thread target("target");
  fml::Thread worker("worker");

  for (bool use_manual_reset : {false, true}) {
    fml::AutoResetWaitableEvent target_busy;
    fml::AutoResetWaitableEvent enter_wait;
    fml::AutoResetWaitableEvent auto_release;
    fml::ManualResetWaitableEvent manual_release;
    fml::AutoResetWaitableEvent target_done;

    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      ASSERT_TRUE(WaitUntil([&]() { return enter_wait.IsSignaledForTest(); }));
      if (use_manual_reset) {
        EXPECT_FALSE(
            manual_release.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
      } else {
        EXPECT_FALSE(
            auto_release.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
      }
      target_done.Signal();
    });
    target_busy.Wait();

    std::atomic<bool> task_ran{false};
    PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;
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

    ASSERT_FALSE(worker_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
    EXPECT_EQ(result, PreemptibleWaitResult::kPreempted);
    EXPECT_FALSE(task_ran.load());

    if (use_manual_reset) {
      manual_release.Signal();
    } else {
      auto_release.Signal();
    }
    ASSERT_FALSE(target_done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));
  }
}

TEST(TaskRunnerPreemptionTests,
     UncontendedSyncSwitchExecuteDoesNotSpuriouslyPreempt) {
  fml::Thread target("target");
  fml::Thread worker("worker");
  fml::SyncSwitch sync_switch(false);

  // SyncSwitch::Execute uses try_lock_shared() on the fast path; an
  // uncontended Execute() on the target thread must not spuriously preempt a
  // waiting worker.
  fml::AutoResetWaitableEvent target_busy;
  fml::AutoResetWaitableEvent run_execute;
  target.GetTaskRunner()->PostTask([&]() {
    target_busy.Signal();
    ASSERT_TRUE(WaitUntil([&]() { return run_execute.IsSignaledForTest(); }));
    sync_switch.Execute(fml::SyncSwitch::Handlers().SetIfFalse([]() {}));
  });
  target_busy.Wait();

  std::atomic<bool> task_ran{false};
  PreemptibleWaitResult result = PreemptibleWaitResult::kPreempted;
  fml::AutoResetWaitableEvent worker_done;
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
     TerminatedTargetLoopDropsTaskAndReturnsPreemptedWithoutHanging) {
  fml::Thread worker("worker");

  // Case 1: Target loop's task queue is disposed while the worker is actively
  // waiting on a pending task (the exact drop path MessageLoopImpl::DoRun uses
  // on shutdown). The drop guard must wake the worker with kPreempted.
  {
    fml::Thread target("target_dispose");
    fml::AutoResetWaitableEvent target_busy;
    fml::AutoResetWaitableEvent dispose_now;
    target.GetTaskRunner()->PostTask([&]() {
      target_busy.Signal();
      ASSERT_TRUE(WaitUntil([&]() { return dispose_now.IsSignaledForTest(); }));
      fml::MessageLoopTaskQueues::GetInstance()->DisposeTasks(
          target.GetTaskRunner()->GetTaskQueueId());
    });
    target_busy.Wait();

    auto task_ran = std::make_shared<std::atomic<bool>>(false);
    PreemptibleWaitResult result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;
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
  // synchronously inside PostTask and must return kPreempted immediately.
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
    loop_ready.Wait();
    target_thread.join();

    auto task_ran = std::make_shared<std::atomic<bool>>(false);
    PreemptibleWaitResult after_term_result = PreemptibleWaitResult::kCompleted;
    fml::AutoResetWaitableEvent worker_done;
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
}

namespace {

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

TEST(TaskRunnerPreemptionDeathTest, CancelTaskEnteringBlockingWaitCrashes) {
  ScopedDeathTestStyle death_test_style("threadsafe");
  EXPECT_DEATH_IF_SUPPORTED(
      {
        fml::Thread target("target");
        fml::AutoResetWaitableEvent event;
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

}  // namespace testing
}  // namespace fml
