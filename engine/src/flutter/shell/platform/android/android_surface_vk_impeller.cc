// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_surface_vk_impeller.h"

#include <memory>
#include <utility>

#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/trace_event.h"
#include "flutter/impeller/renderer/backend/vulkan/context_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/swapchain/swapchain_vk.h"
#include "flutter/impeller/typographer/backends/skia/typographer_context_skia.h"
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

void AndroidSurfaceVKImpeller::SetupImpellerSurface() {
  if (!is_valid_ || !surface_context_vk_ || !surface_context_vk_->IsValid() ||
      aiks_context_) {
    return;
  }
  prewarmed_color_format_ =
      surface_context_vk_->GetCapabilities()->GetDefaultColorFormat();
  auto aiks_context = std::make_shared<impeller::AiksContext>(
      surface_context_vk_, impeller::TypographerContextSkia::Make());
  if (aiks_context->IsValid()) {
    aiks_context_ = std::move(aiks_context);
  }
}

void AndroidSurfaceVKImpeller::TeardownOnScreenContext() {
  if (aiks_context_) {
    aiks_context_->ClearRenderTargetCache();
    aiks_context_->GetContentContext().ResetTransientsBuffers();
  }
  surface_context_vk_->TeardownSwapchain();
}

void AndroidSurfaceVKImpeller::PrewarmImpellerSurface() {
  if (!is_valid_ || !surface_context_vk_ || !surface_context_vk_->IsValid()) {
    return;
  }
  TRACE_EVENT0("flutter", "AndroidSurfaceVKImpeller::PrewarmImpellerSurface");
  SetupImpellerSurface();
}

std::unique_ptr<Surface> AndroidSurfaceVKImpeller::CreateGPUSurface(
    GrDirectContext* gr_context) {
  if (!IsValid()) {
    return nullptr;
  }

  // Frames can be rendered to a detached swapchain before there is a window.
  const bool has_window = native_window_ && native_window_->IsValid();
  if (!has_window && detached_swapchain_.expired()) {
    return nullptr;
  }

  if (aiks_context_ &&
      surface_context_vk_->GetCapabilities()->GetDefaultColorFormat() !=
          prewarmed_color_format_) {
    aiks_context_.reset();
  }
  if (!aiks_context_) {
    SetupImpellerSurface();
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

namespace {
impeller::CreateTransactionCB MakeCreateTransactionCB(
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  return [jni_facade = jni_facade]() {
    FML_CHECK(jni_facade) << "JNI was nullptr";
    std::function<void()> publish_callback;
    ASurfaceTransaction* tx = jni_facade->createTransaction(publish_callback);
    if (tx == nullptr) {
      return impeller::android::SurfaceTransaction();
    }
    return impeller::android::SurfaceTransaction(tx,
                                                 std::move(publish_callback));
  };
}
}  // namespace

bool AndroidSurfaceVKImpeller::PrepareDetachedRendering(
    const DlISize& size,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (!IsValid() || native_window_ || size.IsEmpty()) {
    return false;
  }
  auto swapchain = impeller::SwapchainVK::CreateDetached(
      std::reinterpret_pointer_cast<impeller::Context>(
          surface_context_vk_->GetParent()),
      impeller::ISize{size.width, size.height},
      MakeCreateTransactionCB(jni_facade));
  if (!swapchain) {
    return false;
  }
  detached_swapchain_ = swapchain;
  if (!surface_context_vk_->SetSwapchain(std::move(swapchain))) {
    detached_swapchain_.reset();
    return false;
  }
  // Pre-allocate the initial 4096x1024 alpha glyph atlas AFTER SetSwapchain
  // has kicked off async Adreno MSAA prewarming so both overlap on separate
  // threads instead of delaying AcquireNextDrawable().
  if (aiks_context_) {
    if (const auto& lazy_glyph_atlas =
            aiks_context_->GetContentContext().GetLazyGlyphAtlas()) {
      lazy_glyph_atlas->PreallocateInitialAlphaAtlas(*surface_context_vk_);
    }
  }
  return true;
}

void AndroidSurfaceVKImpeller::DiscardDetachedFrame() {
  if (auto swapchain = detached_swapchain_.lock()) {
    swapchain->DiscardDetachedDrawable();
  }
}

AndroidSurface::AttachResult AndroidSurfaceVKImpeller::AttachNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    bool present_detached_frame) {
  std::shared_ptr<impeller::SwapchainVK> swapchain = detached_swapchain_.lock();
  detached_swapchain_.reset();
  if (!window || !window->IsValid()) {
    return AttachResult::kFailed;
  }
  if (swapchain && swapchain->IsDetached()) {
    const DlISize window_size = window->GetSize();
    if (swapchain->GetDetachedSize() ==
        impeller::ISize{window_size.width, window_size.height}) {
      switch (swapchain->AttachWindow(window->handle(),
                                      present_detached_frame)) {
        case impeller::SwapchainVK::AttachResult::kAttachedAndPresented:
          native_window_ = std::move(window);
          return AttachResult::kAttachedAndPresented;
        case impeller::SwapchainVK::AttachResult::kAttached:
          native_window_ = std::move(window);
          return AttachResult::kAttached;
        case impeller::SwapchainVK::AttachResult::kFailed:
          break;
      }
    }
  }
  // The window is not what the detached swapchain was prepared for. Replace
  // it with a swapchain for the window. The surface that renders to the
  // swapchain of |surface_context_vk_| is kept.
  swapchain.reset();
  return SetNativeWindow(std::move(window), jni_facade)
             ? AttachResult::kAttached
             : AttachResult::kFailed;
}

bool AndroidSurfaceVKImpeller::SetNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (window && (native_window_ == window)) {
    return OnScreenSurfaceResize(window->GetSize());
  }

  native_window_ = nullptr;
  detached_swapchain_.reset();

  if (!window || !window->IsValid()) {
    return false;
  }

  impeller::CreateTransactionCB cb = MakeCreateTransactionCB(jni_facade);

  auto swapchain = impeller::SwapchainVK::Create(
      std::reinterpret_pointer_cast<impeller::Context>(
          surface_context_vk_->GetParent()),
      window->handle(), cb);

  if (surface_context_vk_->SetSwapchain(std::move(swapchain))) {
    native_window_ = std::move(window);
    return true;
  }

  return false;
}

std::shared_ptr<impeller::Context>
AndroidSurfaceVKImpeller::GetImpellerContext() {
  return surface_context_vk_;
}

std::shared_ptr<impeller::AiksContext>
AndroidSurfaceVKImpeller::GetAiksContext() const {
  return aiks_context_;
}

}  // namespace flutter
