// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/common/task_runners.h"

#include <utility>

#include "flutter/fml/logging.h"

namespace flutter {

TaskRunners::TaskRunners(std::string label,
                         fml::RefPtr<fml::TaskRunner> platform,
                         fml::RefPtr<fml::TaskRunner> raster,
                         fml::RefPtr<fml::TaskRunner> ui,
                         fml::RefPtr<fml::TaskRunner> io)
    : label_(std::move(label)),
      platform_(std::move(platform)),
      raster_(std::move(raster)),
      ui_(std::move(ui)),
      io_(std::move(io)),
      platform_wait_preemptor_(PlatformWaitPreemptor::Create()) {}

TaskRunners::TaskRunners(const TaskRunners& other) = default;

TaskRunners::~TaskRunners() = default;

const std::string& TaskRunners::GetLabel() const {
  return label_;
}

fml::RefPtr<fml::TaskRunner> TaskRunners::GetPlatformTaskRunner() const {
  return platform_;
}

fml::RefPtr<fml::TaskRunner> TaskRunners::GetUITaskRunner() const {
  return ui_;
}

fml::RefPtr<fml::TaskRunner> TaskRunners::GetIOTaskRunner() const {
  return io_;
}

fml::RefPtr<fml::TaskRunner> TaskRunners::GetRasterTaskRunner() const {
  return raster_;
}

bool TaskRunners::IsValid() const {
  return platform_ && raster_ && ui_ && io_;
}

ScopedPlatformBlockingWait TaskRunners::EnterPlatformBlockingWait() const {
  if (!platform_ || !platform_wait_preemptor_ ||
      !platform_->RunsTasksOnCurrentThread()) {
    return ScopedPlatformBlockingWait();
  }
  return platform_wait_preemptor_->EnterBlockingWait();
}

PlatformWaitResult TaskRunners::RunOnPlatformThreadWithPreemption(
    fml::closure task,
    PlatformWaitPreemptionAction action) const {
  FML_CHECK(platform_);
  FML_CHECK(platform_wait_preemptor_ != nullptr);
  FML_CHECK(task != nullptr);
  auto boxed_task = std::make_unique<fml::closure>(std::move(task));
  // Clear the parameter immediately so libc++'s SBO std::function move does
  // not retain an extra copy of user captures in this stack frame.
  task = nullptr;
  return platform_wait_preemptor_->RunNowOrPostTaskAndWait(
      platform_, std::move(boxed_task), action);
}

const std::shared_ptr<PlatformWaitPreemptor>&
TaskRunners::GetPlatformWaitPreemptor() const {
  return platform_wait_preemptor_;
}

}  // namespace flutter
