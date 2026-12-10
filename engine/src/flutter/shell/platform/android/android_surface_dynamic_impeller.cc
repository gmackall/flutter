// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_surface_dynamic_impeller.h"

#include <memory>

#include "flutter/fml/memory/ref_ptr.h"

namespace flutter {

AndroidSurfaceDynamicImpeller::AndroidSurfaceDynamicImpeller(
    std::shared_ptr<AndroidContextDynamicImpeller>& android_context)
    : android_context_(android_context) {}

AndroidSurfaceDynamicImpeller::~AndroidSurfaceDynamicImpeller() = default;

bool AndroidSurfaceDynamicImpeller::IsValid() const {
  return true;
}

void AndroidSurfaceDynamicImpeller::TeardownOnScreenContext() {
  if (vulkan_surface_) {
    vulkan_surface_->TeardownOnScreenContext();
  } else if (gl_surface_) {
    gl_surface_->TeardownOnScreenContext();
  }
}

std::unique_ptr<Surface> AndroidSurfaceDynamicImpeller::CreateGPUSurface(
    GrDirectContext* gr_context) {
  if (vulkan_surface_) {
    if (window_) {
      vulkan_surface_->SetNativeWindow(window_, jni_facade_);
    }
    return vulkan_surface_->CreateGPUSurface(gr_context);
  }
  if (gl_surface_) {
    if (window_) {
      gl_surface_->SetNativeWindow(window_, jni_facade_);
    }
    return gl_surface_->CreateGPUSurface(gr_context);
  }
  return nullptr;
}

void AndroidSurfaceDynamicImpeller::SetupImpellerSurface() {
  // This runs on the raster thread as part of |SetupImpellerContext|, so the
  // contexts are read directly instead of going through |RenderingApi|, which
  // blocks until that very setup completes.
  if (auto vk_context = android_context_->GetVKContext()) {
    vulkan_surface_ = std::make_unique<AndroidSurfaceVKImpeller>(vk_context);
    vulkan_surface_->SetupImpellerSurface();
  } else if (auto gl_context = android_context_->GetGLContext()) {
    gl_surface_ = std::make_unique<AndroidSurfaceGLImpeller>(gl_context);
  } else {
    FML_UNREACHABLE();
  }
}

void AndroidSurfaceDynamicImpeller::PrewarmImpellerSurface() {
  if (vulkan_surface_) {
    vulkan_surface_->PrewarmImpellerSurface();
  } else if (gl_surface_) {
    gl_surface_->PrewarmImpellerSurface();
  }
}

bool AndroidSurfaceDynamicImpeller::OnScreenSurfaceResize(const DlISize& size) {
  if (vulkan_surface_) {
    return vulkan_surface_->OnScreenSurfaceResize(size);
  }
  if (gl_surface_) {
    return gl_surface_->OnScreenSurfaceResize(size);
  }
  return false;
}

bool AndroidSurfaceDynamicImpeller::ResourceContextMakeCurrent() {
  if (vulkan_surface_) {
    return vulkan_surface_->ResourceContextMakeCurrent();
  }
  if (gl_surface_) {
    return gl_surface_->ResourceContextMakeCurrent();
  }
  return false;
}

bool AndroidSurfaceDynamicImpeller::ResourceContextClearCurrent() {
  if (vulkan_surface_) {
    return vulkan_surface_->ResourceContextClearCurrent();
  }
  if (gl_surface_) {
    return gl_surface_->ResourceContextClearCurrent();
  }
  return false;
}

bool AndroidSurfaceDynamicImpeller::SetNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (vulkan_surface_) {
    return vulkan_surface_->SetNativeWindow(window, jni_facade);
  }
  if (gl_surface_) {
    return gl_surface_->SetNativeWindow(window, jni_facade);
  }
  window_ = window;
  jni_facade_ = jni_facade;
  return true;
}

bool AndroidSurfaceDynamicImpeller::PrepareDetachedRendering(
    const DlISize& size,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (vulkan_surface_) {
    return vulkan_surface_->PrepareDetachedRendering(size, jni_facade);
  }
  if (gl_surface_) {
    return gl_surface_->PrepareDetachedRendering(size, jni_facade);
  }
  return false;
}

void AndroidSurfaceDynamicImpeller::DiscardDetachedFrame() {
  if (vulkan_surface_) {
    vulkan_surface_->DiscardDetachedFrame();
  } else if (gl_surface_) {
    gl_surface_->DiscardDetachedFrame();
  }
}

AndroidSurface::AttachResult AndroidSurfaceDynamicImpeller::AttachNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    bool present_detached_frame) {
  if (vulkan_surface_) {
    return vulkan_surface_->AttachNativeWindow(std::move(window), jni_facade,
                                               present_detached_frame);
  }
  if (gl_surface_) {
    return gl_surface_->AttachNativeWindow(std::move(window), jni_facade,
                                           present_detached_frame);
  }
  return AttachResult::kFailed;
}

std::unique_ptr<Surface>
AndroidSurfaceDynamicImpeller::CreateSnapshotSurface() {
  if (vulkan_surface_) {
    return vulkan_surface_->CreateSnapshotSurface();
  }
  if (gl_surface_) {
    return gl_surface_->CreateSnapshotSurface();
  }
  return nullptr;
}

std::shared_ptr<impeller::Context>
AndroidSurfaceDynamicImpeller::GetImpellerContext() {
  return android_context_->GetImpellerContext();
}

std::shared_ptr<impeller::AiksContext>
AndroidSurfaceDynamicImpeller::GetAiksContext() const {
  if (vulkan_surface_) {
    return vulkan_surface_->GetAiksContext();
  }
  return nullptr;
}

}  // namespace flutter
