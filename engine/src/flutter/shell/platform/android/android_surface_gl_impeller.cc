// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_surface_gl_impeller.h"

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#include "flutter/common/graphics/gl_context_switch.h"
#include "flutter/fml/logging.h"
#include "flutter/impeller/renderer/backend/gles/context_gles.h"
#include "flutter/impeller/renderer/backend/gles/description_gles.h"
#include "flutter/impeller/toolkit/egl/surface.h"
#include "flutter/shell/gpu/gpu_surface_gl_impeller.h"

namespace flutter {

namespace {

// The driver crash has only been observed on Android 10 (API 29) and below.
bool IsAffectedSdkVersion(int sdk_version) {
  return sdk_version > 0 && sdk_version <= 29;
}

bool IsKnownBadMediaTekPlatform(std::string_view platform) {
  return platform.starts_with("mt6762") || platform.starts_with("mt6765") ||
         platform.starts_with("MT6762") || platform.starts_with("MT6765");
}

#if defined(__ANDROID__)
std::string GetSystemProperty(const char* name) {
  char value[PROP_VALUE_MAX];
  int length = __system_property_get(name, value);
  return length > 0 ? std::string(value, length) : std::string();
}
#endif  // defined(__ANDROID__)

bool ShouldClearContextBetweenFramesOnThisDevice(
    const std::shared_ptr<impeller::Context>& context) {
#if defined(__ANDROID__)
  const int sdk_version =
      atoi(GetSystemProperty("ro.build.version.sdk").c_str());
  // Quick out for the common case so newer devices skip the other lookups.
  if (!IsAffectedSdkVersion(sdk_version)) {
    return false;
  }
  const std::string gl_renderer = GetGLRendererString(context);
  const std::string board_platform = GetSystemProperty("ro.board.platform");
  const std::string mediatek_platform =
      GetSystemProperty("ro.vendor.mediatek.platform");
  return ShouldClearContextBetweenFrames({
      .sdk_version = sdk_version,
      .gl_renderer = gl_renderer,
      .board_platform = board_platform,
      .mediatek_platform = mediatek_platform,
  });
#else
  return false;
#endif  // defined(__ANDROID__)
}

}  // namespace

bool ShouldClearContextBetweenFrames(
    const ClearContextBetweenFramesInputs& inputs) {
  if (!IsAffectedSdkVersion(inputs.sdk_version)) {
    return false;
  }
  return inputs.gl_renderer.starts_with("PowerVR Rogue GE8") ||
         IsKnownBadMediaTekPlatform(inputs.board_platform) ||
         IsKnownBadMediaTekPlatform(inputs.mediatek_platform);
}

std::string GetGLRendererString(
    const std::shared_ptr<impeller::Context>& context) {
  if (!context ||
      context->GetBackendType() != impeller::Context::BackendType::kOpenGLES) {
    return {};
  }
  const impeller::DescriptionGLES* description =
      impeller::ContextGLES::Cast(*context)
          .GetReactor()
          ->GetProcTable()
          .GetDescription();
  return description ? description->GetRenderer() : std::string();
}

namespace {

class AndroidSwitchableGLContextImpeller : public SwitchableGLContext {
 public:
  explicit AndroidSwitchableGLContextImpeller(
      const std::shared_ptr<AndroidContextGLImpeller>& android_context)
      : android_context_(android_context) {}

  bool SetCurrent() override { return true; }

  bool RemoveCurrent() override {
    if (auto context = android_context_.lock()) {
      return context->OnscreenContextClearCurrent();
    }
    return false;
  }

