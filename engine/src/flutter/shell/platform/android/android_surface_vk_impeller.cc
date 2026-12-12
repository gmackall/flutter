// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_surface_vk_impeller.h"

#include <memory>
#include <utility>

#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_task_queues.h"
#include "flutter/fml/time/time_point.h"
#include "flutter/fml/trace_event.h"
#include "flutter/impeller/renderer/backend/vulkan/context_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/swapchain/swapchain_vk.h"
#include "flutter/shell/gpu/gpu_surface_vulkan_impeller.h"
#include "flutter/vulkan/vulkan_native_surface_android.h"
#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_swapchain_vk.h"
#include "impeller/toolkit/android/surface_transaction.h"

namespace flutter {

AndroidSurfaceVKImpeller::AndroidSurfaceVKImpeller(
    const std::shared_ptr<AndroidContextVKImpeller>& android_context) {
  is_valid_ = android_context->IsValid();

  auto& context_vk =
      impeller::ContextVK::Cast(*android_context->GetImpellerContext());
  surface_context_vk_ = context_vk.CreateSurfaceContext();
}

AndroidSurfaceVKImpeller::~AndroidSurfaceVKImpeller() = default;

bool AndroidSurfaceVKImpeller::IsValid() const {
  return is_valid_;
}

void AndroidSurfaceVKImpeller::PrewarmImpellerSurface() {
  if (!is_valid_ || !surface_context_vk_ || !surface_context_vk_->IsValid() ||
      aiks_context_) {
    return;
  }
  TRACE_EVENT0("flutter", "AndroidSurfaceVKImpeller::PrewarmImpellerSurface");
  const impeller::PixelFormat color_format =
      surface_context_vk_->GetCapabilities()->GetDefaultColorFormat();
  auto aiks_context =
      GPUSurfaceVulkanImpeller::CreateAiksContext(surface_context_vk_);
  if (aiks_context && aiks_context->IsValid()) {
    aiks_context_ = std::move(aiks_context);
    aiks_color_format_ = color_format;
    if (const auto& lazy_glyph_atlas =
            aiks_context_->GetContentContext().GetLazyGlyphAtlas()) {
      lazy_glyph_atlas->PreallocateInitialAlphaAtlas(*surface_context_vk_);
    }
  }
}

void AndroidSurfaceVKImpeller::TeardownOnScreenContext() {
  if (aiks_context_) {
    aiks_context_->ClearRenderTargetCache();
    aiks_context_->ClearCachedTextures();
    aiks_context_->GetContentContext().ResetTransientsBuffers();
  }
  surface_context_vk_->TeardownSwapchain();
}

std::unique_ptr<Surface> AndroidSurfaceVKImpeller::CreateGPUSurface(
    GrDirectContext* gr_context) {
  if (!IsValid()) {
    return nullptr;
  }

  if (!native_window_ || !native_window_->IsValid()) {
    return nullptr;
  }

  const impeller::PixelFormat current_color_format =
      surface_context_vk_->GetCapabilities()->GetDefaultColorFormat();
  if (aiks_context_ && aiks_color_format_ != current_color_format) {
    aiks_context_.reset();
  }
  if (!aiks_context_) {
    auto aiks_context =
        GPUSurfaceVulkanImpeller::CreateAiksContext(surface_context_vk_);
    if (aiks_context && aiks_context->IsValid()) {
      aiks_context_ = std::move(aiks_context);
      aiks_color_format_ = current_color_format;
    }
  }

  std::unique_ptr<GPUSurfaceVulkanImpeller> gpu_surface =
      std::make_unique<GPUSurfaceVulkanImpeller>(
          nullptr, surface_context_vk_, /*render_to_surface=*/true,
          aiks_context_);

  if (!gpu_surface->IsValid()) {
    return nullptr;
  }

  return gpu_surface;
}

bool AndroidSurfaceVKImpeller::OnScreenSurfaceResize(const DlISize& size) {
  surface_context_vk_->UpdateSurfaceSize(
      impeller::ISize{size.width, size.height});
  return true;
}

bool AndroidSurfaceVKImpeller::ResourceContextMakeCurrent() {
  return true;
}

bool AndroidSurfaceVKImpeller::ResourceContextClearCurrent() {
  return true;
}

bool AndroidSurfaceVKImpeller::SetNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (window && (native_window_ == window)) {
    return OnScreenSurfaceResize(window->GetSize());
  }

  native_window_ = nullptr;

  if (!window || !window->IsValid()) {
    return false;
  }

  impeller::CreateTransactionCB cb = [jni_facade = jni_facade]() {
    FML_CHECK(jni_facade) << "JNI was nullptr";
    std::function<void()> publish_callback;
    ASurfaceTransaction* tx = jni_facade->createTransaction(publish_callback);
    if (tx == nullptr) {
      return impeller::android::SurfaceTransaction();
    }
    return impeller::android::SurfaceTransaction(tx,
                                                 std::move(publish_callback));
  };

  auto swapchain = impeller::SwapchainVK::Create(
      std::reinterpret_pointer_cast<impeller::Context>(
          surface_context_vk_->GetParent()),
      window->handle(), cb);

  if (surface_context_vk_->SetSwapchain(std::move(swapchain))) {
    native_window_ = std::move(window);
    PrewarmSwapchainSoon();
    return true;
  }

  return false;
}

void AndroidSurfaceVKImpeller::PrewarmSwapchainSoon() {
  // This runs on the raster thread. Once a new surface is available, the raster
  // thread typically has nothing to do until the UI thread has built the next
  // frame. Use that time to create the resources the first frame would
  // otherwise create lazily, on its critical path. A separate task is used so
  // that this work never delays the caller (which may be waited on by the
  // platform thread). Any frame posted in the meantime runs right after it and
  // would have had to create the same resources anyway.
  if (!fml::MessageLoop::IsInitializedForCurrentThread()) {
    return;
  }
  const fml::TaskQueueId current_queue =
      fml::MessageLoop::GetCurrentTaskQueueId();
  auto task_queues = fml::MessageLoopTaskQueues::GetInstance();
  // If this loop currently runs another thread's tasks (the raster and platform
  // threads are dynamically merged), the threads could be un-merged before the
  // task below runs, and it would then race with frames on the raster thread.
  // Skip the optimization in that case.
  if (!task_queues->GetSubsumedTaskQueueId(current_queue).empty()) {
    return;
  }
  task_queues->RegisterTask(
      current_queue,
      [weak_surface_context =
           std::weak_ptr<impeller::SurfaceContextVK>(surface_context_vk_)]() {
        if (auto surface_context = weak_surface_context.lock()) {
          TRACE_EVENT0("flutter", "AndroidSurfaceVKImpeller::PrewarmSwapchain");
          surface_context->PrewarmSwapchain();
        }
      },
      fml::TimePoint::Now());
}

std::shared_ptr<impeller::Context>
AndroidSurfaceVKImpeller::GetImpellerContext() {
  return surface_context_vk_;
}

}  // namespace flutter
