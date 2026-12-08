// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "display_list/dl_color.h"
#include "flow/view_slicer.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "fml/make_copyable.h"
#include "fml/synchronization/count_down_latch.h"

namespace flutter {

namespace {

// Converts a size in logical pixels to the whole number of physical pixels the
// platform view should be laid out at.
//
// Android view geometry is integral, so this conversion is lossy no matter
// what, but it must *round* rather than truncate. `size_points * dpr` is
// computed in double precision from a float `size_points`, so a platform view
// that exactly covers the screen lands a hair under the physical size (e.g.
// 1079.99996 for a 1080px wide screen at a device pixel ratio of 2.625).
// Truncating that drops a pixel off the right and bottom edges, and the Flutter
// content behind the platform view shows through as a thin line.
//
// See https://github.com/flutter/flutter/issues/189834.
int32_t ToPhysicalPixels(DlScalar size_points, double device_pixel_ratio) {
  return static_cast<int32_t>(std::round(size_points * device_pixel_ratio));
}

// Shows the overlay layer, unless it is already shown.
void ShowOverlayLayerIfNeeded(PlatformViewAndroidJNI& jni_facade,
                              std::atomic_bool& overlay_layer_is_shown) {
  if (!overlay_layer_is_shown.load()) {
    jni_facade.showOverlaySurface2();
    overlay_layer_is_shown.store(true);
  }
}

// Hides the overlay layer, unless it is already hidden.
void HideOverlayLayerIfNeeded(PlatformViewAndroidJNI& jni_facade,
                              std::atomic_bool& overlay_layer_is_shown) {
  if (overlay_layer_is_shown.load()) {
    jni_facade.hideOverlaySurface2();
    overlay_layer_is_shown.store(false);
  }
}

}  // namespace

HcppTraversalGate::HcppTraversalGate(
    fml::RefPtr<fml::TaskRunner> platform_task_runner,
    std::optional<fml::TimeDelta> wait_timeout,
    uint64_t max_frames_in_flight)
    : platform_task_runner_(std::move(platform_task_runner)),
      max_frames_in_flight_(std::max<uint64_t>(1, max_frames_in_flight)),
      wait_timeout_(wait_timeout) {}

void HcppTraversalGate::SetWaitTimeoutForTesting(
    std::optional<fml::TimeDelta> wait_timeout) {
  std::lock_guard lock(gate_mutex_);
  wait_timeout_ = wait_timeout;
}

HcppTraversalGate::WaitResult HcppTraversalGate::WaitForPreviousFrame() {
  if (!platform_task_runner_) {
    return WaitResult::kCompleted;
  }
  uint64_t target_frame_id = 0;
  uint64_t start_reset_generation = 0;
  std::optional<fml::TimeDelta> timeout;
  {
    std::lock_guard lock(gate_mutex_);
    target_frame_id = submitted_frame_id_;
    if (target_frame_id < max_frames_in_flight_ ||
        completed_frame_id_ > target_frame_id - max_frames_in_flight_) {
      return WaitResult::kCompleted;
    }
    start_reset_generation = reset_generation_;
    timeout = wait_timeout_;
  }
  TRACE_EVENT0("flutter", "HcppTraversalGate::WaitForPreviousFrame");
  const fml::PreemptibleWaitResult result = fml::TaskRunner::WaitWithPreemption(
      platform_task_runner_,
      [this, target_frame_id, start_reset_generation]() {
        std::lock_guard lock(gate_mutex_);
        return target_frame_id < max_frames_in_flight_ ||
               completed_frame_id_ > target_frame_id - max_frames_in_flight_ ||
               reset_generation_ != start_reset_generation;
      },
      timeout);
  bool was_reset = false;
  {
    std::lock_guard lock(gate_mutex_);
    was_reset = (reset_generation_ != start_reset_generation);
  }
  if (was_reset) {
    return WaitResult::kReset;
  }
  if (result == fml::PreemptibleWaitResult::kTimedOut) {
    TRACE_EVENT_INSTANT0("flutter", "HcppTraversalGate::Timeout");
    FML_DLOG(WARNING)
        << "HcppTraversalGate timed out waiting for Choreographer traversal; "
           "yielding traversal wait to preserve liveness.";
    return WaitResult::kPreempted;
  }
  return result == fml::PreemptibleWaitResult::kCompleted
             ? WaitResult::kCompleted
             : WaitResult::kPreempted;
}

uint64_t HcppTraversalGate::MarkFrameSubmitted() {
  std::lock_guard lock(gate_mutex_);
  return ++submitted_frame_id_;
}

void HcppTraversalGate::RunOrDeferPlatformStage(fml::closure stage_fn) {
  FML_DCHECK(!platform_task_runner_ ||
             platform_task_runner_->RunsTasksOnCurrentThread());
  {
    std::lock_guard lock(gate_mutex_);
    pending_stages_.push_back(std::move(stage_fn));
  }
  DrainPendingStagesOnPlatformThread();
}

void HcppTraversalGate::DrainPendingStagesOnPlatformThread() {
  FML_DCHECK(!platform_task_runner_ ||
             platform_task_runner_->RunsTasksOnCurrentThread());
  // Keep |this| alive across stage closure execution in case the last external
  // owner drops the gate while draining (closures hold only a weak_ptr).
  auto keep_alive = weak_from_this().lock();
  while (true) {
    fml::closure next_stage;
    {
      std::lock_guard lock(gate_mutex_);
      if (draining_pending_stages_ || staged_frame_id_ > completed_frame_id_ ||
          pending_stages_.empty()) {
        return;
      }
      draining_pending_stages_ = true;
      next_stage = std::move(pending_stages_.front());
      pending_stages_.pop_front();
    }
    next_stage();
    {
      std::lock_guard lock(gate_mutex_);
      draining_pending_stages_ = false;
    }
  }
}

void HcppTraversalGate::OnFrameEndOnPlatformThread(uint64_t frame_id,
                                                   bool staged_for_traversal) {
  bool should_notify = false;
  {
    std::lock_guard lock(gate_mutex_);
    traversal_callback_fired_ = false;
    if (staged_for_traversal) {
      staged_frame_id_ = std::max(staged_frame_id_, frame_id);
      return;
    }
    if (frame_id > completed_frame_id_) {
      completed_frame_id_ = frame_id;
      should_notify = true;
    }
  }
  if (should_notify && platform_task_runner_) {
    platform_task_runner_->GetWaitPreemptor()->NotifyWaiters();
  }
}

void HcppTraversalGate::OnTraversalCallbackFired() {
  std::lock_guard lock(gate_mutex_);
  if (staged_frame_id_ > completed_frame_id_) {
    traversal_callback_fired_ = true;
  }
}

void HcppTraversalGate::FlushCompletedTraversalIfFired() {
  if (!platform_task_runner_ ||
      !platform_task_runner_->RunsTasksOnCurrentThread()) {
    return;
  }
  bool should_notify = false;
  {
    std::lock_guard lock(gate_mutex_);
    if (traversal_callback_fired_ && staged_frame_id_ > completed_frame_id_) {
      traversal_callback_fired_ = false;
      completed_frame_id_ = staged_frame_id_;
      should_notify = true;
    }
  }
  if (should_notify) {
    platform_task_runner_->GetWaitPreemptor()->NotifyWaiters();
    DrainPendingStagesOnPlatformThread();
  }
}

void HcppTraversalGate::OnTraversalComplete() {
  bool should_notify = false;
  {
    std::lock_guard lock(gate_mutex_);
    traversal_callback_fired_ = false;
    if (staged_frame_id_ > completed_frame_id_) {
      completed_frame_id_ = staged_frame_id_;
      should_notify = true;
    }
  }
  if (should_notify && platform_task_runner_) {
    platform_task_runner_->GetWaitPreemptor()->NotifyWaiters();
  }
  if (!platform_task_runner_ ||
      platform_task_runner_->RunsTasksOnCurrentThread()) {
    DrainPendingStagesOnPlatformThread();
  }
}

void HcppTraversalGate::Reset() {
  bool has_pending = false;
  {
    std::lock_guard lock(gate_mutex_);
    traversal_callback_fired_ = false;
    ++reset_generation_;
    completed_frame_id_ = std::max(completed_frame_id_, submitted_frame_id_);
    has_pending = !pending_stages_.empty();
  }
  if (platform_task_runner_) {
    platform_task_runner_->GetWaitPreemptor()->NotifyWaiters();
    if (has_pending) {
      if (auto weak = weak_from_this(); !weak.expired()) {
        platform_task_runner_->PostTask([weak]() {
          if (auto self = weak.lock()) {
            self->DrainPendingStagesOnPlatformThread();
          }
        });
      }
    }
  }
}

AndroidExternalViewEmbedder2::AndroidExternalViewEmbedder2(
    const AndroidContext& android_context,
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    std::shared_ptr<AndroidSurfaceFactory> surface_factory,
    const TaskRunners& task_runners,
    fml::closure on_schedule_frame,
    std::shared_ptr<HcppTraversalGate> traversal_gate)
    : ExternalViewEmbedder(),
      android_context_(android_context),
      jni_facade_(std::move(jni_facade)),
      surface_factory_(std::move(surface_factory)),
      surface_pool_(
          std::make_unique<SurfacePool>(/*use_new_surface_methods=*/true)),
      task_runners_(task_runners),
      state_(std::make_shared<FrameState>(std::move(on_schedule_frame))),
      traversal_gate_(traversal_gate
                          ? std::move(traversal_gate)
                          : std::make_shared<HcppTraversalGate>(
                                task_runners_.GetPlatformTaskRunner())) {}

AndroidExternalViewEmbedder2::~AndroidExternalViewEmbedder2() {
  state_->destroyed.store(true);
  ++state_->surface_generation;
  traversal_gate_->Reset();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PrerollCompositeEmbeddedView(
    int64_t view_id,
    std::unique_ptr<EmbeddedViewParams> params) {
  TRACE_EVENT0("flutter",
               "AndroidExternalViewEmbedder2::PrerollCompositeEmbeddedView");

  DlRect view_bounds = DlRect::MakeSize(frame_size_);
  std::unique_ptr<EmbedderViewSlice> view;
  view = std::make_unique<DisplayListEmbedderViewSlice>(view_bounds);
  slices_.insert_or_assign(view_id, std::move(view));

  composition_order_.push_back(view_id);
  // Update params only if they changed.
  if (view_params_.count(view_id) == 1 &&
      view_params_.at(view_id) == *params.get()) {
    return;
  }
  view_params_.insert_or_assign(view_id, EmbeddedViewParams(*params.get()));
}

// |ExternalViewEmbedder|
DlCanvas* AndroidExternalViewEmbedder2::CompositeEmbeddedView(int64_t view_id) {
  if (slices_.count(view_id) == 1) {
    return slices_.at(view_id)->canvas();
  }
  return nullptr;
}

DlRect AndroidExternalViewEmbedder2::GetViewRect(
    int64_t view_id,
    const std::unordered_map<int64_t, EmbeddedViewParams>& view_params) {
  const EmbeddedViewParams& params = view_params.at(view_id);
  // https://github.com/flutter/flutter/issues/59821
  return params.finalBoundingRect();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::SubmitFlutterView(
    int64_t flutter_view_id,
    GrDirectContext* context,
    const std::shared_ptr<impeller::AiksContext>& aiks_context,
    std::unique_ptr<SurfaceFrame> frame) {
  TRACE_EVENT0("flutter", "AndroidExternalViewEmbedder2::SubmitFlutterView");

  const uint64_t generation = state_->surface_generation.load();

  if (!FrameHasPlatformLayers()) {
    // Encode before waiting so raster CPU/GPU recording overlaps with the
    // previous frame's Android Choreographer traversal.
    const bool encoded = frame->Encode();
    const HcppTraversalGate::WaitResult wait_result =
        traversal_gate_->WaitForPreviousFrame();
    if (wait_result == HcppTraversalGate::WaitResult::kPreempted) {
      frame->Discard();
      ScheduleFollowUpFrameIfValid(generation);
      return;
    }
    if (wait_result == HcppTraversalGate::WaitResult::kReset ||
        state_->destroyed.load() ||
        state_->surface_generation.load() != generation) {
      frame->Discard();
      return;
    }
    if (encoded) {
      frame->Submit();
    } else {
      frame->Discard();
    }
    jni_facade_->sealFrameTransactions();
    const uint64_t frame_id = traversal_gate_->MarkFrameSubmitted();
    submitted_this_frame_ = true;
    // This task must not use `this`: the embedder may be destroyed before the
    // platform thread gets to run it. Capture the gate weakly inside the stage
    // closure so |pending_stages_| never forms a strong reference cycle with
    // |HcppTraversalGate|.
    auto stage_frame = fml::MakeCopyable(
        [state = state_,
         weak_gate = std::weak_ptr<HcppTraversalGate>(traversal_gate_),
         frame_id, generation, jni_facade = jni_facade_,
         views_visible_last_frame = views_visible_last_frame_]() {
          if (!state->destroyed.load() &&
              state->surface_generation.load() == generation) {
            HideOverlayLayerIfNeeded(*jni_facade,
                                     state->overlay_layer_is_shown);
          }
          for (int64_t view_id : views_visible_last_frame) {
            jni_facade->hidePlatformView2(view_id);
          }

          jni_facade->swapTransaction();
          const bool staged = jni_facade->onEndFrame2();
          if (auto gate = weak_gate.lock()) {
            gate->OnFrameEndOnPlatformThread(frame_id, staged);
          }
        });
    task_runners_.GetPlatformTaskRunner()->PostTask(
        [traversal_gate = traversal_gate_,
         stage_frame = std::move(stage_frame)]() mutable {
          traversal_gate->RunOrDeferPlatformStage(std::move(stage_frame));
        });
    views_visible_last_frame_.clear();
    return;
  }

  std::unordered_map<int64_t, DlRect> view_rects;
  for (auto platform_id : composition_order_) {
    view_rects[platform_id] = GetViewRect(platform_id, view_params_);
  }

  std::unordered_map<int64_t, DlRect> overlay_layers =
      SliceViews(frame->Canvas(),     //
                 composition_order_,  //
                 slices_,             //
                 view_rects           //
      );

  surface_pool_->ResetLayers();

  // If there is no overlay Surface, initialize one on the platform thread via
  // SurfacePool::GetLayer. If the platform thread is blocked in a
  // synchronization wait, GetLayer is preempted and returns nullptr.
  bool overlay_creation_preempted = false;
  if (!surface_pool_->HasLayers()) {
    bool was_preempted = false;
    std::shared_ptr<OverlayLayer> layer = surface_pool_->GetLayer(
        context, android_context_, jni_facade_, surface_factory_,
        task_runners_.GetPlatformTaskRunner(), &was_preempted);
    if (was_preempted) {
      overlay_creation_preempted = true;
    }
    surface_pool_->ResetLayers();
  }

  bool overlay_layer_has_content_this_frame_ = false;
  std::unique_ptr<SurfaceFrame> overlay_frame;
  if (!overlay_creation_preempted && !state_->destroyed.load() &&
      state_->surface_generation.load() == generation &&
      surface_pool_->HasLayers()) {
    for (size_t i = 0; i < composition_order_.size(); i++) {
      int64_t view_id = composition_order_[i];
      std::unordered_map<int64_t, DlRect>::const_iterator overlay =
          overlay_layers.find(view_id);

      if (overlay == overlay_layers.end()) {
        continue;
      }
      if (overlay_frame == nullptr) {
        bool was_preempted = false;
        std::shared_ptr<OverlayLayer> layer = surface_pool_->GetLayer(
            context, android_context_, jni_facade_, surface_factory_,
            task_runners_.GetPlatformTaskRunner(), &was_preempted);
        if (layer == nullptr) {
          if (was_preempted) {
            overlay_creation_preempted = true;
          }
          break;
        }
        overlay_frame = layer->surface->AcquireFrame(frame_size_);
        if (overlay_frame == nullptr) {
          break;
        }
        overlay_frame->Canvas()->Clear(flutter::DlColor::kTransparent());
      }

      DlCanvas* overlay_canvas = overlay_frame->Canvas();
      int restore_count = overlay_canvas->GetSaveCount();
      overlay_canvas->Save();
      overlay_canvas->ClipRect(overlay->second);

      // For all following platform views that would cover this overlay,
      // emulate the effect by adding a difference clip. This makes the
      // overlays appear as if they are under the platform view, when in
      // reality there is only a single layer.
      for (size_t j = i + 1; j < composition_order_.size(); j++) {
        DlRect view_rect = GetViewRect(composition_order_[j], view_params_);
        overlay_canvas->ClipRect(view_rect, DlClipOp::kDifference);
      }

      slices_[view_id]->render_into(overlay_canvas);
      overlay_canvas->RestoreToCount(restore_count);
    }
  }
  // Encode both surfaces before waiting so raster encoding overlaps with the
  // previous frame's Android Choreographer traversal.
  bool overlay_encoded = false;
  if (overlay_frame != nullptr) {
    overlay_frame->set_submit_info({.frame_boundary = false});
    overlay_encoded = overlay_frame->Encode();
  }
  const bool main_encoded = frame->Encode();

  const HcppTraversalGate::WaitResult wait_result =
      traversal_gate_->WaitForPreviousFrame();
  if (wait_result == HcppTraversalGate::WaitResult::kPreempted) {
    if (overlay_frame != nullptr) {
      overlay_frame->Discard();
    }
    frame->Discard();
    ScheduleFollowUpFrameIfValid(generation);
    return;
  }
  if (wait_result == HcppTraversalGate::WaitResult::kReset ||
      state_->destroyed.load() ||
      state_->surface_generation.load() != generation) {
    if (overlay_frame != nullptr) {
      overlay_frame->Discard();
    }
    frame->Discard();
    return;
  }

  if (overlay_frame != nullptr) {
    if (overlay_encoded) {
      overlay_frame->Submit();
      overlay_layer_has_content_this_frame_ = true;
    } else {
      overlay_frame->Discard();
    }
  }

  const bool should_schedule_follow_up_frame =
      overlay_creation_preempted && !overlay_layers.empty();

  if (main_encoded) {
    frame->Submit();
  } else {
    frame->Discard();
  }
  // Every path that posts a platform task calling swapTransaction() must call
  // sealFrameTransactions() once to keep the per-frame queue paired 1:1.
  jni_facade_->sealFrameTransactions();
  const uint64_t frame_id = traversal_gate_->MarkFrameSubmitted();
  submitted_this_frame_ = true;
  // This task must not use `this`: the embedder may be destroyed before the
  // platform thread gets to run it. Capture the gate weakly inside the stage
  // closure so |pending_stages_| never forms a strong reference cycle with
  // |HcppTraversalGate|.
  auto stage_frame = fml::MakeCopyable(
      [state = state_,
       weak_gate = std::weak_ptr<HcppTraversalGate>(traversal_gate_), frame_id,
       generation, should_schedule_follow_up_frame,
       composition_order = composition_order_, view_params = view_params_,
       jni_facade = jni_facade_, device_pixel_ratio = device_pixel_ratio_,
       slices = std::move(slices_),
       views_visible_last_frame = views_visible_last_frame_,
       overlay_layer_has_content_this_frame_]() mutable -> void {
        const bool generation_valid =
            !state->destroyed.load() &&
            state->surface_generation.load() == generation;
        if (generation_valid) {
          if (overlay_layer_has_content_this_frame_) {
            ShowOverlayLayerIfNeeded(*jni_facade,
                                     state->overlay_layer_is_shown);
          } else {
            HideOverlayLayerIfNeeded(*jni_facade,
                                     state->overlay_layer_is_shown);
          }
        }

        for (int64_t view_id : composition_order) {
          // Round, rather than truncate, the bounds onto the pixel grid. See
          // `ToPhysicalPixels` for why.
          const DlIRect view_rect =
              DlIRect::Round(GetViewRect(view_id, view_params));
          const EmbeddedViewParams& params = view_params.at(view_id);
          jni_facade->onDisplayPlatformView2(
              view_id,                //
              view_rect.GetX(),       //
              view_rect.GetY(),       //
              view_rect.GetWidth(),   //
              view_rect.GetHeight(),  //
              ToPhysicalPixels(params.sizePoints().width, device_pixel_ratio),
              ToPhysicalPixels(params.sizePoints().height, device_pixel_ratio),
              params.mutatorsStack()  //
          );
          // Remove from views visible last frame, so we can hide the rest.
          views_visible_last_frame.erase(view_id);
        }
        // Hide views that were visible last frame, but not in this frame.
        for (int64_t view_id : views_visible_last_frame) {
          jni_facade->hidePlatformView2(view_id);
        }

        jni_facade->swapTransaction();
        const bool staged = jni_facade->onEndFrame2();
        if (auto gate = weak_gate.lock()) {
          gate->OnFrameEndOnPlatformThread(frame_id, staged);
        }

        if (should_schedule_follow_up_frame && generation_valid &&
            state->on_schedule_frame) {
          state->on_schedule_frame();
        }
      });
  task_runners_.GetPlatformTaskRunner()->PostTask(
      [traversal_gate = traversal_gate_,
       stage_frame = std::move(stage_frame)]() mutable {
        traversal_gate->RunOrDeferPlatformStage(std::move(stage_frame));
      });

  views_visible_last_frame_.clear();
  views_visible_last_frame_.insert(composition_order_.begin(),
                                   composition_order_.end());
}

// |ExternalViewEmbedder|
PostPrerollResult AndroidExternalViewEmbedder2::PostPrerollAction(
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  return PostPrerollResult::kSuccess;
}

bool AndroidExternalViewEmbedder2::FrameHasPlatformLayers() {
  return !composition_order_.empty();
}

// |ExternalViewEmbedder|
DlCanvas* AndroidExternalViewEmbedder2::GetRootCanvas() {
  // On Android, the root surface is created from the on-screen render target.
  return nullptr;
}

void AndroidExternalViewEmbedder2::Reset() {
  composition_order_.clear();
  slices_.clear();
  submitted_this_frame_ = false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::BeginFrame(
    GrDirectContext* context,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  submitted_this_frame_ = false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PrepareFlutterView(
    DlISize frame_size,
    double device_pixel_ratio) {
  Reset();

  // The singular overlay surface is persistent, so it is resized in place by
  // |SurfacePool::GetLayer| rather than destroyed and recreated here.
  if (frame_size_ != frame_size) {
    // This should not block to prevent deadlocks with
    // setViewportMetrics.
    task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
        [jni_facade = jni_facade_, frame_size = frame_size]() {
          jni_facade->MaybeResizeSurfaceView(frame_size.width,
                                             frame_size.height);
        }));
  }
  surface_pool_->SetFrameSize(frame_size);

  frame_size_ = frame_size;
  device_pixel_ratio_ = device_pixel_ratio;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::CancelFrame() {
  Reset();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::EndFrame(
    bool should_resubmit_frame,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  const bool submitted = submitted_this_frame_;
  submitted_this_frame_ = false;
  if (!submitted || should_resubmit_frame || state_->destroyed.load()) {
    return;
  }
  // Enforce upstream backpressure after DoDraw() has recorded frame timings,
  // released IsGpuDisabledSyncSwitch, and released the FramePipeline slot.
  // Note: if this wait is preempted, the next frame's non-stage platform tasks
  // (e.g. MaybeResizeSurfaceView or overlay surface creation) may run ahead of
  // an earlier deferred stage; overlay show/hide and view mutations still run
  // strictly inside deferred stages in FIFO order, and SubmitFlutterView()
  // re-checks the gate before submitting.
  [[maybe_unused]] const HcppTraversalGate::WaitResult wait_result =
      traversal_gate_->WaitForPreviousFrame();
}

// |ExternalViewEmbedder|
bool AndroidExternalViewEmbedder2::SupportsDynamicThreadMerging() {
  return false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::Teardown() {
  DestroySurfaces();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::DestroySurfaces() {
  ++state_->surface_generation;
  state_->overlay_layer_is_shown.store(false);
  traversal_gate_->Reset();
  surface_pool_->DestroyLayers(jni_facade_,
                               task_runners_.GetPlatformTaskRunner());
}

void AndroidExternalViewEmbedder2::ScheduleFollowUpFrameIfValid(
    uint64_t generation) {
  if (!state_->on_schedule_frame || !task_runners_.GetPlatformTaskRunner()) {
    return;
  }
  task_runners_.GetPlatformTaskRunner()->PostTask(
      [state = state_, generation]() {
        if (!state->destroyed.load() &&
            state->surface_generation.load() == generation) {
          state->on_schedule_frame();
        }
      });
}

}  // namespace flutter
