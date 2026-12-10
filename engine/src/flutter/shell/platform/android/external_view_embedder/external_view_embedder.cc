// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder.h"

#include <cmath>
#include <utility>

#include "flow/view_slicer.h"
#include "flutter/common/constants.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/task_runner.h"
#include "flutter/fml/trace_event.h"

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

}  // namespace

namespace {

void FlattenSlicesIntoCanvas(
    const std::vector<int64_t>& composition_order,
    const std::unordered_map<int64_t, std::unique_ptr<EmbedderViewSlice>>&
        slices,
    DlCanvas* canvas) {
  if (canvas == nullptr) {
    return;
  }
  for (int64_t view_id : composition_order) {
    auto it = slices.find(view_id);
    if (it == slices.end() || !it->second) {
      continue;
    }
    EmbedderViewSlice* slice = it->second.get();
    if (slice->canvas() != nullptr) {
      slice->end_recording();
    }
    slice->render_into(canvas);
  }
}

}  // namespace

AndroidExternalViewEmbedder::AndroidExternalViewEmbedder(
    const AndroidContext& android_context,
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    std::shared_ptr<AndroidSurfaceFactory> surface_factory,
    const TaskRunners& task_runners,
    std::function<void()> on_schedule_frame)
    : ExternalViewEmbedder(),
      android_context_(android_context),
      jni_facade_(std::move(jni_facade)),
      surface_factory_(std::move(surface_factory)),
      surface_pool_(
          std::make_shared<SurfacePool>(/*use_new_surface_methods=*/false)),
      task_runners_(task_runners),
      on_schedule_frame_(std::move(on_schedule_frame)),
      state_(std::make_shared<EmbedderState>()) {}

