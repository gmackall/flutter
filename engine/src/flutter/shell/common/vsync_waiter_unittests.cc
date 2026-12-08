// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#define FML_USED_ON_EMBEDDER

#include <initializer_list>
#include <vector>

#include "flutter/common/settings.h"
#include "flutter/common/task_runners.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/shell/common/switches.h"

#include "gtest/gtest.h"
#include "thread_host.h"
#include "vsync_waiter.h"

namespace flutter {
namespace testing {

class TestVsyncWaiter : public VsyncWaiter {
 public:
  explicit TestVsyncWaiter(const TaskRunners& task_runners)
      : VsyncWaiter(task_runners) {}

  int await_vsync_call_count_ = 0;
  std::function<void()> on_before_vsync_callback_;

  void FireForTest(fml::TimePoint start_time, fml::TimePoint target_time) {
    FireCallback(start_time, target_time);
  }

 protected:
  void AwaitVSync() override { await_vsync_call_count_++; }

  void OnBeforeVsyncCallback() override {
    if (on_before_vsync_callback_) {
      on_before_vsync_callback_();
    }
  }
};

TEST(VsyncWaiterTest, OnBeforeVsyncCallbackRunsOnUiThreadBeforeCallback) {
  ThreadHost thread_host("io.flutter.test.VsyncWaiterTest.",
                         ThreadHost::Type::kPlatform | ThreadHost::Type::kUi);
  TaskRunners task_runners("test", thread_host.platform_thread->GetTaskRunner(),
                           nullptr, thread_host.ui_thread->GetTaskRunner(),
                           nullptr);
  auto waiter = std::make_shared<TestVsyncWaiter>(task_runners);
  std::vector<int> order;
  bool hook_on_ui_thread = false;
  fml::AutoResetWaitableEvent done;

  waiter->on_before_vsync_callback_ = [&]() {
    hook_on_ui_thread =
        task_runners.GetUITaskRunner()->RunsTasksOnCurrentThread();
    order.push_back(1);
  };
  waiter->AsyncWaitForVsync([&](std::unique_ptr<FrameTimingsRecorder>) {
    order.push_back(2);
    done.Signal();
  });

  const auto now = fml::TimePoint::Now();
  waiter->FireForTest(now, now + fml::TimeDelta::FromMilliseconds(16));
  ASSERT_FALSE(done.WaitWithTimeout(fml::TimeDelta::FromSeconds(5)));

  EXPECT_TRUE(hook_on_ui_thread);
  EXPECT_EQ(order, (std::vector<int>{1, 2}));
}

}  // namespace testing
}  // namespace flutter
