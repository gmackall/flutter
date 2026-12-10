// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/surface/android_surface.h"
#include "flutter/fml/logging.h"

namespace flutter {

AndroidSurface::AndroidSurface() = default;

AndroidSurface::~AndroidSurface() = default;

std::unique_ptr<Surface> AndroidSurface::CreateSnapshotSurface() {
  return nullptr;
}

std::shared_ptr<impeller::Context> AndroidSurface::GetImpellerContext() {
  return nullptr;
}

std::shared_ptr<impeller::AiksContext> AndroidSurface::GetAiksContext() const {
  return nullptr;
}

void AndroidSurface::SetupImpellerSurface() {}

bool AndroidSurface::PrepareDetachedRendering(
    const DlISize& size,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  return false;
}

void AndroidSurface::DiscardDetachedFrame() {}

AndroidSurface::AttachResult AndroidSurface::AttachNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    bool present_detached_frame) {
  return AttachResult::kFailed;
}

}  // namespace flutter
