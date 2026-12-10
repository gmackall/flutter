// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "flutter/common/task_runners.h"
#include "flutter/flow/embedded_views.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/external_view_embedder/surface_pool.h"
#include "flutter/shell/platform/android/jni/platform_view_android_jni.h"
#include "flutter/shell/platform/android/surface/android_surface.h"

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
/// Frame commits run on the platform thread using preemptible waits from the
/// raster thread so dynamic thread merging is not required.
///
class AndroidExternalViewEmbedder final : public ExternalViewEmbedder {
 public:
  // |on_schedule_frame|, when provided, must be thread-safe: it may be invoked
  // from either the raster thread (on preemption) or the platform thread (after
  // asynchronous HC surface conversion completes).
  AndroidExternalViewEmbedder(
      const AndroidContext& android_context,
      std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
      std::shared_ptr<AndroidSurfaceFactory> surface_factory,
      const TaskRunners& task_runners,
      std::function<void()> on_schedule_frame = nullptr);

  ~AndroidExternalViewEmbedder() override;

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

  // Gets the rect based on the device pixel ratio of a platform view displayed
  // on the screen.
  DlRect GetViewRect(int64_t view_id) const;

 private:
  struct PendingOverlay {
    int id = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
  };

  struct PendingCompositionEntry {
    int view_id = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int view_width = 0;
    int view_height = 0;
    MutatorsStack mutators_stack;
    std::optional<PendingOverlay> overlay;
  };

  // Shared synchronization state captured by platform-thread tasks so they
  // cannot dereference |this| after the embedder is destroyed and can detect
  // superseded HC entry/exit/teardown transitions.
  struct EmbedderState {
    std::mutex mutex;
    bool destroyed = false;
    uint64_t transition_generation = 0;
    bool hc_surface_ready = false;
    bool java_converted = false;
    bool entry_pending = false;
    bool exit_pending = false;
    bool want_hc = false;
  };

  // Provides metadata to the Android surfaces.
  const AndroidContext& android_context_;

  // Allows to call methods in Java.
  const std::shared_ptr<PlatformViewAndroidJNI> jni_facade_;

  // Allows to create surfaces.
  const std::shared_ptr<AndroidSurfaceFactory> surface_factory_;

  // Holds surfaces. Allows to recycle surfaces or allocate new ones.
  const std::shared_ptr<SurfacePool> surface_pool_;

  // The task runners.
  const TaskRunners task_runners_;

  // Callback invoked to schedule a follow-up frame after an asynchronous HC
  // surface transition completes or a preemptible frame commit is preempted.
  const std::function<void()> on_schedule_frame_;

  // Shared HC transition/lifetime state.
  const std::shared_ptr<EmbedderState> state_;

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

  // Batched platform view and overlay display commands captured during
  // |SubmitFlutterView| and committed on the platform thread in |EndFrame|.
  std::vector<PendingCompositionEntry> pending_composition_entries_;
  bool has_pending_commit_ = false;
  bool frame_preempted_ = false;

  // Destroys the surfaces created from the surface factory.
  void DestroySurfaces();

  // Takes the overlay layers out of the pool and releases them without waiting
  // for the platform thread. The rendering surfaces are released on the
  // calling thread, and the overlay views are destroyed on the platform
  // thread.
  void ReleaseOverlayLayers();

  // Resets the per-frame state.
  void Reset();

  // Whether the layer tree in the current frame has platform layers.
  bool FrameHasPlatformLayers();

  // Creates a Surface when needed or recycles an existing one, draws the
  // picture on the frame's canvas, and populates |out_overlay| with the overlay
  // display metadata. Returns nullptr if overlay acquisition fails or is
  // preempted (in which case |frame_preempted_| is set to true).
  std::unique_ptr<SurfaceFrame> CreateSurfaceIfNeeded(
      GrDirectContext* context,
      int64_t view_id,
      EmbedderViewSlice* slice,
      const DlRect& rect,
      std::optional<PendingOverlay>* out_overlay);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_H_
