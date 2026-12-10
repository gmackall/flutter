// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_AHB_SWAPCHAIN_GLES_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_AHB_SWAPCHAIN_GLES_H_

#include <memory>

#include "flutter/fml/macros.h"
#include "flutter/impeller/geometry/size.h"
#include "flutter/impeller/renderer/surface.h"
#include "flutter/impeller/toolkit/android/surface_control.h"
#include "flutter/shell/platform/android/android_context_gl_impeller.h"

namespace flutter {

class AHBSwapchainImplGLES;

//------------------------------------------------------------------------------
/// @brief      An AHardwareBuffer + ASurfaceControl swapchain for Impeller's
///             OpenGL ES backend on Android API 34+.
///
///             Renders directly into AHardwareBuffer-backed GL_TEXTURE_2D
///             images using a surfaceless EGL context (EGL_KHR_surfaceless_context)
///             and 4x on-chip MSAA (GL_EXT_multisampled_render_to_texture),
///             presenting via ASurfaceTransaction with native sync FDs
///             (EGL_ANDROID_native_fence_sync).
///
///             This avoids creating an EGLWindowSurface (eliminating expensive
///             driver window-surface allocation on eglMakeCurrent) and enables
///             zero-copy detached first-frame rendering before the ANativeWindow
///             exists.
///
class AHBSwapchainGLES final {
 public:
  enum class AttachResult {
    kFailed,
    kAttached,
    kAttachedAndPresented,
  };

  /// Returns true if the device and current GLES context support AHB +
  /// SurfaceControl swapchains with 4x implicit-resolving MSAA and native
  /// fence synchronization.
  static bool IsAvailableOnPlatform(
      const std::shared_ptr<AndroidContextGLImpeller>& android_context);

  /// Creates an attached swapchain presenting to `window`.
  /// Requires the onscreen EGL context to be current on the calling thread.
  static std::unique_ptr<AHBSwapchainGLES> Create(
      const std::shared_ptr<AndroidContextGLImpeller>& android_context,
      ANativeWindow* window);

  /// Creates a detached swapchain rendering into hardware buffers of `size`
  /// before an ANativeWindow exists.
  /// Requires the onscreen EGL context to be current on the calling thread.
  static std::unique_ptr<AHBSwapchainGLES> CreateDetached(
      const std::shared_ptr<AndroidContextGLImpeller>& android_context,
      const impeller::ISize& size);

  ~AHBSwapchainGLES();

  bool IsValid() const;

  bool IsDetached() const;

  impeller::ISize GetSize() const;

  std::unique_ptr<impeller::Surface> AcquireNextDrawable();

  void UpdateSurfaceSize(const impeller::ISize& size);

  AttachResult AttachWindow(ANativeWindow* window,
                            bool present_detached_drawable);

  void DiscardDetachedDrawable();

 private:
  AHBSwapchainGLES(
      std::shared_ptr<AndroidContextGLImpeller> android_context,
      std::shared_ptr<impeller::android::SurfaceControl> surface_control,
      const impeller::ISize& size,
      bool detached);

  std::shared_ptr<AndroidContextGLImpeller> android_context_;
  std::shared_ptr<impeller::android::SurfaceControl> surface_control_;
  std::shared_ptr<AHBSwapchainImplGLES> impl_;
  bool detached_ = false;

  FML_DISALLOW_COPY_AND_ASSIGN(AHBSwapchainGLES);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_AHB_SWAPCHAIN_GLES_H_