AndroidExternalViewEmbedder::~AndroidExternalViewEmbedder() {
  std::lock_guard lock(state_->mutex);
  state_->destroyed = true;
  state_->want_hc = false;
  state_->hc_surface_ready = false;
  state_->java_converted = false;
  state_->entry_pending = false;
  state_->exit_pending = false;
  state_->transition_generation++;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::PrerollCompositeEmbeddedView(
    int64_t view_id,
    std::unique_ptr<EmbeddedViewParams> params) {
  TRACE_EVENT0("flutter",
               "AndroidExternalViewEmbedder::PrerollCompositeEmbeddedView");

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
DlCanvas* AndroidExternalViewEmbedder::CompositeEmbeddedView(int64_t view_id) {
  if (slices_.count(view_id) == 1) {
    return slices_.at(view_id)->canvas();
  }
  return nullptr;
}

DlRect AndroidExternalViewEmbedder::GetViewRect(int64_t view_id) const {
  const EmbeddedViewParams& params = view_params_.at(view_id);
  // TODO(egarciad): The rect should be computed from the mutator stack.
  // (Clipping is missing)
  // https://github.com/flutter/flutter/issues/59821
  return params.finalBoundingRect();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::SubmitFlutterView(
    int64_t flutter_view_id,
    GrDirectContext* context,
    const std::shared_ptr<impeller::AiksContext>& aiks_context,
    std::unique_ptr<SurfaceFrame> frame) {
  TRACE_EVENT0("flutter", "AndroidExternalViewEmbedder::SubmitFlutterView");
  // TODO(dkwingsmt): This class only supports rendering into the implicit view.
  // Properly support multi-view in the future.
  FML_DCHECK(flutter_view_id == kFlutterImplicitViewId);

  if (!FrameHasPlatformLayers()) {
    frame->Submit();

    bool should_post_exit = false;
    {
      std::lock_guard lock(state_->mutex);
      if (state_->want_hc || state_->hc_surface_ready ||
          state_->entry_pending || state_->java_converted) {
        should_post_exit =
            (state_->hc_surface_ready || state_->java_converted) &&
            !state_->exit_pending;
        state_->want_hc = false;
        state_->hc_surface_ready = false;
        state_->entry_pending = false;
        if (should_post_exit) {
          state_->exit_pending = true;
        }
        ++state_->transition_generation;
      }
    }

    if (should_post_exit) {
      // Revert the FlutterImageView asynchronously on the platform thread by
      // reconciling against the latest desired state. Reverting resumes the
      // previous surface (which can wait on the raster thread), so it runs
      // asynchronously rather than inside a blocking wait.
      task_runners_.GetPlatformTaskRunner()->PostTask(
          [state = state_, jni_facade = jni_facade_]() {
            bool should_revert = false;
            {
              std::lock_guard lock(state->mutex);
              state->exit_pending = false;
              if (!state->destroyed && !state->want_hc &&
                  state->java_converted) {
                state->java_converted = false;
                should_revert = true;
              }
            }
            if (should_revert) {
              jni_facade->FlutterViewRevertImageView();
            }
          });
    }
    return;
  }

  bool hc_surface_ready = false;
  bool should_post_entry = false;
  uint64_t entry_generation = 0;
  {
    std::lock_guard lock(state_->mutex);
    state_->want_hc = true;
    hc_surface_ready = state_->hc_surface_ready;
    if (!hc_surface_ready && !state_->entry_pending) {
      state_->entry_pending = true;
      entry_generation = ++state_->transition_generation;
      should_post_entry = true;
    }
  }

  if (!hc_surface_ready) {
    // Always submit the already-acquired root SurfaceFrame so Vulkan swapchain
    // images and render_ready semaphores are never leaked across multi-frame
    // entry transitions or when synchronizeToNativeViewHierarchy is false.
    // Flatten all post-platform-view slices into the root canvas first so
    // Flutter UI painted above the platform view is preserved while the
    // non-HC surface is still on screen.
    FlattenSlicesIntoCanvas(composition_order_, slices_, frame->Canvas());
    frame->Submit();

    // Convert the FlutterView to FlutterImageView asynchronously on the
    // platform thread. Converting calls `swapSurface` (which waits on the
    // raster thread), so it must run asynchronously rather than inside a
    // cancelable preemptible wait.
    if (should_post_entry) {
      task_runners_.GetPlatformTaskRunner()->PostTask(
          [state = state_, jni_facade = jni_facade_,
           on_schedule_frame = on_schedule_frame_, entry_generation]() {
            bool should_revert_instead = false;
            {
              std::lock_guard lock(state->mutex);
              if (state->destroyed || !state->want_hc ||
                  state->transition_generation != entry_generation) {
                if (state->transition_generation == entry_generation) {
                  state->entry_pending = false;
                }
                if (!state->destroyed && !state->want_hc &&
                    state->java_converted) {
                  state->java_converted = false;
                  state->hc_surface_ready = false;
                  should_revert_instead = true;
                } else {
                  return;
                }
              }
            }
            if (should_revert_instead) {
              jni_facade->FlutterViewRevertImageView();
              return;
            }
            const bool converted = jni_facade->FlutterViewConvertToImageView();
            bool should_revert = false;
            bool should_schedule_frame = false;
            {
              std::lock_guard lock(state->mutex);
              if (state->transition_generation == entry_generation) {
                state->entry_pending = false;
              }
              if (converted) {
                state->java_converted = true;
                if (state->destroyed || !state->want_hc ||
                    state->transition_generation != entry_generation) {
                  should_revert = !state->destroyed && !state->want_hc;
                  if (should_revert) {
                    state->java_converted = false;
                  }
                  state->hc_surface_ready = false;
                } else {
                  state->hc_surface_ready = true;
                  should_schedule_frame = true;
                }
              }
            }
            if (should_revert) {
              jni_facade->FlutterViewRevertImageView();
            } else if (should_schedule_frame && on_schedule_frame) {
              // PlatformViewAndroid::NotifySurfaceWindowChanged already
              // schedules a frame when swapSurface runs, but scheduling here
              // also covers synchronizeToNativeViewHierarchy == false and
              // reuse paths that skip swapSurface.
              on_schedule_frame();
            }
          });
    }
    return;
  }

  // If the platform thread is already in a blocking wait, flatten slices and
  // submit the root frame so Vulkan swapchain bookkeeping stays balanced (and
  // synchronizeToNativeViewHierarchy == false does not present a partial
  // frame), skip acquiring or submitting overlay ImageReader buffers, and
  // schedule a follow-up frame.
  if (task_runners_.GetPlatformTaskRunner()->IsPreempted()) {
    FlattenSlicesIntoCanvas(composition_order_, slices_, frame->Canvas());
    frame->Submit();
    pending_composition_entries_.clear();
    has_pending_commit_ = false;
    frame_preempted_ = true;
    if (on_schedule_frame_) {
      on_schedule_frame_();
    }
    return;
  }

  std::unordered_map<int64_t, DlRect> view_rects;
  for (auto platform_id : composition_order_) {
    view_rects[platform_id] = GetViewRect(platform_id);
  }

  std::unordered_map<int64_t, DlRect> overlay_layers =
      SliceViews(frame->Canvas(),     //
                 composition_order_,  //
                 slices_,             //
                 view_rects           //
      );

  // Submit the background canvas frame before switching the GL context to
  // the overlay surfaces.
  frame->Submit();

  pending_composition_entries_.clear();
  pending_composition_entries_.reserve(composition_order_.size());
  frame_preempted_ = false;

  for (int64_t view_id : composition_order_) {
    // Round, rather than truncate, the bounds onto the pixel grid. See
    // `ToPhysicalPixels` for why.
    const DlIRect view_rect = DlIRect::Round(GetViewRect(view_id));
    const EmbeddedViewParams& params = view_params_.at(view_id);

    PendingCompositionEntry entry;
    entry.view_id = static_cast<int>(view_id);
    entry.x = view_rect.GetX();
    entry.y = view_rect.GetY();
    entry.width = view_rect.GetWidth();
    entry.height = view_rect.GetHeight();
    entry.view_width =
        ToPhysicalPixels(params.sizePoints().width, device_pixel_ratio_);
    entry.view_height =
        ToPhysicalPixels(params.sizePoints().height, device_pixel_ratio_);
    entry.mutators_stack = params.mutatorsStack();

    std::unordered_map<int64_t, DlRect>::const_iterator overlay =
        overlay_layers.find(view_id);
    if (overlay != overlay_layers.end()) {
      std::unique_ptr<SurfaceFrame> overlay_frame =
          CreateSurfaceIfNeeded(context,                    //
                                view_id,                    //
                                slices_.at(view_id).get(),  //
                                overlay->second,            //
                                &entry.overlay              //
          );
      if (frame_preempted_) {
        break;
      }
      if (overlay_frame) {
        overlay_frame->Submit();
      }
    }

    pending_composition_entries_.push_back(std::move(entry));
  }

  if (frame_preempted_) {
    pending_composition_entries_.clear();
    has_pending_commit_ = false;
    if (on_schedule_frame_) {
      on_schedule_frame_();
    }
  } else {
    has_pending_commit_ = true;
  }
}

std::unique_ptr<SurfaceFrame>
AndroidExternalViewEmbedder::CreateSurfaceIfNeeded(
    GrDirectContext* context,
    int64_t view_id,
    EmbedderViewSlice* slice,
    const DlRect& rect,
    std::optional<PendingOverlay>* out_overlay) {
  bool was_preempted = false;
  std::shared_ptr<OverlayLayer> layer = surface_pool_->GetLayer(
      context, android_context_, jni_facade_, surface_factory_,
      task_runners_.GetPlatformTaskRunner(), &was_preempted);
  if (was_preempted) {
    frame_preempted_ = true;
    return nullptr;
  }
  if (!layer || !layer->surface) {
    return nullptr;
  }

  std::unique_ptr<SurfaceFrame> frame =
      layer->surface->AcquireFrame(frame_size_);
  if (!frame) {
    return nullptr;
  }

  *out_overlay = PendingOverlay{
      .id = layer->id,
      .x = static_cast<int>(rect.GetX()),
      .y = static_cast<int>(rect.GetY()),
      .width = static_cast<int>(rect.GetWidth()),
      .height = static_cast<int>(rect.GetHeight()),
  };

  DlCanvas* overlay_canvas = frame->Canvas();
  overlay_canvas->Clear(DlColor::kTransparent());
  // Offset the picture since its absolute position on the scene is determined
  // by the position of the overlay view.
  overlay_canvas->Translate(-rect.GetX(), -rect.GetY());
  slice->render_into(overlay_canvas);
  return frame;
}

// |ExternalViewEmbedder|
PostPrerollResult AndroidExternalViewEmbedder::PostPrerollAction(
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  return PostPrerollResult::kSuccess;
}

bool AndroidExternalViewEmbedder::FrameHasPlatformLayers() {
  return !composition_order_.empty();
}

// |ExternalViewEmbedder|
DlCanvas* AndroidExternalViewEmbedder::GetRootCanvas() {
  // On Android, the root surface is created from the on-screen render target.
  return nullptr;
}

void AndroidExternalViewEmbedder::Reset() {
  composition_order_.clear();
  slices_.clear();
  pending_composition_entries_.clear();
  has_pending_commit_ = false;
  frame_preempted_ = false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::BeginFrame(
    GrDirectContext* context,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::PrepareFlutterView(
    DlISize frame_size,
    double device_pixel_ratio) {
  Reset();

  // Overlay layers are allocated for the current frame size, so the layers in
  // the pool can't be recycled after the size changes. Release them without
  // waiting for the platform thread, since the platform thread may be waiting
  // for the raster thread (for example during surfaceChanged or window swap).
  if (frame_size_ != frame_size) {
    ReleaseOverlayLayers();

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
void AndroidExternalViewEmbedder::CancelFrame() {
  Reset();
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::EndFrame(
    bool should_resubmit_frame,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {
  surface_pool_->RecycleLayers();
  if (!has_pending_commit_) {
    return;
  }

  has_pending_commit_ = false;
  std::vector<PendingCompositionEntry> entries =
      std::move(pending_composition_entries_);
  pending_composition_entries_.clear();

  uint64_t commit_generation = 0;
  {
    std::lock_guard lock(state_->mutex);
    if (state_->destroyed || !state_->hc_surface_ready) {
      return;
    }
    commit_generation = state_->transition_generation;
  }

  // Use kCancelIfPending because all captures are owned by value and
  // FlutterViewOnDisplayPlatformView invokes third-party PlatformView attach
  // and focus callbacks (which can synchronously dispatch into merged-UI Dart).
  // Canceling while pending avoids stale commits; detaching while running
  // prevents deadlocks or FML_CHECK crashes if plugin/Dart code enters a
  // blocking FML wait. If a running commit detaches, the next frame may briefly
  // mix root and overlay images for one frame until the scheduled follow-up
  // frame commits cleanly.
  fml::PreemptibleWaitResult result =
      fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
          task_runners_.GetPlatformTaskRunner(),
          [state = state_, jni_facade = jni_facade_, commit_generation,
           entries = std::move(entries)]() {
            {
              std::lock_guard lock(state->mutex);
              if (state->destroyed || !state->hc_surface_ready ||
                  state->transition_generation != commit_generation) {
                return;
              }
            }
            jni_facade->FlutterViewBeginHybridCompositionFrame();
            for (const PendingCompositionEntry& entry : entries) {
              jni_facade->FlutterViewOnDisplayPlatformView(
                  entry.view_id, entry.x, entry.y, entry.width, entry.height,
                  entry.view_width, entry.view_height, entry.mutators_stack);
              if (entry.overlay.has_value()) {
                jni_facade->FlutterViewDisplayOverlaySurface(
                    entry.overlay->id, entry.overlay->x, entry.overlay->y,
                    entry.overlay->width, entry.overlay->height);
              }
            }
            jni_facade->FlutterViewEndHybridCompositionFrame();
          },
          fml::PreemptionAction::kCancelIfPending);

  if (result == fml::PreemptibleWaitResult::kPreempted && on_schedule_frame_) {
    on_schedule_frame_();
  }
}

// |ExternalViewEmbedder|
bool AndroidExternalViewEmbedder::SupportsDynamicThreadMerging() {
  return false;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder::Teardown() {
  // Invariant: every native teardown path (FlutterView detach, surface-lost
  // revert, engine destroy) also resets the Java FlutterView image-view state,
  // so clearing java_converted here keeps native and Java state aligned.
  {
    std::lock_guard lock(state_->mutex);
    state_->want_hc = false;
    state_->hc_surface_ready = false;
    state_->java_converted = false;
    state_->entry_pending = false;
    state_->exit_pending = false;
    state_->transition_generation++;
  }
  DestroySurfaces();
}

void AndroidExternalViewEmbedder::DestroySurfaces() {
  surface_pool_->DestroyLayers(jni_facade_,
                               task_runners_.GetPlatformTaskRunner());
}

void AndroidExternalViewEmbedder::ReleaseOverlayLayers() {
  std::vector<std::shared_ptr<OverlayLayer>> layers =
      surface_pool_->TakeLayers();
  if (layers.empty()) {
    return;
  }
  // Release the rendering surfaces on the thread that renders into them.
  layers.clear();

  // Destroy the stale Java overlay surfaces on the platform thread without
  // waiting. If a subsequent |SurfacePool::GetLayer| runs on the platform
  // thread ahead of this task, it flushes the pending destroy before
  // allocating a new overlay surface, turning this posted call into a no-op.
  fml::TaskRunner::RunNowOrPostTask(
      task_runners_.GetPlatformTaskRunner(),
      [jni_facade = jni_facade_,
       pool = std::weak_ptr<SurfacePool>(surface_pool_)]() {
        if (std::shared_ptr<SurfacePool> locked_pool = pool.lock()) {
          locked_pool->DestroyPendingLayers(jni_facade);
        }
      });
}

}  // namespace flutter
