// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_swapchain_vk.h"

#include "flutter/fml/trace_event.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"
#include "impeller/renderer/backend/vulkan/formats_vk.h"
#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_formats.h"
#include "third_party/vulkan-deps/vulkan-headers/src/include/vulkan/vulkan_enums.hpp"

namespace impeller {

bool AHBSwapchainVK::IsAvailableOnPlatform() {
  return android::SurfaceControl::IsAvailableOnPlatform() &&
         android::HardwareBuffer::IsAvailableOnPlatform();
}

AHBSwapchainVK::AHBSwapchainVK(
    const std::shared_ptr<Context>& context,
    const std::shared_ptr<android::SurfaceControl>& surface_control,
    const CreateTransactionCB& cb,
    const ISize& size,
    bool enable_msaa,
    bool detached)
    : context_(context),
      surface_control_(surface_control),
      enable_msaa_(enable_msaa),
      cb_(cb),
      detached_(detached) {
  UpdateSurfaceSize(size);
}

AHBSwapchainVK::~AHBSwapchainVK() = default;

// |SwapchainVK|
bool AHBSwapchainVK::IsValid() const {
  return impl_ ? impl_->IsValid() : false;
}

// |SwapchainVK|
std::unique_ptr<Surface> AHBSwapchainVK::AcquireNextDrawable() {
  if (!IsValid()) {
    return nullptr;
  }

  TRACE_EVENT0("impeller", __FUNCTION__);
  return impl_->AcquireNextDrawable();
}

// |SwapchainVK|
vk::Format AHBSwapchainVK::GetSurfaceFormat() const {
  return IsValid()
             ? ToVKImageFormat(ToPixelFormat(impl_->GetDescriptor().format))
             : vk::Format::eUndefined;
}

// |SwapchainVK|
void AHBSwapchainVK::AddFinalCommandBuffer(
    std::shared_ptr<CommandBuffer> cmd_buffer) const {
  return impl_->AddFinalCommandBuffer(cmd_buffer);
}

// |SwapchainVK|
void AHBSwapchainVK::UpdateSurfaceSize(const ISize& size) {
  if (impl_ && impl_->GetSize() == size) {
    return;
  }
  TRACE_EVENT0("impeller", __FUNCTION__);
  auto impl = AHBSwapchainImplVK::Create(context_,          //
                                         surface_control_,  //
                                         cb_,               //
                                         size,              //
                                         enable_msaa_,      //
                                         detached_          //
  );
  if (!impl || !impl->IsValid()) {
    VALIDATION_LOG << "Could not resize swapchain to size: " << size;
    return;
  }
  impl_ = std::move(impl);
}

// |SwapchainVK|
bool AHBSwapchainVK::IsDetached() const {
  return detached_;
}

// |SwapchainVK|
ISize AHBSwapchainVK::GetDetachedSize() const {
  return impl_ ? impl_->GetSize() : ISize{};
}

// |SwapchainVK|
SwapchainVK::AttachResult AHBSwapchainVK::AttachWindow(
    ANativeWindow* window,
    bool present_detached_drawable) {
  if (!detached_ || !IsValid() || !window) {
    return AttachResult::kFailed;
  }
  TRACE_EVENT0("impeller", "AHBSwapchainVK::AttachWindow");
  auto surface_control = std::shared_ptr<android::SurfaceControl>(
      android::SurfaceControl::Create(window, "ImpellerSurface"));
  if (!surface_control || !surface_control->IsValid()) {
    return AttachResult::kFailed;
  }
  surface_control_ = std::move(surface_control);
  detached_ = false;
  return impl_->AttachSurfaceControl(surface_control_,
                                     present_detached_drawable)
             ? AttachResult::kAttachedAndPresented
             : AttachResult::kAttached;
}

// |SwapchainVK|
void AHBSwapchainVK::DiscardDetachedDrawable() {
  if (impl_) {
    impl_->DiscardPendingPresent();
  }
}

}  // namespace impeller
