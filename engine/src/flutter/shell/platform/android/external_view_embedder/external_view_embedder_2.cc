// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"

#include <cmath>
#include <vector>

#include "display_list/dl_blend_mode.h"
#include "display_list/dl_color.h"
#include "display_list/dl_paint.h"
#include "display_list/dl_sampling_options.h"
#include "flow/view_slicer.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "flutter/impeller/renderer/backend/vulkan/context_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/external_frame_sync_vk.h"
#include "flutter/shell/platform/android/android_rendering_selector.h"
#include "flutter/shell/platform/android/external_view_embedder/pattern_f_classifier.h"
#include "flutter/shell/platform/android/external_view_embedder/pattern_f_registry.h"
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

void ApplyMutatorsClipsAndTransforms(DlCanvas* canvas,
                                     const MutatorsStack& stack) {
  for (auto it = stack.Begin(); it != stack.End(); ++it) {
    const Mutator& m = **it;
    switch (m.GetType()) {
      case MutatorType::kTransform:
        canvas->Transform(m.GetMatrix());
        break;
      case MutatorType::kClipRect:
        canvas->ClipRect(m.GetRect(), DlClipOp::kIntersect, /*is_aa=*/true);
        break;
      case MutatorType::kClipRRect:
        canvas->ClipRoundRect(m.GetRRect(), DlClipOp::kIntersect,
                              /*is_aa=*/true);
        break;
      case MutatorType::kClipRSE:
        canvas->ClipRoundSuperellipse(m.GetRSE(), DlClipOp::kIntersect,
                                      /*is_aa=*/true);
        break;
      case MutatorType::kClipPath:
        canvas->ClipPath(m.GetPath(), DlClipOp::kIntersect, /*is_aa=*/true);
        break;
      case MutatorType::kOpacity:
      case MutatorType::kBackdropFilter:
      case MutatorType::kBackdropClipRect:
      case MutatorType::kBackdropClipRRect:
      case MutatorType::kBackdropClipRSuperellipse:
      case MutatorType::kBackdropClipPath:
        break;
    }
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

  if (PatternFRegistry::Get().IsEnabled()) {
    SubmitPatternFFrame(flutter_view_id, aiks_context, std::move(frame));
    return;
  }

  if (!FrameHasPlatformLayers()) {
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

void AndroidExternalViewEmbedder2::SubmitPatternFFrame(
    int64_t flutter_view_id,
    const std::shared_ptr<impeller::AiksContext>& aiks_context,
    std::unique_ptr<SurfaceFrame> frame) {
  TRACE_EVENT0("flutter", "AndroidExternalViewEmbedder2::SubmitPatternFFrame");
  auto& registry = PatternFRegistry::Get();

  std::shared_ptr<impeller::ContextVK> context_vk;
  if (android_context_.RenderingApi() ==
          AndroidRenderingAPI::kImpellerVulkan &&
      android_context_.GetImpellerContext()) {
    context_vk = std::static_pointer_cast<impeller::ContextVK>(
        android_context_.GetImpellerContext());
  }

  std::vector<PatternFTxOp> ops;
  std::vector<int64_t> views_to_hide;

  if (!FrameHasPlatformLayers()) {
    for (int64_t old_id : views_visible_last_frame_) {
      PatternFTxOp hide;
      hide.view_id = old_id;
      hide.visible = false;
      ops.push_back(std::move(hide));
      views_to_hide.push_back(old_id);
      views_last_sent_size_.erase(old_id);
    }
    registry.StageFrameTransactionOps(std::move(ops), /*root_opaque=*/true);
    frame->Submit();
    registry.ClearStagedTransactionOps();
    if (context_vk) {
      impeller::ExternalFrameSyncVK::Clear(context_vk.get());
    }
    if (!views_to_hide.empty()) {
      task_runners_.GetPlatformTaskRunner()->PostTask(
          [jni_facade = jni_facade_,
           views_to_hide = std::move(views_to_hide)]() {
            for (int64_t id : views_to_hide) {
              jni_facade->hidePlatformView2(id);
            }
          });
    }
    views_visible_last_frame_.clear();
    return;
  }

  const size_t count = composition_order_.size();
  // Finalize slices first so backdrop-filter detection is available for all
  // overlay slices above each platform view.
  for (int64_t view_id : composition_order_) {
    slices_[view_id]->end_recording();
  }
  std::vector<bool> has_later_backdrop(count, false);
  bool running_backdrop = false;
  for (size_t idx = count; idx-- > 0;) {
    if (slices_[composition_order_[idx]]->has_backdrop_filter()) {
      running_backdrop = true;
    }
    has_later_backdrop[idx] = running_backdrop;
  }

  std::vector<PatternFRegistry::ViewStateSnapshot> snapshots;
  std::vector<PatternFViewInput> inputs;
  snapshots.reserve(count);
  inputs.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    int64_t view_id = composition_order_[i];
    auto snap = registry.GetSnapshot(view_id);
    PatternFViewInput in;
    in.view_id = view_id;
    in.params = &view_params_.at(view_id);
    in.has_surface_view = snap.has_surface_view;
    in.is_opaque_hint = snap.is_opaque_hint;
    in.has_overlay_backdrop_filter = has_later_backdrop[i];
    snapshots.push_back(snap);
    inputs.push_back(in);
  }

  const auto decisions = ClassifyPatternFViews(inputs, registry.GetMode(),
                                               registry.GetMaxUnderlayPlanes());

  std::vector<int64_t> views_needing_platform_sync;
  absl::flat_hash_set<int64_t> visible_this_frame;
  visible_this_frame.reserve(count);
  int sink1_count = 0;
  DlCanvas* root_canvas = frame->Canvas();
  const double dpr = device_pixel_ratio_ > 0.0 ? device_pixel_ratio_ : 1.0;

  for (size_t i = 0; i < count; ++i) {
    const int64_t view_id = composition_order_[i];
    visible_this_frame.insert(view_id);
    const EmbeddedViewParams& params = view_params_.at(view_id);
    const auto& snap = snapshots[i];
    const auto& dec = decisions[i];
    const DlMatrix& m = params.transformMatrix();
    const int32_t phys_w = ToPhysicalPixels(params.sizePoints().width, dpr);
    const int32_t phys_h = ToPhysicalPixels(params.sizePoints().height, dpr);
    const DlIRect view_rect = DlIRect::Round(params.finalBoundingRect());

    bool is_new = false;
    auto shared = registry.AcquireCurrentImage(view_id, &is_new);

    bool needs_settle = false;
    registry.RecordFramePlacement(view_id, dec.sink, view_rect.GetX(),
                                  view_rect.GetY(), view_rect.GetWidth(),
                                  view_rect.GetHeight(), &needs_settle);

    auto sz_it = views_last_sent_size_.find(view_id);
    const bool size_changed =
        (sz_it == views_last_sent_size_.end() || sz_it->second.first != phys_w ||
         sz_it->second.second != phys_h);
    if (!snap.registered || size_changed || needs_settle) {
      views_last_sent_size_[view_id] = {phys_w, phys_h};
      views_needing_platform_sync.push_back(view_id);
    }

    if (dec.sink == PatternFSink::kUnderlaySc) {
      if (snap.registered && (snap.has_surface_view || shared != nullptr)) {
        float sx = static_cast<float>(m.m[0] / dpr);
        float sy = static_cast<float>(m.m[5] / dpr);
        if (std::fabs(sx - 1.0f) < 1e-4f) {
          sx = 1.0f;
        }
        if (std::fabs(sy - 1.0f) < 1e-4f) {
          sy = 1.0f;
        }
        PatternFTxOp op;
        op.view_id = view_id;
        op.visible = true;
        op.x = static_cast<int32_t>(std::lround(m.m[12]));
        op.y = static_cast<int32_t>(std::lround(m.m[13]));
        op.z = -1000 + static_cast<int32_t>(i);
        op.scale_x = sx;
        op.scale_y = sy;
        if (dec.has_axis_aligned_crop) {
          if (dec.clip_bounds_px.IsEmpty()) {
            op.visible = false;
          } else {
            op.has_crop = true;
            op.crop_l = static_cast<int32_t>(
                std::floor((dec.clip_bounds_px.GetLeft() - m.m[12]) / sx));
            op.crop_t = static_cast<int32_t>(
                std::floor((dec.clip_bounds_px.GetTop() - m.m[13]) / sy));
            op.crop_r = static_cast<int32_t>(
                std::ceil((dec.clip_bounds_px.GetRight() - m.m[12]) / sx));
            op.crop_b = static_cast<int32_t>(
                std::ceil((dec.clip_bounds_px.GetBottom() - m.m[13]) / sy));
            op.crop_l = std::max<int32_t>(0, op.crop_l);
            op.crop_t = std::max<int32_t>(0, op.crop_t);
            op.crop_r = std::min<int32_t>(phys_w, op.crop_r);
            op.crop_b = std::min<int32_t>(phys_h, op.crop_b);
            if (op.crop_r <= op.crop_l || op.crop_b <= op.crop_t) {
              op.visible = false;
            }
          }
        }
        if (op.visible) {
          DlPaint punch;
          punch.setAntiAlias(dec.has_non_rect_clip);
          if (dec.opacity >= 0.999f) {
            punch.setBlendMode(DlBlendMode::kClear);
          } else {
            punch.setBlendMode(DlBlendMode::kDstOut);
            punch.setColor(DlColor::kBlack().withAlphaF(dec.opacity));
          }
          int save_count = root_canvas->GetSaveCount();
          root_canvas->Save();
          ApplyMutatorsClipsAndTransforms(root_canvas, params.mutatorsStack());
          root_canvas->DrawRect(DlRect::MakeSize(params.sizePoints()), punch);
          root_canvas->RestoreToCount(save_count);

          op.push_buffer = (shared != nullptr);
          op.buffer_to_push = shared;
          ++sink1_count;
        }
        ops.push_back(std::move(op));
      } else {
        PatternFTxOp hide;
        hide.view_id = view_id;
        hide.visible = false;
        ops.push_back(std::move(hide));
      }
    } else {
      // Sink 2: hide Sink 1 SurfaceControl atomically in the same transaction
      // and sample the exact same AHardwareBuffer inline in Impeller.
      PatternFTxOp hide;
      hide.view_id = view_id;
      hide.visible = false;
      ops.push_back(std::move(hide));

      if (shared != nullptr && context_vk != nullptr) {
        auto inline_frame =
            registry.PrepareInlineImage(view_id, shared, context_vk);
        if (inline_frame.image != nullptr) {
          impeller::ExternalFrameSyncVK::Add(
              context_vk.get(), std::move(inline_frame.acquire_fence),
              inline_frame.shared);
          DlPaint img_paint;
          img_paint.setOpacity(dec.opacity);
          img_paint.setAntiAlias(true);
          int save_count = root_canvas->GetSaveCount();
          root_canvas->Save();
          ApplyMutatorsClipsAndTransforms(root_canvas, params.mutatorsStack());
          root_canvas->DrawImageRect(
              inline_frame.image, DlRect::MakeSize(params.sizePoints()),
              DlImageSampling::kLinear, &img_paint,
              DlSrcRectConstraint::kStrict);
          root_canvas->RestoreToCount(save_count);
        }
      }
    }

    slices_[view_id]->render_into(root_canvas);
  }

  for (int64_t old_id : views_visible_last_frame_) {
    if (!visible_this_frame.contains(old_id)) {
      PatternFTxOp hide;
      hide.view_id = old_id;
      hide.visible = false;
      ops.push_back(std::move(hide));
      views_to_hide.push_back(old_id);
      views_last_sent_size_.erase(old_id);
    }
  }

  registry.StageFrameTransactionOps(std::move(ops),
                                    /*root_opaque=*/sink1_count == 0);
  frame->Submit();
  registry.ClearStagedTransactionOps();
  if (context_vk) {
    impeller::ExternalFrameSyncVK::Clear(context_vk.get());
  }

  if (!views_needing_platform_sync.empty() || !views_to_hide.empty()) {
    struct SyncItem {
      int64_t view_id;
      int32_t x;
      int32_t y;
      int32_t w;
      int32_t h;
      int32_t view_w;
      int32_t view_h;
    };
    std::vector<SyncItem> items;
    items.reserve(views_needing_platform_sync.size());
    for (int64_t id : views_needing_platform_sync) {
      const EmbeddedViewParams& p = view_params_.at(id);
      const DlIRect r = DlIRect::Round(p.finalBoundingRect());
      items.push_back({id, r.GetX(), r.GetY(), r.GetWidth(), r.GetHeight(),
                       ToPhysicalPixels(p.sizePoints().width, dpr),
                       ToPhysicalPixels(p.sizePoints().height, dpr)});
    }
    task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
        [jni_facade = jni_facade_, items = std::move(items),
         views_to_hide = std::move(views_to_hide)]() {
          MutatorsStack empty_stack;
          for (const auto& it : items) {
            jni_facade->onDisplayPlatformView2(it.view_id, it.x, it.y, it.w,
                                               it.h, it.view_w, it.view_h,
                                               empty_stack);
          }
          for (int64_t id : views_to_hide) {
            jni_facade->hidePlatformView2(id);
          }
        }));
  }

  views_visible_last_frame_ = std::move(visible_this_frame);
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
  if (PatternFRegistry::Get().IsEnabled()) {
    PatternFRegistry::Get().ClearStagedTransactionOps();
  }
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
