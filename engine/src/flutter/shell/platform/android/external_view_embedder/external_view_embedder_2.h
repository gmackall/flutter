// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <vector>

#include "flutter/common/task_runners.h"
#include "flutter/flow/embedded_views.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/external_view_embedder/surface_pool.h"
#include "flutter/shell/platform/android/jni/platform_view_android_jni.h"
#include "flutter/shell/platform/android/surface/android_surface.h"
#include "third_party/abseil-cpp/absl/container/flat_hash_set.h"

namespace flutter {

//------------------------------------------------------------------------------
/// Allows to embed Android views into a Flutter application.
///
/// This class calls Java methods via |PlatformViewAndroidJNI| to manage the
/// lifecycle of the Android view corresponding to |flutter::PlatformViewLayer|.
///
/// It also orchestrates overlay surfaces. These are Android views
/// that render above (by Z order) the Android view corresponding to
/// |flutter::PlatformViewLayer|.
///
/// This implementation of the external view embedder is designed only to use
/// HC++ mode. Mixing old HC modes is not supported, but either of the texture
/// composition based platform views can be used with either mode.
class AndroidExternalViewEmbedder2 final : public ExternalViewEmbedder {
 public:
  AndroidExternalViewEmbedder2(
      const AndroidContext& android_context,
      std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
      std::shared_ptr<AndroidSurfaceFactory> surface_factory,
      const TaskRunners& task_runners);

  // |ExternalViewEmbedder|
  void PrerollCompositeEmbeddedView(
      int64_t view_id,
      std::unique_ptr<flutter::EmbeddedViewParams> params) override;

  // |ExternalViewEmbedder|
  DlCanvas* CompositeEmbeddedView(int64_t view_id) override;

  // |ExternalViewEmbedder|
  void SubmitFlutterView(
      int64_t flutter_view_id,
      GrDirectContext* context,
      const std::shared_ptr<impeller::AiksContext>& aiks_context,
      std::unique_ptr<SurfaceFrame> frame) override;

  // |ExternalViewEmbedder|
  PostPrerollResult PostPrerollAction(
      const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger)
      override;

  // |ExternalViewEmbedder|
  DlCanvas* GetRootCanvas() override;

  // |ExternalViewEmbedder|
  void BeginFrame(GrDirectContext* context,
                  const fml::RefPtr<fml::RasterThreadMerger>&
                      raster_thread_merger) override;

  // |ExternalViewEmbedder|
  void PrepareFlutterView(DlISize frame_size,
                          double device_pixel_ratio) override;

  // |ExternalViewEmbedder|
  void CancelFrame() override;

  // |ExternalViewEmbedder|
  void EndFrame(bool should_resubmit_frame,
                const fml::RefPtr<fml::RasterThreadMerger>&
                    raster_thread_merger) override;

  // |ExternalViewEmbedder|
  bool SupportsDynamicThreadMerging() override;

  // |ExternalViewEmbedder|
  void Teardown() override;

  // |ExternalViewEmbedder|
  bool ShouldReceiveBackdropFilterMutators() const override;

  // |ExternalViewEmbedder|
  //
  // Backdrop blurs that overlap a platform view are forwarded to the platform,
  // which asks SurfaceFlinger to blur behind the Flutter overlay, because the
  // platform view's pixels are not available to Flutter under HCPP. See
  // BackdropBlurCarrier.java.
  void PushFilterToVisitedPlatformViews(
      const std::shared_ptr<DlImageFilter>& filter,
      const DlRect& filter_rect) override;

  // |ExternalViewEmbedder|
  void PushBackdropFilterToVisitedPlatformViews(
      const std::shared_ptr<DlImageFilter>& filter,
      const DlRect& filter_rect,
      const MutatorsStack& mutators_stack) override;

  // Number of floats per blur entry in |GetBackdropBlursForTesting|:
  // [left, top, right, bottom, sigma, alpha,
  //  topLeftX, topLeftY, topRightX, topRightY,
  //  bottomLeftX, bottomLeftY, bottomRightX, bottomRightY].
  static constexpr size_t kBackdropBlurFields = 14;

  // The backdrop blurs collected so far this frame; see backdrop_blurs_.
  const std::vector<float>& GetBackdropBlursForTesting() const;

  // Overrides whether the platform reported native blur support.
  void SetNativeBackdropBlurSupportedForTesting(bool supported);

  // Overrides whether the host OS exposes the native backdrop blur API.
  void SetHasNativeBackdropBlurApiForTesting(bool available);

  // The regions forced into the overlay this frame; see
  // backdrop_overlay_rects_.
  const std::unordered_map<int64_t, DlRect>& GetBackdropOverlayRectsForTesting()
      const;

  // Gets the rect based on the device pixel ratio of a platform view displayed
  // on the screen.
  static DlRect GetViewRect(
      int64_t view_id,
      const std::unordered_map<int64_t, EmbeddedViewParams>& view_params);

 private:
  // The number of frames the rasterizer task runner will continue
  // to run on the platform thread after no platform view is rendered.
  //
  // Note: this is an arbitrary number that attempts to account for cases
  // where the platform view might be momentarily off the screen.
  static const int kDefaultMergedLeaseDuration = 10;

  // Provides metadata to the Android surfaces.
  const AndroidContext& android_context_;

  // Allows to call methods in Java.
  const std::shared_ptr<PlatformViewAndroidJNI> jni_facade_;

  // Allows to create surfaces.
  const std::shared_ptr<AndroidSurfaceFactory> surface_factory_;

  // Holds surfaces. Allows to recycle surfaces or allocate new ones.
  const std::unique_ptr<SurfacePool> surface_pool_;

  // The task runners.
  const TaskRunners task_runners_;

