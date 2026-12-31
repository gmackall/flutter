// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_COMMON_TASK_RUNNERS_H_
#define FLUTTER_COMMON_TASK_RUNNERS_H_

#include <memory>
#include <string>

#include "flutter/common/platform_wait_preemptor.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/macros.h"
#include "flutter/fml/task_runner.h"

namespace flutter {

class TaskRunners {
 public:
  TaskRunners(std::string label,
              fml::RefPtr<fml::TaskRunner> platform,
              fml::RefPtr<fml::TaskRunner> raster,
              fml::RefPtr<fml::TaskRunner> ui,
              fml::RefPtr<fml::TaskRunner> io);

  TaskRunners(const TaskRunners& other);

  ~TaskRunners();

  const std::string& GetLabel() const;

  fml::RefPtr<fml::TaskRunner> GetPlatformTaskRunner() const;

  fml::RefPtr<fml::TaskRunner> GetUITaskRunner() const;

  fml::RefPtr<fml::TaskRunner> GetIOTaskRunner() const;

  fml::RefPtr<fml::TaskRunner> GetRasterTaskRunner() const;

  bool IsValid() const;

  /// Marks the platform thread as blocked in a synchronization wait (such as
  /// waiting on the raster, UI, or IO thread), preempting any off-thread caller
  /// waiting in |RunOnPlatformThreadWithPreemption|.
  ///
  /// Returns an inactive no-op guard if the current thread is not the platform
  /// task runner's thread.
  [[nodiscard]] ScopedPlatformBlockingWait EnterPlatformBlockingWait() const;

  /// Runs |task| on the platform task runner and waits for completion unless
  /// the platform thread is in (or enters) |EnterPlatformBlockingWait| (or the
  /// platform runner drops the unexecuted task), in which case the wait is
  /// preempted and returns |PlatformWaitResult::kPreempted|.
  ///
  /// CONTRACT: Every caller MUST handle |PlatformWaitResult::kPreempted| and
  /// continue execution safely without |task|'s side effects. When |action| is
  /// |PlatformWaitPreemptionAction::kCancelTask|, |task| (and its destructor on
  /// the platform thread) must not call |EnterPlatformBlockingWait|. When
  /// |action| is |PlatformWaitPreemptionAction::kRunAsynchronously|, |task|
  /// must be drop-safe: its captures must not re-enter FML task queue APIs on
  /// destruction, including transitively releasing the last reference to
  /// another |fml::TaskRunner| or |fml::MessageLoopImpl|. Owners relying on
  /// preemption must ensure the platform thread either continues pumping its
  /// loop or holds an |EnterPlatformBlockingWait()| guard across quiescing.
  [[nodiscard]] PlatformWaitResult RunOnPlatformThreadWithPreemption(
      fml::closure task,
      PlatformWaitPreemptionAction action =
          PlatformWaitPreemptionAction::kCancelTask) const;

  const std::shared_ptr<PlatformWaitPreemptor>& GetPlatformWaitPreemptor()
      const;

 private:
  const std::string label_;
  fml::RefPtr<fml::TaskRunner> platform_;
  fml::RefPtr<fml::TaskRunner> raster_;
  fml::RefPtr<fml::TaskRunner> ui_;
  fml::RefPtr<fml::TaskRunner> io_;
  std::shared_ptr<PlatformWaitPreemptor> platform_wait_preemptor_;
};

}  // namespace flutter

#endif  // FLUTTER_COMMON_TASK_RUNNERS_H_
