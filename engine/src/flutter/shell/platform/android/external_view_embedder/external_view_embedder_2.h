// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "flutter/common/task_runners.h"
#include "flutter/flow/embedded_views.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/macros.h"
#include "flutter/fml/task_runner.h"
#include "flutter/fml/time/time_delta.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/external_view_embedder/surface_pool.h"
#include "flutter/shell/platform/android/jni/platform_view_android_jni.h"
#include "flutter/shell/platform/android/surface/android_surface.h"
#include "third_party/abseil-cpp/absl/container/flat_hash_set.h"

namespace flutter {

//------------------------------------------------------------------------------
/// Coordinates upstream FIFO backpressure between the HCPP raster thread and
/// Android's Choreographer traversal on the platform thread.
///
/// By default (|kDefaultMaxFramesInFlight| = 2), at most two frames are in
/// flight between |SubmitFlutterView| (raster thread) and the completion of the
/// Choreographer traversal staged by |PlatformViewsController2.onEndFrame()|
/// (platform thread): one frame currently staged in
/// |ViewRootImpl.applyTransactionOnDraw()|, and at most one pre-submitted frame
/// whose platform-thread view mutations and |onEndFrame2()| are deferred in
/// |pending_stages_| so they never mutate Android views before the staged
/// traversal finishes and can be staged immediately after |doFrame()| returns
/// (before the next |Animator::BeginFrame()| on merged platform/UI threads).
///
/// When |max_frames_in_flight_| frames are in flight, the raster thread blocks
/// in |EndFrame()| (after |FrameTimingsRecorder::RecordRasterEnd()| and
/// releasing |IsGpuDisabledSyncSwitch| and the |FramePipeline| slot), with a
/// fallback guard in |SubmitFlutterView()| if |EndFrame()| was preempted. Under
/// sustained backpressure this allows up to 2 frames in the gate plus 2 in
/// |FramePipeline|. Waits are automatically preempted via
/// |fml::TaskRunner::WaitWithPreemption| whenever the platform thread enters a
/// blocking synchronization wait (with a bounded liveness timeout as a safety
/// valve against non-fml waits).
///
/// Deferred stage closures capture the gate weakly so |pending_stages_| never
/// forms a reference cycle with |HcppTraversalGate|.
///
/// Note: Android HCPP never merges the raster and platform threads. If
/// |WaitForPreviousFrame| were ever called on the platform thread while the
/// in-flight limit is reached, |WaitWithPreemption| returns |kPreempted|
/// immediately rather than deadlocking.
class HcppTraversalGate
    : public std::enable_shared_from_this<HcppTraversalGate> {
 public:
  /// Result of waiting for the previous frame's Choreographer traversal.
  enum class WaitResult {
    /// No previous frame was staged, or the previous frame's traversal
    /// completed normally.
    kCompleted,
    /// The wait was preempted by a blocking wait on the platform thread (or
    /// exceeded the liveness safety-valve timeout). The caller should drop the
    /// current frame and schedule a follow-up frame.
    kPreempted,
    /// |Reset()| was invoked during the wait (surface destruction or embedder
    /// teardown). The caller should drop the current frame without scheduling a
    /// follow-up frame.
    kReset,
  };

  /// Upper bound on a single traversal wait so an uninstrumented
  /// platform-thread wait (e.g. a Java monitor or third-party mutex) degrades
  /// to a dropped frame instead of a permanent ANR, while remaining well above
  /// legitimate slow main-thread work (GC, layout inflation, debug builds) and
  /// well below Android's 5-second ANR threshold.
  static constexpr fml::TimeDelta kDefaultMaxWaitTimeout =
      fml::TimeDelta::FromMilliseconds(1500);

  static constexpr uint64_t kDefaultMaxFramesInFlight = 2;

  explicit HcppTraversalGate(
      fml::RefPtr<fml::TaskRunner> platform_task_runner,
      std::optional<fml::TimeDelta> wait_timeout = kDefaultMaxWaitTimeout,
      uint64_t max_frames_in_flight = kDefaultMaxFramesInFlight);

  ~HcppTraversalGate() = default;

  /// Overrides the wait timeout for tests (e.g. |std::nullopt| to disable
  /// wall-clock timeouts in synchronization tests).
  void SetWaitTimeoutForTesting(std::optional<fml::TimeDelta> wait_timeout);

  /// Called on the raster thread to enforce upstream backpressure. Returns
  /// |kCompleted| immediately if fewer than |max_frames_in_flight_| submitted
  /// frames are still awaiting Choreographer traversal completion; otherwise
  /// blocks until a traversal completes, |Reset()| runs (|kReset|), or the wait
  /// is preempted / times out (|kPreempted|).
  [[nodiscard]] WaitResult WaitForPreviousFrame();

  /// Called on the raster thread immediately before posting a submitted frame's
  /// platform task. Returns the monotonic frame ID to pass to
  /// |OnFrameEndOnPlatformThread|.
  uint64_t MarkFrameSubmitted();

  /// Called on the platform thread to stage a frame's Android View mutations
  /// and |onEndFrame2()|. If no earlier frame is currently staged in
  /// |ViewRootImpl|, invokes |stage_fn| immediately; otherwise queues it to run
  /// immediately after the staged traversal finishes (before the next
  /// |Animator::BeginFrame|).
  void RunOrDeferPlatformStage(fml::closure stage_fn);

  /// Called on the platform thread right after |onEndFrame2()| returns. If
  /// |staged_for_traversal| is true, records |frame_id| as waiting for
  /// |OnTraversalComplete()|; otherwise completes |frame_id| immediately and
  /// wakes any waiting raster thread.
  void OnFrameEndOnPlatformThread(uint64_t frame_id, bool staged_for_traversal);

  /// Called on the platform thread from Choreographer's CALLBACK_ANIMATION
  /// frame callback (just before ViewRootImpl's CALLBACK_TRAVERSAL in the same
  /// doFrame()). Records that the staged traversal is executing in this
  /// doFrame() without waking waiters yet, so
  /// |VsyncWaiter::OnBeforeVsyncCallback| running immediately after doFrame()
  /// returns can flush completion and stage the next pending frame before
  /// |Animator::BeginFrame()|.
  void OnTraversalCallbackFired();

  /// Called on the platform thread from an fml task (such as
  /// |VsyncWaiter::OnBeforeVsyncCallback| when platform and UI threads are
  /// merged) before |Animator::BeginFrame()|. Must only be called from an fml
  /// task and never from inside a Java Choreographer callback, because its
  /// correctness depends on running after |doFrame()|'s CALLBACK_TRAVERSAL has
  /// completed. If |OnTraversalCallbackFired()| already ran for the staged
  /// frame, completes it immediately, wakes any waiting raster thread, and
  /// stages the next pending frame before Dart build work starts. No-op if not
  /// called on |platform_task_runner_|.
  void FlushCompletedTraversalIfFired();

  /// Called on the platform thread when the staged Choreographer traversal
  /// completes (or when staged transactions are dropped on detach). Completes
  /// any staged frame, wakes any waiting raster thread, and drains the next
  /// pending platform stage if one is queued.
  void OnTraversalComplete();

  /// Unblocks any waiting raster thread (with |WaitResult::kReset|) and
  /// advances |completed_frame_id_| to |submitted_frame_id_| during teardown
  /// or surface destruction. |staged_frame_id_| is intentionally left
  /// untouched: it is always <= |submitted_frame_id_|, so any stale
  /// |OnTraversalComplete()| afterwards is a no-op.
  void Reset();

 private:
  void DrainPendingStagesOnPlatformThread();

  const fml::RefPtr<fml::TaskRunner> platform_task_runner_;
  const uint64_t max_frames_in_flight_;

  // Leaf mutex guarding the counters, pending stage queue, and timeout below.
  // To preserve strict lock ordering (TaskRunnerWaitPreemptor::mutex_ ->
  // gate_mutex_), never call NotifyWaiters(), WaitWithPreemption(), or invoke a
  // stage closure while holding gate_mutex_.
  mutable std::mutex gate_mutex_;
  std::optional<fml::TimeDelta> wait_timeout_;
  uint64_t submitted_frame_id_ = 0;
  uint64_t staged_frame_id_ = 0;
  uint64_t completed_frame_id_ = 0;
  uint64_t reset_generation_ = 0;
  bool traversal_callback_fired_ = false;
  bool draining_pending_stages_ = false;
  std::deque<fml::closure> pending_stages_;

  FML_DISALLOW_COPY_AND_ASSIGN(HcppTraversalGate);
};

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
      const TaskRunners& task_runners,
      fml::closure on_schedule_frame = nullptr,
      std::shared_ptr<HcppTraversalGate> traversal_gate = nullptr);

  ~AndroidExternalViewEmbedder2() override;

  // Visible for testing.
  const std::shared_ptr<HcppTraversalGate>& GetTraversalGate() const {
    return traversal_gate_;
  }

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

  // Lightweight state shared with end-of-frame tasks posted to the platform
  // thread so those tasks never capture `this` (avoiding use-after-free if the
  // embedder is destroyed while platform tasks are queued).
  struct FrameState {
    explicit FrameState(fml::closure on_schedule_frame)
        : on_schedule_frame(std::move(on_schedule_frame)) {}

    const fml::closure on_schedule_frame;
    std::atomic<uint64_t> surface_generation{0};
    std::atomic_bool destroyed{false};
    std::atomic_bool overlay_layer_is_shown{false};
  };

  const std::shared_ptr<FrameState> state_;
  const std::shared_ptr<HcppTraversalGate> traversal_gate_;

  // Raster-thread only: true only when |SubmitFlutterView| actually submitted
  // a frame during this draw cycle, so |EndFrame| does not wait on dropped or
  // skipped frames (e.g. display-off acquire failures or SubmitFlutterView
  // timeouts/preemptions).
  bool submitted_this_frame_ = false;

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

  // Destroys the surfaces created from the surface factory.
  void DestroySurfaces();

  // Resets the state.
  void Reset();

  // Whether the layer tree in the current frame has platform layers.
  bool FrameHasPlatformLayers();

  // Posts |state_->on_schedule_frame| to the platform task runner if the
  // embedder is still alive and in |generation|.
  void ScheduleFollowUpFrameIfValid(uint64_t generation);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_EXTERNAL_VIEW_EMBEDDER_2_H_
