// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_ANDROID_SURFACE_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_ANDROID_SURFACE_H_

#include <memory>
#include "flutter/flow/embedded_views.h"
#include "flutter/flow/surface.h"
#include "flutter/fml/macros.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/jni/platform_view_android_jni.h"
#include "flutter/shell/platform/android/surface/android_native_window.h"

namespace impeller {
class AiksContext;
class Context;
}  // namespace impeller

namespace flutter {

class AndroidExternalViewEmbedder;

class AndroidSurface {
 public:
  virtual ~AndroidSurface();

  virtual bool IsValid() const = 0;

  virtual void TeardownOnScreenContext() = 0;

  virtual std::unique_ptr<Surface> CreateGPUSurface(
      GrDirectContext* gr_context = nullptr) = 0;

  virtual bool OnScreenSurfaceResize(const DlISize& size) = 0;

  virtual bool ResourceContextMakeCurrent() = 0;

  virtual bool ResourceContextClearCurrent() = 0;

  virtual bool SetNativeWindow(
      fml::RefPtr<AndroidNativeWindow> window,
      const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) = 0;

  virtual std::unique_ptr<Surface> CreateSnapshotSurface();

  virtual std::shared_ptr<impeller::Context> GetImpellerContext();

  virtual std::shared_ptr<impeller::AiksContext> GetAiksContext() const;

  virtual void SetupImpellerSurface();

  virtual void PrewarmImpellerSurface() {}

  enum class AttachResult {
    /// The detached rendering could not be attached to the window.
    kFailed,
    /// Frames are rendered to the window now. None has been shown yet.
    kAttached,
    /// Frames are rendered to the window now, and the newest frame that was
    /// rendered before is being shown.
    kAttachedAndPresented,
  };

  //----------------------------------------------------------------------------
  /// @brief      Prepares to render frames of the given size before there is
  ///             a native window to show them in. After this succeeds,
  ///             |CreateGPUSurface| returns a surface without
  ///             |SetNativeWindow| having been called. The frames rendered to
  ///             that surface are not shown until |AttachNativeWindow|.
  ///
  /// @return     If frames can be rendered without a native window.
  ///
  virtual bool PrepareDetachedRendering(
      const DlISize& size,
      const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade);

  //----------------------------------------------------------------------------
  /// @brief      Discards the newest frame that was rendered without a native
  ///             window, so that |AttachNativeWindow| does not show it.
  ///
  virtual void DiscardDetachedFrame();

  //----------------------------------------------------------------------------
  /// @brief      Shows the frames of the surface that was created after
  ///             |PrepareDetachedRendering| in the given native window. If
  ///             the size of the window is not the size that was prepared
  ///             for, the frame that was rendered before is discarded.
  ///
  /// @param[in]  window                  The native window.
  /// @param[in]  jni_facade              The JNI facade.
  /// @param[in]  present_detached_frame  If the newest frame that was rendered
  ///                                     without the window should be shown.
  ///
  virtual AttachResult AttachNativeWindow(
      fml::RefPtr<AndroidNativeWindow> window,
      const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
      bool present_detached_frame);

 protected:
  AndroidSurface();
};

class AndroidSurfaceFactory {
 public:
  AndroidSurfaceFactory() = default;

  virtual ~AndroidSurfaceFactory() = default;

  virtual std::unique_ptr<AndroidSurface> CreateSurface() = 0;
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_ANDROID_SURFACE_H_
