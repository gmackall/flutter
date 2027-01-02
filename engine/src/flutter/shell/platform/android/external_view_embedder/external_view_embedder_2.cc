// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"

#include <algorithm>
#include <cmath>

#include "display_list/dl_color.h"
#include "flow/view_slicer.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "flutter/shell/platform/android/surface/platform_view_underlays.h"
#include "fml/make_copyable.h"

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

// Erases the part of the Flutter frame that the platform view shows through.
//
// The platform view is composited by the system *underneath* the Flutter
// surface, so everything Flutter needs from the mutator stack is expressed by
// the shape and opacity of this hole: clips (of any shape, antialiased) remove
// coverage, and opacity leaves `1 - opacity` of the Flutter content that was
// painted below the platform view. For an opaque platform view this is exactly
// `flutter_above OVER (platform_view * opacity OVER flutter_below)`.
void PunchPlatformViewHole(DlCanvas* canvas,
                           const EmbeddedViewParams& params,
                           const DlIRect& snapped_view_rect) {
  DlAutoCanvasRestore save(canvas, /*do_save=*/true);
  DlScalar opacity = 1.0f;
  // The accumulated transform of the mutators applied so far.
  DlMatrix transform;
  const MutatorsStack& mutators = params.mutatorsStack();
  for (auto it = mutators.Begin(); it != mutators.End(); ++it) {
    const Mutator& mutator = **it;
    switch (mutator.GetType()) {
      case MutatorType::kClipRect:
        if (transform.IsAligned2D()) {
          // The platform view's surface can only sit on whole pixels, so an
          // antialiased rect clip that lands mid-pixel (typically the platform
          // view's own bounds at a fractional scroll offset) would leave a
          // partially punched row or column along its edge. Snap such clips to
          // the same pixel grid the surface is rounded onto.
          const DlIRect device_clip = DlIRect::Round(
              mutator.GetRect().TransformAndClipBounds(transform));
          canvas->TransformReset();
          canvas->ClipRect(DlRect::Make(device_clip), DlClipOp::kIntersect,
                           /*is_aa=*/false);
          canvas->Transform(transform);
        } else {
          canvas->ClipRect(mutator.GetRect(), DlClipOp::kIntersect,
                           /*is_aa=*/true);
        }
        break;
      case MutatorType::kClipRRect:
        canvas->ClipRoundRect(mutator.GetRRect(), DlClipOp::kIntersect,
                              /*is_aa=*/true);
        break;
      case MutatorType::kClipRSE:
        canvas->ClipRoundSuperellipse(mutator.GetRSE(), DlClipOp::kIntersect,
                                      /*is_aa=*/true);
        break;
      case MutatorType::kClipPath:
        canvas->ClipPath(mutator.GetPath(), DlClipOp::kIntersect,
                         /*is_aa=*/true);
        break;
      case MutatorType::kTransform:
        canvas->Transform(mutator.GetMatrix());
        transform = transform * mutator.GetMatrix();
        break;
      case MutatorType::kOpacity:
        opacity *= mutator.GetAlphaFloat();
        break;
      case MutatorType::kBackdropFilter:
      case MutatorType::kBackdropClipRect:
      case MutatorType::kBackdropClipRRect:
      case MutatorType::kBackdropClipRSuperellipse:
      case MutatorType::kBackdropClipPath:
        break;
    }
  }
  const bool axis_aligned = transform.IsAligned2D();
  DlPaint paint;
  paint.setBlendMode(DlBlendMode::kDstOut);
  paint.setColor(DlColor::kBlack().withAlphaF(opacity));
  if (axis_aligned) {
    // The SurfaceControl can only be placed on whole pixels. Punch exactly
    // the pixels it covers so no seam can open up along its edges.
    canvas->TransformReset();
    canvas->DrawRect(DlRect::Make(snapped_view_rect), paint);
  } else {
    canvas->DrawRect(DlRect::MakeSize(params.sizePoints()), paint);
  }
}

}  // namespace

