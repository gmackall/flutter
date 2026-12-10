// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SWAPCHAIN_SWAPCHAIN_VK_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SWAPCHAIN_SWAPCHAIN_VK_H_

#include <memory>

#include "flutter/fml/build_config.h"
#include "impeller/geometry/size.h"
#include "impeller/renderer/backend/vulkan/vk.h"
#include "impeller/renderer/command_buffer.h"
#include "impeller/renderer/context.h"
#include "impeller/renderer/surface.h"

#if FML_OS_ANDROID
#include "impeller/toolkit/android/native_window.h"
#include "impeller/toolkit/android/surface_transaction.h"
#endif  // FML_OS_ANDROID

namespace impeller {

#if FML_OS_ANDROID
using CreateTransactionCB = std::function<android::SurfaceTransaction()>;
#endif  // FML_OS_ANDROID

//------------------------------------------------------------------------------
/// @brief      A swapchain that adapts to the underlying surface going out of
///             date. If the caller cannot acquire the next drawable, it is due
///             to an unrecoverable error and the swapchain must be recreated
///             with a new surface.
///
class SwapchainVK {
 public:
  static std::shared_ptr<SwapchainVK> Create(
      const std::shared_ptr<Context>& context,
      vk::UniqueSurfaceKHR surface,
      const ISize& size,
      bool enable_msaa = true);

#if FML_OS_ANDROID
  static std::shared_ptr<SwapchainVK> Create(
      const std::shared_ptr<Context>& context,
      ANativeWindow* window,
      const CreateTransactionCB& cb,
      bool enable_msaa = true);

  //----------------------------------------------------------------------------
  /// @brief      Creates a swapchain that is not attached to a window yet.
  ///
  ///             Drawables can be acquired from and rendered to a detached
  ///             swapchain as usual. Presenting one keeps it (replacing the
  ///             one kept before) instead of showing it. Once the window is
  ///             known, |AttachWindow| shows the newest kept drawable and
  ///             makes the swapchain behave like a regular one.
  ///
  ///             This lets the first frames be rendered while the platform is
  ///             still creating the window.
  ///
  /// @return     The swapchain, or nullptr if the platform or the context do
  ///             not support swapchains that are detached from a window.
  ///
  static std::shared_ptr<SwapchainVK> CreateDetached(
      const std::shared_ptr<Context>& context,
      const ISize& size,
      const CreateTransactionCB& cb,
      bool enable_msaa = true);

  enum class AttachResult {
    /// The swapchain could not be attached to the window. It is unchanged.
    kFailed,
    /// The swapchain now presents to the window. Nothing was rendered while
    /// it was detached, so nothing has been presented yet.
    kAttached,
    /// The swapchain now presents to the window, and the newest drawable
    /// rendered while it was detached was presented.
    kAttachedAndPresented,
  };

  //----------------------------------------------------------------------------
  /// @brief      Attaches a detached swapchain to the window it presents to.
  ///             The size of the window must be the size of the swapchain.
  ///
  /// @param[in]  window                    The window.
  /// @param[in]  present_detached_drawable If the newest drawable that was
  ///                                       rendered while the swapchain was
  ///                                       detached should be presented.
  ///                                       Otherwise it is discarded.
  ///
  virtual AttachResult AttachWindow(ANativeWindow* window,
                                    bool present_detached_drawable);
#endif  // FML_OS_ANDROID

  //----------------------------------------------------------------------------
  /// @brief      Discards the drawable that a detached swapchain is keeping
  ///             to present when it is attached, if any.
  ///
  virtual void DiscardDetachedDrawable();

  //----------------------------------------------------------------------------
  /// @return     If this swapchain is not attached to a window yet. See
  ///             |CreateDetached|.
  ///
  virtual bool IsDetached() const;

  //----------------------------------------------------------------------------
  /// @return     The size of the drawables of a detached swapchain.
  ///
  virtual ISize GetDetachedSize() const;

  virtual ~SwapchainVK();

  SwapchainVK(const SwapchainVK&) = delete;

  SwapchainVK& operator=(const SwapchainVK&) = delete;

  virtual bool IsValid() const = 0;

  virtual std::unique_ptr<Surface> AcquireNextDrawable() = 0;

  virtual vk::Format GetSurfaceFormat() const = 0;

  virtual void AddFinalCommandBuffer(
      std::shared_ptr<CommandBuffer> cmd_buffer) const = 0;

  /// @brief Mark the current swapchain configuration as dirty, forcing it to be
  ///        recreated on the next frame.
  virtual void UpdateSurfaceSize(const ISize& size) = 0;

 protected:
  SwapchainVK();
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SWAPCHAIN_SWAPCHAIN_VK_H_