  enum class OverlayLayerState {
    kHidden,
    kShown,
    kDestroyed,
  };

  // Visibility state of the current overlay layer generation on the platform
  // thread. Shared with tasks posted to the platform thread so they do not
  // dereference `this` if the embedder is destroyed before they run, and
  // marked `kDestroyed` in `DestroySurfaces` so stale tasks do not show or
  // hide an already-destroyed overlay surface.
  std::shared_ptr<OverlayLayerState> overlay_layer_state_ =
      std::make_shared<OverlayLayerState>(OverlayLayerState::kHidden);

  // The size of the root canvas.
  DlISize frame_size_;

  // The pixel ratio used to determinate the size of a platform view layer
  // relative to the device layout system.
  double device_pixel_ratio_ = 0.0;

  // The order of composition. Each entry contains a unique id for the platform
  // view.
  std::vector<int64_t> composition_order_;

  // The |EmbedderViewSlice| implementation keyed off the platform view id,
  // which contains any subsequent operations until the next platform view or
  // the end of the last leaf node in the layer tree.
  std::unordered_map<int64_t, std::unique_ptr<EmbedderViewSlice>> slices_;

  // The params for a platform view, which contains the size, position and
  // mutation stack.
  std::unordered_map<int64_t, EmbeddedViewParams> view_params_;

  // The set of platform views that were visible in the last frame.
  absl::flat_hash_set<int64_t> views_visible_last_frame_;

  // Whether the device API level exposes SurfaceView#setBlurRegions (API 37+).
  bool has_native_blur_api_ = false;

  // Whether the platform reported that it can apply native backdrop blur
  // (see PlatformViewAndroidJNI::onBackdropBlurs2). Written on the platform
  // thread, read on the raster thread; one frame of staleness is harmless.
  // Starts optimistic on API levels that have SurfaceView#setBlurRegions so
  // the first blurred frame is sliced correctly.
  std::shared_ptr<std::atomic<bool>> native_backdrop_blur_supported_;

  // Whether the previous submitted frame sent at least one native backdrop blur
  // to the platform, so we send an empty clear exactly once when blurs vanish
  // and skip JNI calls entirely on steady-state frames without blurs.
  bool had_backdrop_blurs_last_frame_ = false;

  // Whether the current frame contained a visible backdrop blur covering a
  // platform view while native blur was reported disabled. Used on API 37+ to
  // probe the platform so re-enabling cross-window blur recovers without
  // polling when no blur is over a platform view.
  bool saw_backdrop_blur_over_pv_ = false;

  struct PendingBackdropBlur {
    DlRect bounds;
    // Ordered [tlX, tlY, trX, trY, blX, blY, brX, brY] in device pixels,
    // matching android.view.RoundedRectBlurRegion.
    std::array<float, 8> radii = {0.0f, 0.0f, 0.0f, 0.0f,
                                  0.0f, 0.0f, 0.0f, 0.0f};
    float sigma = 0.0f;
    float alpha = 1.0f;
    // Index in composition_order_ of the most recent platform view behind this
    // blur. Platform views at strictly greater indices sit above the blur and
    // are subtracted when resolving backdrop_blurs_.
    size_t after_view_index = 0;
  };

  // Backdrop blurs collected during preroll this frame, before subtracting
  // platform views composited above them.
  std::vector<PendingBackdropBlur> pending_backdrop_blurs_;

  // Backdrop blurs this frame resolved against later platform views, in device
  // pixels, flattened as kBackdropBlurFields floats per blur (corner order
  // matches android.view.RoundedRectBlurRegion: bottom-left before
  // bottom-right).
  mutable std::vector<float> backdrop_blurs_;

  // Whether backdrop_blurs_ must be recomputed from pending_backdrop_blurs_.
  mutable bool backdrop_blurs_dirty_ = false;

  // Per platform view, the region of its slice that must be drawn into the
  // overlay (above the native blur) instead of the background.
  std::unordered_map<int64_t, DlRect> backdrop_overlay_rects_;

  // Whether an unsupported backdrop filter over a platform view was logged.
  bool logged_unsupported_backdrop_filter_ = false;

  // Whether the API < 37 native-blur unavailability warning was logged.
  bool logged_api_unsupported_ = false;

  // Whether a platform task that may invoke onBackdropBlurs2() was posted
  // since the last DestroySurfaces() call (including empty probe tasks when no
  // overlay surface exists).
  bool maybe_posted_blur_task_ = false;

  // Resolves pending_backdrop_blurs_ into backdrop_blurs_, subtracting the
  // bounds of any platform views composited after each blur's anchor view.
  void ResolveBackdropBlurs(
      const std::unordered_map<int64_t, DlRect>* view_rects = nullptr) const;

  // Logs a one-time warning when a backdrop blur overlaps a platform view on
  // an API level below kMinApiLevelNativeBackdropBlur.
  void MaybeLogUnsupportedApi(const std::shared_ptr<DlImageFilter>& filter,
                              const DlRect& filter_rect);

  // Destroys the surfaces created from the surface factory.
  // This method schedules a task on the platform thread, and waits for
  // the task until it completes.
  void DestroySurfaces();

  // Resets the state.
  void Reset();

  // Whether the layer tree in the current frame has platform layers.
  bool FrameHasPlatformLayers();

  // Shows the overlay layer if it is currently hidden.
  static void ShowOverlayLayerIfNeeded(PlatformViewAndroidJNI* jni_facade,
                                       OverlayLayerState* state);

  // Hides the overlay layer if it is currently shown.
  static void HideOverlayLayerIfNeeded(PlatformViewAndroidJNI* jni_facade,
                                       OverlayLayerState* state);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_