 private:
  std::weak_ptr<AndroidContextGLImpeller> android_context_;
};

}  // namespace

AndroidSurfaceGLImpeller::AndroidSurfaceGLImpeller(
    const std::shared_ptr<AndroidContextGLImpeller>& android_context)
    : android_context_(android_context) {
  offscreen_surface_ = android_context_->CreateOffscreenSurface();

  if (!offscreen_surface_) {
    FML_DLOG(ERROR) << "Could not create offscreen surface.";
    return;
  }

  // The onscreen surface will be acquired once the native window is set.

  is_valid_ = true;
}

AndroidSurfaceGLImpeller::~AndroidSurfaceGLImpeller() = default;

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::IsValid() const {
  return is_valid_;
}

// |AndroidSurface|
std::unique_ptr<Surface> AndroidSurfaceGLImpeller::CreateGPUSurface(
    GrDirectContext* gr_context) {
  auto surface = std::make_unique<GPUSurfaceGLImpeller>(
      this,                                      // delegate
      android_context_->GetImpellerContext(),    // context
      true,                                      // render to surface
      android_context_->TakePrewarmedAiksContext(),  // prewarmed AiksContext
      [this](const DlISize& size) { return AcquireSwapchainSurface(size); });
  if (!surface->IsValid()) {
    return nullptr;
  }
  return surface;
}

std::optional<std::unique_ptr<impeller::Surface>>
AndroidSurfaceGLImpeller::AcquireSwapchainSurface(const DlISize& size) {
  if (!ahb_swapchain_ || !ahb_swapchain_->IsValid()) {
    return std::nullopt;
  }
  const impeller::ISize target_size{size.width, size.height};
  if (ahb_swapchain_->IsDetached() && !target_size.IsEmpty() &&
      ahb_swapchain_->GetSize() != target_size) {
    ahb_swapchain_->UpdateSurfaceSize(target_size);
    onscreen_size_ = size;
  }
  return ahb_swapchain_->AcquireNextDrawable();
}

// |AndroidSurface|
void AndroidSurfaceGLImpeller::TeardownOnScreenContext() {
  if (ahb_swapchain_) {
    if (android_context_->OnscreenContextMakeCurrentSurfaceless()) {
      ahb_swapchain_.reset();
      if (auto ctx = android_context_->GetImpellerContext()) {
        const auto& reactor = impeller::ContextGLES::Cast(*ctx).GetReactor();
        [[maybe_unused]] const bool flushed =
            reactor->AddOperation([](const impeller::ReactorGLES&) {});
      }
    } else {
      ahb_swapchain_.reset();
    }
  }
  GLContextClearCurrent();
  onscreen_surface_.reset();
  native_window_ = nullptr;
  onscreen_size_ = {};
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::OnScreenSurfaceResize(const DlISize& size) {
  if (ahb_swapchain_ && ahb_swapchain_->IsValid()) {
    const impeller::ISize target_size{size.width, size.height};
    if (ahb_swapchain_->GetSize() == target_size) {
      return true;
    }
    if (!android_context_->OnscreenContextMakeCurrentSurfaceless()) {
      return false;
    }
    ahb_swapchain_->UpdateSurfaceSize(target_size);
    onscreen_size_ = size;
    return ahb_swapchain_->IsValid();
  }
  // Android always delivers surfaceChanged immediately after surfaceCreated
  // with the exact dimensions the EGLSurface was just created with. Skip
  // destroying and recreating the EGLSurface when its size already matches
  // (matching AndroidSurfaceGLSkia::OnScreenSurfaceResize).
  if (onscreen_surface_ && onscreen_surface_->IsValid()) {
    const auto [current_width, current_height] = onscreen_surface_->GetSize();
    if (current_width == size.width && current_height == size.height) {
      return true;
    }
  }
  return RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::ResourceContextMakeCurrent() {
  if (!offscreen_surface_) {
    return false;
  }
  return android_context_->ResourceContextMakeCurrent(offscreen_surface_.get());
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::ResourceContextClearCurrent() {
  return android_context_->ResourceContextClearCurrent();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::SetNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (window && native_window_ == window) {
    return OnScreenSurfaceResize(window->GetSize());
  }

  ahb_swapchain_.reset();
  onscreen_surface_.reset();
  native_window_ = nullptr;
  onscreen_size_ = {};

  if (!window || !window->IsValid()) {
    GLContextClearCurrent();
    return false;
  }

  if (android_context_->OnscreenContextSupportsSurfaceless() &&
      android_context_->OnscreenContextMakeCurrentSurfaceless()) {
    auto ahb_swapchain =
        AHBSwapchainGLES::Create(android_context_, window->handle());
    if (ahb_swapchain && ahb_swapchain->IsValid()) {
      ahb_swapchain_ = std::move(ahb_swapchain);
      native_window_ = std::move(window);
      onscreen_size_ = native_window_->GetSize();
      return true;
    }
  }

  native_window_ = std::move(window);
  return RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent();
}

// |AndroidSurface|
bool AndroidSurfaceGLImpeller::PrepareDetachedRendering(
    const DlISize& size,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  if (!is_valid_ || native_window_ || size.IsEmpty() ||
      !android_context_->OnscreenContextSupportsSurfaceless()) {
    return false;
  }
  if (!android_context_->OnscreenContextMakeCurrentSurfaceless()) {
    return false;
  }
  ahb_swapchain_ = AHBSwapchainGLES::CreateDetached(
      android_context_, impeller::ISize{size.width, size.height});
  if (!ahb_swapchain_ || !ahb_swapchain_->IsValid()) {
    ahb_swapchain_.reset();
    return false;
  }
  onscreen_size_ = size;
  return true;
}

// |AndroidSurface|
void AndroidSurfaceGLImpeller::DiscardDetachedFrame() {
  if (ahb_swapchain_) {
    ahb_swapchain_->DiscardDetachedDrawable();
  }
}

// |AndroidSurface|
AndroidSurface::AttachResult AndroidSurfaceGLImpeller::AttachNativeWindow(
    fml::RefPtr<AndroidNativeWindow> window,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    bool present_detached_frame) {
  if (!window || !window->IsValid()) {
    ahb_swapchain_.reset();
    return AttachResult::kFailed;
  }
  if (ahb_swapchain_ && ahb_swapchain_->IsDetached()) {
    const DlISize window_size = window->GetSize();
    if (ahb_swapchain_->GetSize() ==
        impeller::ISize{window_size.width, window_size.height}) {
      switch (ahb_swapchain_->AttachWindow(window->handle(),
                                           present_detached_frame)) {
        case AHBSwapchainGLES::AttachResult::kAttachedAndPresented:
          native_window_ = std::move(window);
          onscreen_size_ = window_size;
          return AttachResult::kAttachedAndPresented;
        case AHBSwapchainGLES::AttachResult::kAttached:
          native_window_ = std::move(window);
          onscreen_size_ = window_size;
          return AttachResult::kAttached;
        case AHBSwapchainGLES::AttachResult::kFailed:
          break;
      }
    }
  }
  ahb_swapchain_.reset();
  return SetNativeWindow(std::move(window), jni_facade)
             ? AttachResult::kAttached
             : AttachResult::kFailed;
}

// |AndroidSurface|
std::unique_ptr<Surface> AndroidSurfaceGLImpeller::CreateSnapshotSurface() {
  if (ahb_swapchain_ && ahb_swapchain_->IsValid()) {
    if (!android_context_->OnscreenContextMakeCurrentSurfaceless()) {
      FML_DLOG(ERROR) << "Could not make surfaceless snapshot context current.";
      return nullptr;
    }
    return std::make_unique<GPUSurfaceGLImpeller>(
        this,                                    // delegate
        android_context_->GetImpellerContext(),  // context
        true                                     // render to surface
    );
  }
  if (!onscreen_surface_ || !onscreen_surface_->IsValid()) {
    onscreen_surface_ = android_context_->CreateOffscreenSurface();
    if (!onscreen_surface_) {
      FML_DLOG(ERROR) << "Could not create offscreen surface for snapshot.";
      return nullptr;
    }
  }
  // Make the snapshot surface current because constucting a
  // GPUSurfaceGLImpeller and its AiksContext may invoke graphics APIs.
  if (!android_context_->OnscreenContextMakeCurrent(onscreen_surface_.get())) {
    FML_DLOG(ERROR) << "Could not make snapshot surface current.";
    return nullptr;
  }
  return std::make_unique<GPUSurfaceGLImpeller>(
      this,                                    // delegate
      android_context_->GetImpellerContext(),  // context
      true                                     // render to surface
  );
}

// |AndroidSurface|
std::shared_ptr<impeller::Context>
AndroidSurfaceGLImpeller::GetImpellerContext() {
  return android_context_->GetImpellerContext();
}

// |GPUSurfaceGLDelegate|
std::unique_ptr<GLContextResult>
AndroidSurfaceGLImpeller::GLContextMakeCurrent() {
  bool success = OnGLContextMakeCurrent();
  if (!success) {
    return std::make_unique<GLContextDefaultResult>(false);
  }
  if (!should_clear_context_between_frames_.has_value()) {
    should_clear_context_between_frames_ =
        ShouldClearContextBetweenFramesOnThisDevice(
            android_context_->GetImpellerContext());
  }
  if (should_clear_context_between_frames_.value()) {
    return std::make_unique<GLContextSwitch>(
        std::make_unique<AndroidSwitchableGLContextImpeller>(android_context_));
  }
  return std::make_unique<GLContextDefaultResult>(true);
}

bool AndroidSurfaceGLImpeller::OnGLContextMakeCurrent() {
  if (ahb_swapchain_ && ahb_swapchain_->IsValid()) {
    return android_context_->OnscreenContextMakeCurrentSurfaceless();
  }
  if (onscreen_surface_) {
    return android_context_->OnscreenContextMakeCurrent(
        onscreen_surface_.get());
  }
  return false;
}

// |GPUSurfaceGLDelegate|
bool AndroidSurfaceGLImpeller::GLContextClearCurrent() {
  return android_context_->OnscreenContextClearCurrent();
}

// |GPUSurfaceGLDelegate|
SurfaceFrame::FramebufferInfo
AndroidSurfaceGLImpeller::GLContextFramebufferInfo() const {
  auto info = SurfaceFrame::FramebufferInfo{};
  info.supports_readback = true;
  info.supports_partial_repaint = false;
  return info;
}

// |GPUSurfaceGLDelegate|
void AndroidSurfaceGLImpeller::GLContextSetDamageRegion(
    const std::optional<DlIRect>& region) {
  // Not supported.
}

// |GPUSurfaceGLDelegate|
bool AndroidSurfaceGLImpeller::GLContextPresent(
    const GLPresentInfo& present_info) {
  // The FBO ID is superfluous and was introduced for iOS where the default
  // framebuffer was not FBO0.
  if (!onscreen_surface_) {
    return false;
  }
  return onscreen_surface_->Present();
}

// |GPUSurfaceGLDelegate|
GLFBOInfo AndroidSurfaceGLImpeller::GLContextFBO(GLFrameInfo frame_info) const {
  // FBO0 is the default window bound framebuffer in EGL environments.
  return GLFBOInfo{
      .fbo_id = 0,
  };
}

// |GPUSurfaceGLDelegate|
sk_sp<const GrGLInterface> AndroidSurfaceGLImpeller::GetGLInterface() const {
  return nullptr;
}

bool AndroidSurfaceGLImpeller::
    RecreateOnscreenSurfaceAndMakeOnscreenContextCurrent() {
  GLContextClearCurrent();
  if (!native_window_) {
    return false;
  }
  onscreen_surface_.reset();
  onscreen_size_ = {};
  auto onscreen_surface =
      android_context_->CreateOnscreenSurface(native_window_->handle());
  if (!onscreen_surface) {
    FML_DLOG(ERROR) << "Could not create onscreen surface.";
    return false;
  }
  onscreen_surface_ = std::move(onscreen_surface);
  onscreen_size_ = native_window_->GetSize();
  return OnGLContextMakeCurrent();
}

}  // namespace flutter