AndroidExternalViewEmbedder2::AndroidExternalViewEmbedder2(
    const AndroidContext& android_context,
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    std::shared_ptr<AndroidSurfaceFactory> surface_factory,
    const TaskRunners& task_runners)
    : ExternalViewEmbedder(),
      android_context_(android_context),
      jni_facade_(std::move(jni_facade)),
      surface_factory_(std::move(surface_factory)),
      surface_pool_(
          std::make_unique<SurfacePool>(/*use_new_surface_methods=*/true)),
      task_runners_(task_runners) {}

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

  const bool use_underlays = PlatformViewUnderlays::IsEnabled();
  if (use_underlays && FrameHasPlatformLayers()) {
    SubmitFlutterViewWithUnderlays(std::move(frame));
    return;
  }

  if (!FrameHasPlatformLayers()) {
    if (use_underlays) {
      // Hide every underlay in the transaction that presents this frame.
      PlatformViewUnderlays::GetInstance().SetFramePlacements({});
      underlay_geometry_.clear();
    }
    frame->Submit();
    jni_facade_->sealFrameTransactions();
    // This task must not use `this`: the embedder may be destroyed before the
    // platform thread gets to run it.
    task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
        [jni_facade = jni_facade_, overlay_layer_state = overlay_layer_state_,
         views_visible_last_frame = views_visible_last_frame_]() {
          HideOverlayLayerIfNeeded(jni_facade.get(), overlay_layer_state.get());
          for (int64_t view_id : views_visible_last_frame) {
            jni_facade->hidePlatformView2(view_id);
          }

          jni_facade->swapTransaction();
          jni_facade->onEndFrame2();
        }));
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

  // Create the overlay frame on the raster thread when an overlay slice is
  // present. The backing SurfaceControl is reparented to the root surface on
  // the platform thread when the frame's transactions are committed.
  std::shared_ptr<OverlayLayer> overlay_layer;
  std::unique_ptr<SurfaceFrame> overlay_frame;
  for (size_t i = 0; i < composition_order_.size(); i++) {
    int64_t view_id = composition_order_[i];
    std::unordered_map<int64_t, DlRect>::const_iterator overlay =
        overlay_layers.find(view_id);

    if (overlay == overlay_layers.end()) {
      continue;
    }
    if (overlay_frame == nullptr) {
      overlay_layer = surface_pool_->GetLayer(context, android_context_,
                                              jni_facade_, surface_factory_);
      if (overlay_layer == nullptr || overlay_layer->surface == nullptr) {
        FML_LOG(WARNING)
            << "Failed to acquire overlay layer; dropping overlay content for "
               "this frame.";
        break;
      }
      overlay_frame = overlay_layer->surface->AcquireFrame(frame_size_);
      if (overlay_frame == nullptr) {
        FML_DLOG(WARNING)
            << "Failed to acquire overlay frame; dropping overlay content for "
               "this frame.";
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
  const bool overlay_layer_has_content_this_frame = (overlay_frame != nullptr);
  if (overlay_frame != nullptr) {
    overlay_frame->set_submit_info({.frame_boundary = false});
    overlay_frame->Submit();
  }

  frame->Submit();
  // Every path that posts a platform task calling swapTransaction() must call
  // sealFrameTransactions() once to keep the per-frame queue paired 1:1.
  jni_facade_->sealFrameTransactions();
  // This task must not use `this`: the embedder may be destroyed before the
  // platform thread gets to run it.
  task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
      [composition_order = composition_order_, view_params = view_params_,
       jni_facade = jni_facade_, device_pixel_ratio = device_pixel_ratio_,
       slices = std::move(slices_),
       views_visible_last_frame = views_visible_last_frame_,
       overlay_layer_state = overlay_layer_state_,
       overlay_layer_has_content_this_frame]() mutable -> void {
        if (overlay_layer_has_content_this_frame) {
          ShowOverlayLayerIfNeeded(jni_facade.get(), overlay_layer_state.get());
        } else {
          HideOverlayLayerIfNeeded(jni_facade.get(), overlay_layer_state.get());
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
        jni_facade->onEndFrame2();
      }));

  views_visible_last_frame_.clear();
  views_visible_last_frame_.insert(composition_order_.begin(),
                                   composition_order_.end());
}

void AndroidExternalViewEmbedder2::SubmitFlutterViewWithUnderlays(
    std::unique_ptr<SurfaceFrame> frame) {
  TRACE_EVENT0("flutter",
               "AndroidExternalViewEmbedder2::SubmitFlutterViewWithUnderlays");
  PlatformViewUnderlays& underlays = PlatformViewUnderlays::GetInstance();
  DlCanvas* canvas = frame->Canvas();

  struct Notification {
    int64_t view_id;
    UnderlayGeometry geometry;
    MutatorsStack mutators;
  };
  std::vector<Notification> notifications;
  std::vector<PlatformViewUnderlays::Placement> placements;
  placements.reserve(composition_order_.size());

  for (int64_t view_id : composition_order_) {
    const EmbeddedViewParams& params = view_params_.at(view_id);
    // Round, rather than truncate, onto the pixel grid. See `ToPhysicalPixels`.
    const DlIRect view_rect = DlIRect::Round(params.finalBoundingRect());
    const UnderlayGeometry geometry = {
        .x = view_rect.GetX(),
        .y = view_rect.GetY(),
        .width = view_rect.GetWidth(),
        .height = view_rect.GetHeight(),
        .view_width =
            ToPhysicalPixels(params.sizePoints().width, device_pixel_ratio_),
        .view_height =
            ToPhysicalPixels(params.sizePoints().height, device_pixel_ratio_),
    };

    // Until the platform view has produced a frame there is nothing to show
    // through a hole, so Flutter keeps painting over it.
    if (underlays.IsReady(view_id) && geometry.view_width > 0 &&
        geometry.view_height > 0) {
      PunchPlatformViewHole(canvas, params, view_rect);
      placements.push_back({
          .view_id = view_id,
          .x = static_cast<float>(geometry.x),
          .y = static_cast<float>(geometry.y),
          .scale_x = static_cast<float>(geometry.width) / geometry.view_width,
          .scale_y = static_cast<float>(geometry.height) / geometry.view_height,
      });
    }

    // Everything Flutter painted above this platform view goes into the same
    // frame, on top of the hole.
    auto& slice = slices_.at(view_id);
    slice->end_recording();
    slice->render_into(canvas);

    auto last = underlay_geometry_.find(view_id);
    if (last == underlay_geometry_.end() || last->second != geometry) {
      underlay_geometry_[view_id] = geometry;
      notifications.push_back({view_id, geometry, params.mutatorsStack()});
    }
  }

  // The swapchain asks for its transaction while the frame is submitted; the
  // placements must be in place before that.
  underlays.SetFramePlacements(std::move(placements));
  frame->Submit();
  jni_facade_->sealFrameTransactions();

  std::vector<int64_t> hidden;
  for (int64_t view_id : views_visible_last_frame_) {
    if (std::find(composition_order_.begin(), composition_order_.end(),
                  view_id) == composition_order_.end()) {
      hidden.push_back(view_id);
      underlay_geometry_.erase(view_id);
    }
  }
  views_visible_last_frame_.clear();
  views_visible_last_frame_.insert(composition_order_.begin(),
                                   composition_order_.end());

  if (notifications.empty() && hidden.empty()) {
    return;
  }
  // Nothing on screen depends on this task: it only keeps the Java side's
  // idea of the layout (size of the platform view's window, input routing,
  // accessibility) up to date.
  task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
      [jni_facade = jni_facade_, notifications = std::move(notifications),
       hidden = std::move(hidden)]() {
        for (const Notification& n : notifications) {
          jni_facade->onDisplayPlatformView2(
              n.view_id, n.geometry.x, n.geometry.y, n.geometry.width,
              n.geometry.height, n.geometry.view_width, n.geometry.view_height,
              n.mutators);
        }
        for (int64_t view_id : hidden) {
          jni_facade->hidePlatformView2(view_id);
        }
      }));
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
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::BeginFrame(
    GrDirectContext* context,
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {}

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
    const fml::RefPtr<fml::RasterThreadMerger>& raster_thread_merger) {}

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
  if (!surface_pool_->HasLayers() && !surface_pool_->HasJavaOverlay()) {
    return;
  }
  fml::AutoResetWaitableEvent latch;
  fml::TaskRunner::RunNowOrPostTask(
      task_runners_.GetPlatformTaskRunner(), [&]() {
        surface_pool_->DestroyLayers(jni_facade_);
        *overlay_layer_state_ = OverlayLayerState::kDestroyed;
        latch.Signal();
      });
  latch.Wait();
  overlay_layer_state_ =
      std::make_shared<OverlayLayerState>(OverlayLayerState::kHidden);
}

void AndroidExternalViewEmbedder2::ShowOverlayLayerIfNeeded(
    PlatformViewAndroidJNI* jni_facade,
    OverlayLayerState* state) {
  if (*state == OverlayLayerState::kHidden) {
    jni_facade->showOverlaySurface2();
    *state = OverlayLayerState::kShown;
  }
}

void AndroidExternalViewEmbedder2::HideOverlayLayerIfNeeded(
    PlatformViewAndroidJNI* jni_facade,
    OverlayLayerState* state) {
  if (*state == OverlayLayerState::kShown) {
    jni_facade->hideOverlaySurface2();
    *state = OverlayLayerState::kHidden;
  }
}

}  // namespace flutter
