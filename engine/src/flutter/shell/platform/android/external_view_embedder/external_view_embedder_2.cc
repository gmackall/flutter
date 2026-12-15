// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/external_view_embedder_2.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

#include "display_list/dl_color.h"
#include "flow/view_slicer.h"
#include "flutter/display_list/dl_op_receiver.h"
#include "flutter/display_list/dl_paint.h"
#include "flutter/display_list/dl_text.h"
#include "flutter/display_list/effects/image_filters/dl_blur_image_filter.h"
#include "flutter/display_list/effects/image_filters/dl_color_filter_image_filter.h"
#include "flutter/display_list/effects/image_filters/dl_compose_image_filter.h"
#include "flutter/display_list/geometry/dl_region.h"
#include "flutter/display_list/utils/dl_accumulation_rect.h"
#include "flutter/display_list/utils/dl_matrix_clip_tracker.h"
#include "flutter/fml/build_config.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "fml/make_copyable.h"

#if FML_OS_ANDROID
#include <android/api-level.h>
#endif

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

// SurfaceView#setBlurRegions, which BackdropBlurCarrier.java relies on.
constexpr int kMinApiLevelNativeBackdropBlur = 37;

// Maximum edge mismatch (in physical pixels) when deciding whether a clip's
// rounded corner still coincides with an intersected bounding edge. Allows for
// floating-point rounding and half-pixel integral transform snapping while
// flattening corners clipped by at least one physical pixel.
constexpr float kCornerEdgeTolerance = 0.5f;

// Bounds recursion depth when unwrapping composed color filters around a blur.
constexpr int kMaxComposeUnwrapDepth = 8;

// Pre-split soft cap on the number of disjoint rounded-rect pieces emitted when
// subtracting overlapping platform views above a single backdrop blur. Because
// each piece can split into up to 4 strips, a single occluder may expand
// (kMaxBackdropBlurPieces - 1) pieces to at most
// 4 * (kMaxBackdropBlurPieces - 1) before subsequent occluders stop splitting.
constexpr size_t kMaxBackdropBlurPieces = 64;

bool DeviceHasNativeBackdropBlurApi() {
#if FML_OS_ANDROID
  return android_get_device_api_level() >= kMinApiLevelNativeBackdropBlur;
#else
  return false;
#endif
}

struct RoundedRectState {
  DlRect bounds;
  // Ordered [tlX, tlY, trX, trY, blX, blY, brX, brY] in device pixels,
  // matching android.view.RoundedRectBlurRegion.
  std::array<float, 8> radii = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
};

// Returns true when `m` maps 2D axis-aligned rectangles to axis-aligned
// rectangles without reflection, rotation, shear, or perspective.
bool Is2DAxisAlignedPositiveScale(const DlMatrix& m) {
  return m.IsFinite() && m.m[0] > 0.0f && m.m[5] > 0.0f && m.m[1] == 0.0f &&
         m.m[3] == 0.0f && m.m[4] == 0.0f && m.m[7] == 0.0f && m.m[15] == 1.0f;
}

float SanitizeRadius(float value) {
  return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

// Scales corner radii down proportionally when adjacent radii exceed the
// rectangle's width or height, matching CSS/Skia/Flutter RRect normalization.
// Sums are accumulated in double precision so huge finite radii clamp cleanly
// instead of overflowing float to infinity.
void ClampRadiiToBounds(const DlRect& bounds, std::array<float, 8>& radii) {
  const double width = bounds.GetWidth();
  const double height = bounds.GetHeight();
  if (!std::isfinite(width) || !std::isfinite(height) || !(width > 0.0) ||
      !(height > 0.0)) {
    radii.fill(0.0f);
    return;
  }
  double clamped[8];
  for (size_t i = 0; i < 8; ++i) {
    clamped[i] = SanitizeRadius(radii[i]);
  }
  double scale = 1.0;
  auto limit = [&](double sum, double extent) {
    if (sum > extent && sum > 0.0) {
      scale = std::min(scale, extent / sum);
    }
  };
  limit(clamped[0] + clamped[2], width);   // top-left X + top-right X
  limit(clamped[4] + clamped[6], width);   // bottom-left X + bottom-right X
  limit(clamped[1] + clamped[5], height);  // top-left Y + bottom-left Y
  limit(clamped[3] + clamped[7], height);  // top-right Y + bottom-right Y
  for (size_t i = 0; i < 8; ++i) {
    radii[i] = SanitizeRadius(static_cast<float>(clamped[i] * scale));
  }
}

std::optional<RoundedRectState> IntersectRoundedRects(
    const RoundedRectState& a,
    const RoundedRectState& b) {
  const std::optional<DlRect> inter = a.bounds.Intersection(b.bounds);
  if (!inter.has_value() || inter->IsEmpty() || !inter->IsFinite()) {
    return std::nullopt;
  }
  RoundedRectState out;
  out.bounds = inter.value();

  auto pick_corner = [&](size_t idx, float a_h, float b_h, float i_h, float a_v,
                         float b_v, float i_v) {
    const bool a_owns = std::abs(a_h - i_h) <= kCornerEdgeTolerance &&
                        std::abs(a_v - i_v) <= kCornerEdgeTolerance;
    const bool b_owns = std::abs(b_h - i_h) <= kCornerEdgeTolerance &&
                        std::abs(b_v - i_v) <= kCornerEdgeTolerance;
    if (a_owns && b_owns) {
      out.radii[idx] = std::max(a.radii[idx], b.radii[idx]);
      out.radii[idx + 1] = std::max(a.radii[idx + 1], b.radii[idx + 1]);
    } else if (a_owns) {
      out.radii[idx] = a.radii[idx];
      out.radii[idx + 1] = a.radii[idx + 1];
    } else if (b_owns) {
      out.radii[idx] = b.radii[idx];
      out.radii[idx + 1] = b.radii[idx + 1];
    }
  };

  pick_corner(0, a.bounds.GetLeft(), b.bounds.GetLeft(), out.bounds.GetLeft(),
              a.bounds.GetTop(), b.bounds.GetTop(), out.bounds.GetTop());
  pick_corner(2, a.bounds.GetRight(), b.bounds.GetRight(),
              out.bounds.GetRight(), a.bounds.GetTop(), b.bounds.GetTop(),
              out.bounds.GetTop());
  pick_corner(4, a.bounds.GetLeft(), b.bounds.GetLeft(), out.bounds.GetLeft(),
              a.bounds.GetBottom(), b.bounds.GetBottom(),
              out.bounds.GetBottom());
  pick_corner(6, a.bounds.GetRight(), b.bounds.GetRight(),
              out.bounds.GetRight(), a.bounds.GetBottom(), b.bounds.GetBottom(),
              out.bounds.GetBottom());

  ClampRadiiToBounds(out.bounds, out.radii);
  return out;
}

// Extracts a blur from `filter`, unwrapping composed color filters (such as
// Cupertino's blur + saturation). SurfaceFlinger can only blur, so any
// surrounding color filter is approximated by applying the blur alone.
const DlBlurImageFilter* ExtractBlurFilter(const DlImageFilter* filter,
                                           int depth = 0) {
  if (filter == nullptr || depth > kMaxComposeUnwrapDepth) {
    return nullptr;
  }
  if (const DlBlurImageFilter* blur = filter->asBlur()) {
    return blur;
  }
  if (const DlComposeImageFilter* compose = filter->asCompose()) {
    const auto& inner = compose->inner();
    const auto& outer = compose->outer();
    if (inner && outer) {
      if (outer->asColorFilter()) {
        return ExtractBlurFilter(inner.get(), depth + 1);
      }
      if (inner->asColorFilter()) {
        return ExtractBlurFilter(outer.get(), depth + 1);
      }
    }
  }
  return nullptr;
}

// Subtracts axis-aligned `cut` from `src`, appending up to 4 disjoint strips to
// `out`. Outer corner radii that still coincide with `src` within
// `kCornerEdgeTolerance` are preserved; newly exposed cut edges are flattened.
void SubtractRect(const RoundedRectState& src,
                  const DlRect& cut,
                  std::vector<RoundedRectState>& out) {
  if (!cut.IsFinite() || cut.IsEmpty()) {
    out.push_back(src);
    return;
  }
  const std::optional<DlRect> inter = src.bounds.Intersection(cut);
  if (!inter.has_value() || inter->IsEmpty() || !inter->IsFinite()) {
    out.push_back(src);
    return;
  }
  const DlRect& b = src.bounds;
  const DlRect& c = inter.value();
  auto emit_strip = [&](float l, float t, float r, float bt) {
    if (r > l && bt > t) {
      if (auto piece = IntersectRoundedRects(
              src, RoundedRectState{DlRect::MakeLTRB(l, t, r, bt)})) {
        out.push_back(*piece);
      }
    }
  };
  emit_strip(b.GetLeft(), b.GetTop(), b.GetRight(), c.GetTop());
  emit_strip(b.GetLeft(), c.GetBottom(), b.GetRight(), b.GetBottom());
  emit_strip(b.GetLeft(), c.GetTop(), c.GetLeft(), c.GetBottom());
  emit_strip(c.GetRight(), c.GetTop(), b.GetRight(), c.GetBottom());
}

bool HasEffectiveSaveLayerAttributes(const DlPaint& paint,
                                     const SaveLayerOptions& options) {
  if (!options.renders_with_attributes()) {
    return false;
  }
  return !paint.getColor().isOpaque() ||
         paint.getBlendMode() != DlBlendMode::kSrcOver ||
         paint.getColorFilterPtr() != nullptr ||
         paint.getImageFilterPtr() != nullptr ||
         paint.getMaskFilterPtr() != nullptr || paint.isInvertColors();
}

// Replays a recorded slice DisplayList into `target` while optimizing and
// adjusting backdrop-filter saveLayers for frames with native HCPP blurs:
//
// 1. In both background and overlay passes, skips any backdrop saveLayer
//    subtree wholly covered by `clipped_out_rects` (difference-clipped overlay
//    regions on the background canvas, or later platform views on the overlay
//    canvas). Without this, Impeller still runs offscreen blur passes inside
//    interior difference clips (double/triple blur).
// 2. In the overlay pass (when `overlay_drawn_region` and `native_blur_rects`
//    are provided), for each backdrop blur handled natively whose filter does
//    not modify transparent black:
//    - If no prior overlay draw intersects its expanded device input bounds,
//      strips the redundant backdrop filter (and drops the offscreen saveLayer
//      to a plain save when it has no effective attributes and content uses
//      simple blend modes).
//    - If a prior overlay draw does intersect its input bounds, keeps the
//      Impeller blur and switches an opaque, top-level kSrcOver restore to
//      kSrc so the sharp pre-blur overlay pixels are replaced rather than
//      showing through under the translucent blurred result.
class BackdropSliceRewriter final : public DlOpReceiver {
 public:
  using DlOpReceiver::save;
  using DlOpReceiver::saveLayer;

  BackdropSliceRewriter(DlCanvas* target,
                        const DlRect& initial_cull_rect,
                        const std::vector<DlRect>* clipped_out_rects,
                        const std::vector<DlRect>* native_blur_rects,
                        DlRegion* overlay_drawn_region)
      : target_(target),
        base_matrix_(target->GetMatrix()),
        clipped_out_rects_(clipped_out_rects),
        native_blur_rects_(native_blur_rects),
        overlay_drawn_region_(overlay_drawn_region) {
    FML_DCHECK(base_matrix_.IsIdentity());
    stack_.emplace_back(initial_cull_rect, base_matrix_);
    saved_translucent_.push_back(false);
  }

  // Attributes are global across a DisplayList (not scoped to save/restore), so
  // always keep `paint_` updated even while skipping a culled subtree.
  void setAntiAlias(bool aa) override { paint_.setAntiAlias(aa); }
  void setDrawStyle(DlDrawStyle style) override { paint_.setDrawStyle(style); }
  void setColor(DlColor color) override { paint_.setColor(color); }
  void setStrokeWidth(float width) override { paint_.setStrokeWidth(width); }
  void setStrokeMiter(float limit) override { paint_.setStrokeMiter(limit); }
  void setStrokeCap(DlStrokeCap cap) override { paint_.setStrokeCap(cap); }
  void setStrokeJoin(DlStrokeJoin join) override { paint_.setStrokeJoin(join); }
  void setColorSource(const DlColorSource* source) override {
    paint_.setColorSource(source);
  }
  void setColorFilter(const DlColorFilter* filter) override {
    paint_.setColorFilter(filter);
  }
  void setInvertColors(bool invert) override { paint_.setInvertColors(invert); }
  void setBlendMode(DlBlendMode mode) override { paint_.setBlendMode(mode); }
  void setMaskFilter(const DlMaskFilter* filter) override {
    paint_.setMaskFilter(filter);
  }
  void setImageFilter(const DlImageFilter* filter) override {
    paint_.setImageFilter(filter);
  }

  void save() override {
    if (skip_depth_ > 0) {
      ++skip_depth_;
      return;
    }
    stack_.push_back(stack_.back());
    saved_translucent_.push_back(false);
    target_->Save();
  }

  void saveLayer(const DlRect& bounds,
                 const SaveLayerOptions options,
                 const DlImageFilter* backdrop,
                 std::optional<int64_t> backdrop_id) override {
    HandleSaveLayer(bounds, options, DlBlendMode::kLastMode, backdrop,
                    backdrop_id);
  }

  void saveLayer(const DlRect& bounds,
                 const SaveLayerOptions& options,
                 uint32_t /*total_content_depth*/,
                 DlBlendMode max_content_blend_mode,
                 const DlImageFilter* backdrop,
                 std::optional<int64_t> backdrop_id) override {
    HandleSaveLayer(bounds, options, max_content_blend_mode, backdrop,
                    backdrop_id);
  }

  void restore() override {
    if (skip_depth_ > 0) {
      --skip_depth_;
      return;
    }
    if (stack_.size() > 1) {
      stack_.pop_back();
      if (saved_translucent_.back()) {
        --translucent_depth_;
      }
      saved_translucent_.pop_back();
    }
    target_->Restore();
  }

  void translate(DlScalar tx, DlScalar ty) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().translate(tx, ty);
    target_->Translate(tx, ty);
  }

  void scale(DlScalar sx, DlScalar sy) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().scale(sx, sy);
    target_->Scale(sx, sy);
  }

  void rotate(DlScalar degrees) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().rotate(DlDegrees(degrees));
    target_->Rotate(degrees);
  }

  void skew(DlScalar sx, DlScalar sy) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().skew(sx, sy);
    target_->Skew(sx, sy);
  }

  void transform2DAffine(DlScalar mxx,
                         DlScalar mxy,
                         DlScalar mxt,
                         DlScalar myx,
                         DlScalar myy,
                         DlScalar myt) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().transform2DAffine(mxx, mxy, mxt, myx, myy, myt);
    target_->Transform2DAffine(mxx, mxy, mxt, myx, myy, myt);
  }

  void transformFullPerspective(DlScalar mxx,
                                DlScalar mxy,
                                DlScalar mxz,
                                DlScalar mxt,
                                DlScalar myx,
                                DlScalar myy,
                                DlScalar myz,
                                DlScalar myt,
                                DlScalar mzx,
                                DlScalar mzy,
                                DlScalar mzz,
                                DlScalar mzt,
                                DlScalar mwx,
                                DlScalar mwy,
                                DlScalar mwz,
                                DlScalar mwt) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().transformFullPerspective(mxx, mxy, mxz, mxt, myx, myy, myz,
                                           myt, mzx, mzy, mzz, mzt, mwx, mwy,
                                           mwz, mwt);
    target_->TransformFullPerspective(mxx, mxy, mxz, mxt, myx, myy, myz, myt,
                                      mzx, mzy, mzz, mzt, mwx, mwy, mwz, mwt);
  }

  void transformReset() override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().setTransform(base_matrix_);
    target_->SetTransform(base_matrix_);
  }

  void clipRect(const DlRect& rect, DlClipOp clip_op, bool is_aa) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().clipRect(rect, clip_op, is_aa);
    target_->ClipRect(rect, clip_op, is_aa);
  }

  void clipOval(const DlRect& bounds, DlClipOp clip_op, bool is_aa) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().clipOval(bounds, clip_op, is_aa);
    target_->ClipOval(bounds, clip_op, is_aa);
  }

  void clipRoundRect(const DlRoundRect& rrect,
                     DlClipOp clip_op,
                     bool is_aa) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().clipRRect(rrect, clip_op, is_aa);
    target_->ClipRoundRect(rrect, clip_op, is_aa);
  }

  void clipRoundSuperellipse(const DlRoundSuperellipse& rse,
                             DlClipOp clip_op,
                             bool is_aa) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().clipRSuperellipse(rse, clip_op, is_aa);
    target_->ClipRoundSuperellipse(rse, clip_op, is_aa);
  }

  void clipPath(const DlPath& path, DlClipOp clip_op, bool is_aa) override {
    if (skip_depth_ > 0) {
      return;
    }
    stack_.back().clipPath(path, clip_op, is_aa);
    target_->ClipPath(path, clip_op, is_aa);
  }

  void drawColor(DlColor color, DlBlendMode mode) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawColor(color, mode);
    if (overlay_drawn_region_ != nullptr && mode != DlBlendMode::kDst &&
        !(color.isTransparent() && mode == DlBlendMode::kSrcOver)) {
      RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
    }
  }

  void drawPaint() override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawPaint(paint_);
    if (overlay_drawn_region_ != nullptr && !IsNoOpPaint()) {
      RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
    }
  }

  void drawLine(const DlPoint& p0, const DlPoint& p1) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawLine(p0, p1, paint_);
    RecordDrawnLocalBounds(
        DlRect::MakeLTRB(std::min(p0.x, p1.x), std::min(p0.y, p1.y),
                         std::max(p0.x, p1.x), std::max(p0.y, p1.y)),
        /*uses_paint=*/true, /*force_stroke_pad=*/true);
  }

  void drawDashedLine(const DlPoint& p0,
                      const DlPoint& p1,
                      DlScalar on_length,
                      DlScalar off_length) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawDashedLine(p0, p1, on_length, off_length, paint_);
    RecordDrawnLocalBounds(
        DlRect::MakeLTRB(std::min(p0.x, p1.x), std::min(p0.y, p1.y),
                         std::max(p0.x, p1.x), std::max(p0.y, p1.y)),
        /*uses_paint=*/true, /*force_stroke_pad=*/true);
  }

  void drawRect(const DlRect& rect) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawRect(rect, paint_);
    RecordDrawnLocalBounds(rect.GetPositive(), /*uses_paint=*/true);
  }

  void drawOval(const DlRect& bounds) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawOval(bounds, paint_);
    RecordDrawnLocalBounds(bounds.GetPositive(), /*uses_paint=*/true);
  }

  void drawCircle(const DlPoint& center, DlScalar radius) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawCircle(center, radius, paint_);
    const float r = std::abs(radius);
    RecordDrawnLocalBounds(DlRect::MakeLTRB(center.x - r, center.y - r,
                                            center.x + r, center.y + r),
                           /*uses_paint=*/true);
  }

  void drawRoundRect(const DlRoundRect& rrect) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawRoundRect(rrect, paint_);
    RecordDrawnLocalBounds(rrect.GetBounds(), /*uses_paint=*/true);
  }

  void drawDiffRoundRect(const DlRoundRect& outer,
                         const DlRoundRect& inner) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawDiffRoundRect(outer, inner, paint_);
    RecordDrawnLocalBounds(outer.GetBounds(), /*uses_paint=*/true);
  }

  void drawRoundSuperellipse(const DlRoundSuperellipse& rse) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawRoundSuperellipse(rse, paint_);
    RecordDrawnLocalBounds(rse.GetBounds(), /*uses_paint=*/true);
  }

  void drawPath(const DlPath& path) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawPath(path, paint_);
    RecordDrawnLocalBounds(path.GetBounds(), /*uses_paint=*/true);
  }

  void drawArc(const DlRect& oval_bounds,
               DlScalar start_degrees,
               DlScalar sweep_degrees,
               bool use_center) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawArc(oval_bounds, start_degrees, sweep_degrees, use_center,
                     paint_);
    RecordDrawnLocalBounds(oval_bounds.GetPositive(), /*uses_paint=*/true);
  }

  void drawPoints(DlPointMode mode,
                  uint32_t count,
                  const DlPoint points[]) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawPoints(mode, count, points, paint_);
    if (overlay_drawn_region_ == nullptr || count == 0 || points == nullptr) {
      return;
    }
    float min_x = points[0].x;
    float min_y = points[0].y;
    float max_x = points[0].x;
    float max_y = points[0].y;
    for (uint32_t i = 1; i < count; ++i) {
      min_x = std::min(min_x, points[i].x);
      min_y = std::min(min_y, points[i].y);
      max_x = std::max(max_x, points[i].x);
      max_y = std::max(max_y, points[i].y);
    }
    RecordDrawnLocalBounds(DlRect::MakeLTRB(min_x, min_y, max_x, max_y),
                           /*uses_paint=*/true, /*force_stroke_pad=*/true);
  }

  void drawVertices(const std::shared_ptr<DlVertices>& vertices,
                    DlBlendMode mode) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawVertices(vertices, mode, paint_);
    if (vertices) {
      RecordDrawnLocalBounds(vertices->GetBounds(), /*uses_paint=*/true);
    }
  }

  void drawImage(const sk_sp<DlImage> image,
                 const DlPoint& point,
                 DlImageSampling sampling,
                 bool render_with_attributes) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawImage(image, point, sampling,
                       render_with_attributes ? &paint_ : nullptr);
    if (image) {
      RecordDrawnLocalBounds(
          DlRect::MakeXYWH(point.x, point.y, image->width(), image->height()),
          render_with_attributes);
    }
  }

  void drawImageRect(const sk_sp<DlImage> image,
                     const DlRect& src,
                     const DlRect& dst,
                     DlImageSampling sampling,
                     bool render_with_attributes,
                     DlSrcRectConstraint constraint) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawImageRect(image, src, dst, sampling,
                           render_with_attributes ? &paint_ : nullptr,
                           constraint);
    RecordDrawnLocalBounds(dst, render_with_attributes);
  }

  void drawImageNine(const sk_sp<DlImage> image,
                     const DlIRect& center,
                     const DlRect& dst,
                     DlFilterMode filter,
                     bool render_with_attributes) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawImageNine(image, center, dst, filter,
                           render_with_attributes ? &paint_ : nullptr);
    RecordDrawnLocalBounds(dst, render_with_attributes);
  }

  void drawAtlas(const sk_sp<DlImage> atlas,
                 const DlRSTransform xform[],
                 const DlRect tex[],
                 const DlColor colors[],
                 int count,
                 DlBlendMode mode,
                 DlImageSampling sampling,
                 const DlRect* cull_rect,
                 bool render_with_attributes) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawAtlas(atlas, xform, tex, colors, count, mode, sampling,
                       cull_rect, render_with_attributes ? &paint_ : nullptr);
    if (overlay_drawn_region_ == nullptr || count <= 0) {
      return;
    }
    if (xform == nullptr || tex == nullptr) {
      RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
      return;
    }
    // `cull_rect` is only a coverage hint and does not clip sprites, so
    // accumulate the actual transformed texture quads.
    DlQuad quad;
    AccumulationRect accumulator;
    for (int i = 0; i < count; ++i) {
      const DlRect& src = tex[i];
      xform[i].GetQuad(src.GetWidth(), src.GetHeight(), quad);
      for (int j = 0; j < 4; ++j) {
        accumulator.accumulate(quad[j]);
      }
    }
    if (!accumulator.is_empty()) {
      RecordDrawnLocalBounds(accumulator.GetBounds(), render_with_attributes);
    }
  }

  void drawDisplayList(const sk_sp<DisplayList> display_list,
                       DlScalar opacity) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawDisplayList(display_list, opacity);
    if (overlay_drawn_region_ == nullptr || !display_list ||
        !(opacity > 0.0f) ||
        (!display_list->modifies_transparent_black() &&
         !display_list->root_has_backdrop_filter())) {
      return;
    }
    if (display_list->root_is_unbounded()) {
      RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
      return;
    }
    if (display_list->has_rtree()) {
      const std::vector<DlIRect> rects =
          display_list->rtree()->region().getRects();
      if (rects.size() <= 64) {
        for (const DlIRect& r : rects) {
          RecordDrawnLocalBounds(DlRect::Make(r), /*uses_paint=*/false);
        }
        return;
      }
    }
    RecordDrawnLocalBounds(display_list->GetBounds(), /*uses_paint=*/false);
  }

  void drawText(const std::shared_ptr<DlText>& text,
                DlScalar x,
                DlScalar y) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawText(text, x, y, paint_);
    if (text) {
      RecordDrawnLocalBounds(text->GetBounds().Shift(x, y),
                             /*uses_paint=*/true);
    }
  }

  void drawShadow(const DlPath& path,
                  const DlColor color,
                  const DlScalar elevation,
                  bool transparent_occluder,
                  DlScalar dpr) override {
    if (skip_depth_ > 0) {
      return;
    }
    target_->DrawShadow(path, color, elevation, transparent_occluder, dpr);
    if (overlay_drawn_region_ != nullptr && color.getAlphaF() > 0.0f) {
      RecordDrawnLocalBounds(DlCanvas::ComputeShadowBounds(
                                 path, elevation, dpr, stack_.back().matrix()),
                             /*uses_paint=*/false);
    }
  }

 private:
  void HandleSaveLayer(const DlRect& bounds,
                       const SaveLayerOptions& options,
                       DlBlendMode max_content_blend_mode,
                       const DlImageFilter* backdrop,
                       std::optional<int64_t> backdrop_id) {
    if (skip_depth_ > 0) {
      ++skip_depth_;
      return;
    }
    const bool has_attrs = options.renders_with_attributes();
    const bool has_image_or_mask_filter =
        has_attrs && (paint_.getImageFilterPtr() != nullptr ||
                      paint_.getMaskFilterPtr() != nullptr);
    const DlRect layer_dev_rect = ComputeLayerDeviceRect(
        bounds, options, /*has_backdrop=*/backdrop != nullptr);

    if (backdrop != nullptr && !has_image_or_mask_filter &&
        IsWhollyClippedOut(layer_dev_rect)) {
      skip_depth_ = 1;
      return;
    }

    const std::optional<DlRect> opt_bounds = options.bounds_from_caller()
                                                 ? std::optional<DlRect>(bounds)
                                                 : std::nullopt;
    const bool has_effective_attrs =
        HasEffectiveSaveLayerAttributes(paint_, options);

    bool emit_as_save = false;
    bool use_src_blend = false;
    const DlImageFilter* emitted_backdrop = backdrop;
    std::optional<int64_t> emitted_backdrop_id = backdrop_id;
    std::optional<bool> backdrop_intersects_prior;

    if (backdrop != nullptr && overlay_drawn_region_ != nullptr &&
        IsCoveredByNativeBlur(layer_dev_rect)) {
      const DlBlurImageFilter* blur = ExtractBlurFilter(backdrop);
      if (blur != nullptr && !backdrop->modifies_transparent_black() &&
          std::isfinite(blur->sigma_x()) && std::isfinite(blur->sigma_y()) &&
          (blur->sigma_x() > 0.0f || blur->sigma_y() > 0.0f)) {
        backdrop_intersects_prior =
            IntersectsPriorOverlay(backdrop, layer_dev_rect);
        if (!*backdrop_intersects_prior) {
          emitted_backdrop = nullptr;
          emitted_backdrop_id = std::nullopt;
          if (!has_effective_attrs &&
              max_content_blend_mode <= DlBlendMode::kSrcOver &&
              !options.contains_backdrop_filter()) {
            emit_as_save = true;
          }
        } else if (!has_effective_attrs && translucent_depth_ == 0 &&
                   !backdrop_id.has_value()) {
          // Grouped backdrops share the first member's cached pre-group
          // snapshot, so rewriting a later member to kSrc could erase draws
          // painted between group members.
          use_src_blend = true;
        }
      }
    }

    if (overlay_drawn_region_ != nullptr) {
      const bool layer_modifies_transparent =
          has_attrs &&
          ((paint_.getColorFilterPtr() != nullptr &&
            paint_.getColorFilterPtr()->modifies_transparent_black()) ||
           (paint_.getImageFilterPtr() != nullptr &&
            paint_.getImageFilterPtr()->modifies_transparent_black()));
      bool backdrop_produces_pixels = false;
      if (emitted_backdrop != nullptr) {
        if (emitted_backdrop->modifies_transparent_black()) {
          backdrop_produces_pixels = true;
        } else {
          if (!backdrop_intersects_prior.has_value()) {
            backdrop_intersects_prior =
                IntersectsPriorOverlay(emitted_backdrop, layer_dev_rect);
          }
          backdrop_produces_pixels = *backdrop_intersects_prior;
        }
      }
      if (layer_modifies_transparent || has_image_or_mask_filter ||
          backdrop_produces_pixels) {
        RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
      }
    }

    DisplayListMatrixClipState next_state = stack_.back();
    if (options.bounds_from_caller() && bounds.IsFinite() &&
        !has_image_or_mask_filter) {
      next_state.clipRect(bounds, DlClipOp::kIntersect, /*is_aa=*/false);
    }
    stack_.push_back(next_state);
    saved_translucent_.push_back(has_effective_attrs);
    if (has_effective_attrs) {
      ++translucent_depth_;
    }

    if (emit_as_save) {
      target_->Save();
      if (options.bounds_from_caller() && bounds.IsFinite() &&
          !stack_[stack_.size() - 2].rect_covers_cull(bounds)) {
        target_->ClipRect(bounds, DlClipOp::kIntersect, /*is_aa=*/false);
      }
    } else if (use_src_blend) {
      DlPaint src_paint = has_attrs ? paint_ : DlPaint();
      src_paint.setBlendMode(DlBlendMode::kSrc);
      target_->SaveLayer(opt_bounds, &src_paint, emitted_backdrop,
                         emitted_backdrop_id);
    } else {
      target_->SaveLayer(opt_bounds, has_attrs ? &paint_ : nullptr,
                         emitted_backdrop, emitted_backdrop_id);
    }
  }

  DlRect ComputeLayerDeviceRect(const DlRect& bounds,
                                const SaveLayerOptions& options,
                                bool has_backdrop) const {
    const DlRect cull = stack_.back().GetDeviceCullCoverage();
    // Impeller's Canvas::SaveLayer ignores caller bounds and floods the active
    // clip coverage whenever a backdrop filter is attached.
    if (!has_backdrop && options.bounds_from_caller() && bounds.IsFinite()) {
      DlRect mapped;
      if (stack_.back().mapAndClipRect(bounds, &mapped)) {
        return mapped;
      }
      return DlRect();
    }
    return cull;
  }

  bool IsWhollyClippedOut(const DlRect& rect) const {
    if (clipped_out_rects_ == nullptr || clipped_out_rects_->empty() ||
        rect.IsEmpty() || !rect.IsFinite()) {
      return false;
    }
    for (const DlRect& cut : *clipped_out_rects_) {
      if (cut.Contains(rect)) {
        return true;
      }
    }
    if (clipped_out_rects_->size() < 2) {
      return false;
    }
    if (!clipped_out_region_built_) {
      for (const DlRect& cut : *clipped_out_rects_) {
        const DlIRect inner = DlIRect::RoundIn(cut);
        if (!inner.IsEmpty()) {
          clipped_out_region_ =
              DlRegion::MakeUnion(clipped_out_region_, DlRegion(inner));
        }
      }
      clipped_out_region_built_ = true;
    }
    const DlIRect outer = DlIRect::RoundOut(rect);
    if (outer.IsEmpty()) {
      return false;
    }
    const DlRegion inter =
        DlRegion::MakeIntersection(DlRegion(outer), clipped_out_region_);
    return !inter.isEmpty() && inter.isSimple() && inter.bounds() == outer;
  }

  bool IsCoveredByNativeBlur(const DlRect& rect) const {
    if (native_blur_rects_ == nullptr || native_blur_rects_->empty() ||
        rect.IsEmpty() || !rect.IsFinite()) {
      return false;
    }
    for (const DlRect& native_rect : *native_blur_rects_) {
      // DisplayListMatrixClipState rounds AA clips outward to integer pixels,
      // so compare against the rounded-out native rect plus corner tolerance.
      if (DlRect::RoundOut(native_rect)
              .Expand(kCornerEdgeTolerance, kCornerEdgeTolerance,
                      kCornerEdgeTolerance, kCornerEdgeTolerance)
              .Contains(rect)) {
        return true;
      }
    }
    return false;
  }

  bool IntersectsPriorOverlay(const DlImageFilter* backdrop,
                              const DlRect& layer_dev_rect) const {
    if (overlay_drawn_region_->isEmpty() || layer_dev_rect.IsEmpty()) {
      return false;
    }
    const DlIRect output_bounds = DlIRect::RoundOut(layer_dev_rect);
    DlIRect input_bounds;
    if (backdrop->get_input_device_bounds(output_bounds, stack_.back().matrix(),
                                          input_bounds) == nullptr) {
      return true;
    }
    return overlay_drawn_region_->intersects(input_bounds);
  }

  bool IsNoOpPaint() const {
    if (paint_.getBlendMode() == DlBlendMode::kDst) {
      return true;
    }
    return paint_.getColor().isTransparent() &&
           paint_.getBlendMode() == DlBlendMode::kSrcOver &&
           paint_.getColorFilterPtr() == nullptr &&
           paint_.getImageFilterPtr() == nullptr &&
           paint_.getMaskFilterPtr() == nullptr && !paint_.isInvertColors();
  }

  void RecordDrawnLocalBounds(const DlRect& local_bounds,
                              bool uses_paint,
                              bool force_stroke_pad = false) {
    if (overlay_drawn_region_ == nullptr || !local_bounds.IsFinite()) {
      return;
    }
    DlRect expanded = local_bounds;
    if (uses_paint) {
      if (IsNoOpPaint()) {
        return;
      }
      if (paint_.getImageFilterPtr() != nullptr ||
          paint_.getMaskFilterPtr() != nullptr) {
        RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
        return;
      }
      if (force_stroke_pad || paint_.getDrawStyle() != DlDrawStyle::kFill) {
        float multiplier = 1.0f;
        if (paint_.getStrokeJoin() == DlStrokeJoin::kMiter) {
          multiplier = std::max(multiplier, paint_.getStrokeMiter());
        }
        if (paint_.getStrokeCap() == DlStrokeCap::kSquare) {
          multiplier = std::max(multiplier, SK_ScalarSqrt2);
        }
        const float pad =
            std::max(0.5f, paint_.getStrokeWidth() * 0.5f * multiplier);
        if (!std::isfinite(pad)) {
          RecordDrawnDeviceRect(stack_.back().GetDeviceCullCoverage());
          return;
        }
        expanded = expanded.Expand(pad, pad, pad, pad);
      }
    }
    DlRect dev;
    if (stack_.back().mapAndClipRect(expanded, &dev)) {
      RecordDrawnDeviceRect(dev);
    }
  }

  void RecordDrawnDeviceRect(const DlRect& dev_rect) {
    if (overlay_drawn_region_ == nullptr || dev_rect.IsEmpty() ||
        !dev_rect.IsFinite()) {
      return;
    }
    const DlIRect irect = DlIRect::RoundOut(dev_rect);
    if (!irect.IsEmpty()) {
      *overlay_drawn_region_ =
          DlRegion::MakeUnion(*overlay_drawn_region_, DlRegion(irect));
    }
  }

  DlCanvas* target_;
  DlMatrix base_matrix_;
  DlPaint paint_;
  std::vector<DisplayListMatrixClipState> stack_;
  std::vector<bool> saved_translucent_;
  int translucent_depth_ = 0;
  int skip_depth_ = 0;
  const std::vector<DlRect>* clipped_out_rects_;
  mutable bool clipped_out_region_built_ = false;
  mutable DlRegion clipped_out_region_;
  const std::vector<DlRect>* native_blur_rects_;
  DlRegion* overlay_drawn_region_;
};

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
      task_runners_(task_runners),
      has_native_blur_api_(DeviceHasNativeBackdropBlurApi()),
      native_backdrop_blur_supported_(
          std::make_shared<std::atomic<bool>>(has_native_blur_api_)) {}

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
  if (!pending_backdrop_blurs_.empty()) {
    backdrop_blurs_dirty_ = true;
  }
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

  if (!FrameHasPlatformLayers()) {
    frame->Submit();
    jni_facade_->sealFrameTransactions();
    const bool should_clear_blurs = had_backdrop_blurs_last_frame_;
    had_backdrop_blurs_last_frame_ = false;
    if (should_clear_blurs) {
      maybe_posted_blur_task_ = true;
    }
    // This task must not use `this`: the embedder may be destroyed before the
    // platform thread gets to run it.
    task_runners_.GetPlatformTaskRunner()->PostTask(fml::MakeCopyable(
        [jni_facade = jni_facade_, overlay_layer_state = overlay_layer_state_,
         native_blur_supported = native_backdrop_blur_supported_,
         should_clear_blurs,
         views_visible_last_frame = views_visible_last_frame_]() {
          HideOverlayLayerIfNeeded(jni_facade.get(), overlay_layer_state.get());
          for (int64_t view_id : views_visible_last_frame) {
            jni_facade->hidePlatformView2(view_id);
          }
          if (should_clear_blurs &&
              *overlay_layer_state != OverlayLayerState::kDestroyed) {
            // No blur was skipped on this frame, so pass expected_supported =
            // true to avoid scheduling a redundant redraw if blur is disabled.
            native_blur_supported->store(
                jni_facade->onBackdropBlurs2({}, /*expected_supported=*/true));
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

  const DlRect frame_rect = DlRect::MakeSize(frame_size_);
  SliceBackgroundRenderCallback bg_render_cb;
  if (!pending_backdrop_blurs_.empty()) {
    bg_render_cb = [frame_rect](int64_t /*view_id*/, EmbedderViewSlice* slice,
                                DlCanvas* background_canvas,
                                const std::vector<DlRect>& clipped_out_rects) {
      // AndroidExternalViewEmbedder2 only constructs
      // DisplayListEmbedderViewSlice entries.
      auto* dl_slice = static_cast<DisplayListEmbedderViewSlice*>(slice);
      DlAutoCanvasRestore restore(background_canvas, /*do_save=*/true);
      BackdropSliceRewriter rewriter(background_canvas, frame_rect,
                                     &clipped_out_rects,
                                     /*native_blur_rects=*/nullptr,
                                     /*overlay_drawn_region=*/nullptr);
      dl_slice->dispatch(rewriter);
    };
  }

  std::unordered_map<int64_t, DlRect> overlay_layers =
      SliceViews(frame->Canvas(),          //
                 composition_order_,       //
                 slices_,                  //
                 view_rects,               //
                 backdrop_overlay_rects_,  //
                 bg_render_cb              //
      );

  surface_pool_->ResetLayers();

  const bool has_pending_blurs = !pending_backdrop_blurs_.empty();
  std::vector<std::vector<DlRect>> native_blurs_by_slice;
  if (has_pending_blurs) {
    native_blurs_by_slice.resize(composition_order_.size());
    for (const PendingBackdropBlur& blur : pending_backdrop_blurs_) {
      if (blur.after_view_index < native_blurs_by_slice.size()) {
        native_blurs_by_slice[blur.after_view_index].push_back(blur.bounds);
      }
    }
  }
  DlRegion overlay_drawn_region;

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
    std::vector<DlRect> later_pv_rects;
    for (size_t j = i + 1; j < composition_order_.size(); j++) {
      DlRect view_rect = view_rects.at(composition_order_[j]);
      overlay_canvas->ClipRect(view_rect, DlClipOp::kDifference);
      if (has_pending_blurs && !native_blurs_by_slice[i].empty()) {
        later_pv_rects.push_back(view_rect);
      }
    }

    if (has_pending_blurs && !native_blurs_by_slice[i].empty()) {
      auto* dl_slice =
          static_cast<DisplayListEmbedderViewSlice*>(slices_[view_id].get());
      const DlRect slice_cull =
          overlay->second.Intersection(frame_rect).value_or(DlRect());
      BackdropSliceRewriter rewriter(overlay_canvas, slice_cull,
                                     &later_pv_rects, &native_blurs_by_slice[i],
                                     &overlay_drawn_region);
      dl_slice->dispatch(rewriter);
    } else {
      slices_[view_id]->render_into(overlay_canvas);
      if (has_pending_blurs) {
        const DlRegion drawn = slices_[view_id]->region(overlay->second);
        if (!drawn.isEmpty()) {
          overlay_drawn_region =
              DlRegion::MakeUnion(overlay_drawn_region, drawn);
        }
      }
    }
    overlay_canvas->RestoreToCount(restore_count);
  }
  if (has_pending_blurs && overlay_frame != nullptr) {
    ResolveBackdropBlurs(&view_rects);
  } else {
    // Either no native blurs were recorded or overlay acquisition failed; do
    // not emit native blurs without an overlay parented above them, or
    // Flutter's overlay content would be missing.
    backdrop_blurs_.clear();
  }
  pending_backdrop_blurs_.clear();
  backdrop_blurs_dirty_ = false;

  const bool has_blurs = !backdrop_blurs_.empty();
  const bool should_notify_blurs =
      has_blurs || had_backdrop_blurs_last_frame_ ||
      (has_native_blur_api_ && !native_backdrop_blur_supported_->load() &&
       saw_backdrop_blur_over_pv_);
  // False only when a visible blur was skipped because native blur was believed
  // disabled (so the platform knows to reschedule if it is now on).
  const bool expected_blur_supported = !saw_backdrop_blur_over_pv_;
  had_backdrop_blurs_last_frame_ = has_blurs;
  if (should_notify_blurs) {
    maybe_posted_blur_task_ = true;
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
       native_blur_supported = native_backdrop_blur_supported_,
       backdrop_blurs = std::move(backdrop_blurs_), should_notify_blurs,
       expected_blur_supported,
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

        // Update native backdrop blurs in the same frame task as the platform
        // views and overlay visibility, before swapTransaction()/onEndFrame2().
        if (should_notify_blurs &&
            *overlay_layer_state != OverlayLayerState::kDestroyed) {
          native_blur_supported->store(jni_facade->onBackdropBlurs2(
              backdrop_blurs, expected_blur_supported));
        }

        jni_facade->swapTransaction();
        jni_facade->onEndFrame2();
      }));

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
  pending_backdrop_blurs_.clear();
  backdrop_blurs_.clear();
  backdrop_blurs_dirty_ = false;
  backdrop_overlay_rects_.clear();
  saw_backdrop_blur_over_pv_ = false;
}

// |ExternalViewEmbedder|
bool AndroidExternalViewEmbedder2::ShouldReceiveBackdropFilterMutators() const {
  return has_native_blur_api_ && !composition_order_.empty();
}

void AndroidExternalViewEmbedder2::MaybeLogUnsupportedApi(
    const std::shared_ptr<DlImageFilter>& filter,
    const DlRect& filter_rect) {
  if (logged_api_unsupported_ || !filter || composition_order_.empty() ||
      !filter_rect.IsFinite()) {
    return;
  }
  const std::optional<DlRect> rect =
      filter_rect.Intersection(DlRect::MakeSize(frame_size_));
  if (!rect.has_value() || rect->IsEmpty()) {
    return;
  }
  bool covers_platform_view = false;
  for (int64_t view_id : composition_order_) {
    if (GetViewRect(view_id, view_params_).IntersectsWithRect(rect.value())) {
      covers_platform_view = true;
      break;
    }
  }
  if (!covers_platform_view || ExtractBlurFilter(filter.get()) == nullptr) {
    return;
  }
  FML_LOG(WARNING)
      << "A BackdropFilter blur covers a platform view, but native blur "
         "requires Android API "
      << kMinApiLevelNativeBackdropBlur
      << ". The platform view will not be blurred. Use a texture-based "
         "platform view mode if this effect is required.";
  logged_api_unsupported_ = true;
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PushFilterToVisitedPlatformViews(
    const std::shared_ptr<DlImageFilter>& filter,
    const DlRect& filter_rect) {
  if (!has_native_blur_api_) {
    MaybeLogUnsupportedApi(filter, filter_rect);
    return;
  }
  MutatorsStack mutators;
  const float dpr = static_cast<float>(device_pixel_ratio_);
  if (std::isfinite(dpr) && dpr > 0.0f) {
    mutators.PushTransform(DlMatrix::MakeScale({dpr, dpr, 1.0f}));
  }
  PushBackdropFilterToVisitedPlatformViews(filter, filter_rect, mutators);
}

// |ExternalViewEmbedder|
void AndroidExternalViewEmbedder2::PushBackdropFilterToVisitedPlatformViews(
    const std::shared_ptr<DlImageFilter>& filter,
    const DlRect& filter_rect,
    const MutatorsStack& mutators_stack) {
  if (!has_native_blur_api_) {
    MaybeLogUnsupportedApi(filter, filter_rect);
    return;
  }
  if (!filter || composition_order_.empty() || !filter_rect.IsFinite()) {
    return;
  }

  const DlRect frame_rect = DlRect::MakeSize(frame_size_);
  const std::optional<DlRect> clipped_filter_rect =
      filter_rect.Intersection(frame_rect);
  if (!clipped_filter_rect.has_value() || clipped_filter_rect->IsEmpty()) {
    return;
  }

  // Walk the enclosing mutator stack (outermost to innermost) so transforms,
  // opacity, and rounded clips are scoped strictly to this backdrop filter.
  DlMatrix ctm;
  float opacity = 1.0f;
  RoundedRectState clip_state;
  clip_state.bounds = frame_rect;

  for (auto it = mutators_stack.Begin(); it != mutators_stack.End(); ++it) {
    const Mutator& mutator = **it;
    switch (mutator.GetType()) {
      case MutatorType::kTransform:
        ctm = ctm * mutator.GetMatrix();
        if (!ctm.IsFinite()) {
          return;
        }
        break;
      case MutatorType::kOpacity:
        opacity *= mutator.GetAlphaFloat();
        if (!(opacity > 0.0f)) {
          return;
        }
        break;
      case MutatorType::kClipRect: {
        const DlRect dev_bounds = mutator.GetRect().TransformAndClipBounds(ctm);
        if (!dev_bounds.IsFinite()) {
          return;
        }
        auto next =
            IntersectRoundedRects(clip_state, RoundedRectState{dev_bounds});
        if (!next.has_value()) {
          return;
        }
        clip_state = next.value();
        break;
      }
      case MutatorType::kClipRRect:
      case MutatorType::kClipRSE: {
        const DlRoundRect rrect = mutator.GetType() == MutatorType::kClipRRect
                                      ? mutator.GetRRect()
                                      : mutator.GetRSEApproximation();
        RoundedRectState incoming;
        if (Is2DAxisAlignedPositiveScale(ctm)) {
          incoming.bounds = rrect.GetBounds().TransformBounds(ctm);
          if (!incoming.bounds.IsFinite()) {
            return;
          }
          const double sx = ctm.m[0];
          const double sy = ctm.m[5];
          const double bw = incoming.bounds.GetWidth();
          const double bh = incoming.bounds.GetHeight();
          if (!std::isfinite(bw) || !std::isfinite(bh) || !(bw > 0.0) ||
              !(bh > 0.0)) {
            return;
          }
          auto scale_radius = [](float radius, double factor, double extent) {
            if (!std::isfinite(radius) || !(radius > 0.0f)) {
              return 0.0f;
            }
            const double scaled = static_cast<double>(radius) * factor;
            return static_cast<float>(std::min(scaled, extent));
          };
          const auto& r = rrect.GetRadii();
          incoming.radii = {
              scale_radius(r.top_left.width, sx, bw),
              scale_radius(r.top_left.height, sy, bh),
              scale_radius(r.top_right.width, sx, bw),
              scale_radius(r.top_right.height, sy, bh),
              scale_radius(r.bottom_left.width, sx, bw),
              scale_radius(r.bottom_left.height, sy, bh),
              scale_radius(r.bottom_right.width, sx, bw),
              scale_radius(r.bottom_right.height, sy, bh),
          };
          ClampRadiiToBounds(incoming.bounds, incoming.radii);
        } else {
          incoming.bounds = rrect.GetBounds().TransformAndClipBounds(ctm);
          if (!incoming.bounds.IsFinite()) {
            return;
          }
        }
        auto next = IntersectRoundedRects(clip_state, incoming);
        if (!next.has_value()) {
          return;
        }
        clip_state = next.value();
        break;
      }
      case MutatorType::kClipPath: {
        // ClipPathLayer already promotes rects, ovals, and round rects to
        // kClipRect/kClipRRect; arbitrary paths approximate as their AABB.
        const DlRect dev_bounds =
            mutator.GetPath().GetBounds().TransformAndClipBounds(ctm);
        if (!dev_bounds.IsFinite()) {
          return;
        }
        auto next =
            IntersectRoundedRects(clip_state, RoundedRectState{dev_bounds});
        if (!next.has_value()) {
          return;
        }
        clip_state = next.value();
        break;
      }
      case MutatorType::kBackdropFilter:
      case MutatorType::kBackdropClipRect:
      case MutatorType::kBackdropClipRRect:
      case MutatorType::kBackdropClipRSuperellipse:
      case MutatorType::kBackdropClipPath:
        break;
    }
  }

  // Reconcile against the layer's authoritative device cull rect while keeping
  // radii on edges that still match within kCornerEdgeTolerance.
  const std::optional<RoundedRectState> final_state =
      IntersectRoundedRects(clip_state, RoundedRectState{*clipped_filter_rect});
  if (!final_state.has_value()) {
    return;
  }
  const DlRect& rect = final_state->bounds;

  // Only filters that cover a platform view need native help; Flutter already
  // filters its own content correctly.
  bool covers_platform_view = false;
  for (int64_t view_id : composition_order_) {
    if (GetViewRect(view_id, view_params_).IntersectsWithRect(rect)) {
      covers_platform_view = true;
      break;
    }
  }
  if (!covers_platform_view) {
    return;
  }

  const DlBlurImageFilter* blur = ExtractBlurFilter(filter.get());
  if (blur == nullptr) {
    if (native_backdrop_blur_supported_->load() &&
        !logged_unsupported_backdrop_filter_) {
      FML_LOG(WARNING)
          << "A BackdropFilter with a non-blur filter covers a platform view. "
             "Hybrid Composition++ can only apply backdrop blurs to platform "
             "views; the filter will not affect the platform view. Use a "
             "texture-based platform view mode if this effect is required.";
      logged_unsupported_backdrop_filter_ = true;
    }
    return;
  }

  const float raw_sigma_x = blur->sigma_x();
  const float raw_sigma_y = blur->sigma_y();
  if (!std::isfinite(raw_sigma_x) || !std::isfinite(raw_sigma_y)) {
    return;
  }
  const float w = std::abs(ctm.m[15]);
  if (!(w > 0.0f) || !std::isfinite(w)) {
    return;
  }
  const float scale_x = std::hypot(ctm.m[0], ctm.m[1]) / w;
  const float scale_y = std::hypot(ctm.m[4], ctm.m[5]) / w;
  const float sigma = std::max(std::max(0.0f, raw_sigma_x) * scale_x,
                               std::max(0.0f, raw_sigma_y) * scale_y);
  if (!std::isfinite(sigma) || !(sigma > 0.0f)) {
    return;
  }

  opacity = std::clamp(opacity, 0.0f, 1.0f);
  if (!std::isfinite(opacity) || !(opacity > 0.0f)) {
    return;
  }

  // Without native blur, leave the filter to Flutter: it blurs its own content
  // behind the filter in the background layer as it always has, and only the
  // platform view stays sharp. Redirecting the filter region into the overlay
  // here would lose that.
  if (!native_backdrop_blur_supported_->load()) {
    saw_backdrop_blur_over_pv_ = true;
    return;
  }

  PendingBackdropBlur pending;
  pending.bounds = rect;
  pending.radii = final_state->radii;
  pending.sigma = sigma;
  pending.alpha = opacity;
  pending.after_view_index = composition_order_.size() - 1;
  pending_backdrop_blurs_.push_back(pending);
  backdrop_blurs_dirty_ = true;

  // Everything painted after the most recent platform view inside the filter
  // region (including the filter's own children) must draw above the native
  // blur layer, so force it into the overlay.
  const int64_t owner = composition_order_.back();
  auto it = backdrop_overlay_rects_.find(owner);
  if (it == backdrop_overlay_rects_.end()) {
    backdrop_overlay_rects_[owner] = rect;
  } else {
    it->second = it->second.Union(rect);
  }
}

void AndroidExternalViewEmbedder2::ResolveBackdropBlurs(
    const std::unordered_map<int64_t, DlRect>* view_rects) const {
  backdrop_blurs_.clear();
  std::vector<RoundedRectState> pieces;
  std::vector<RoundedRectState> next_pieces;
  for (const PendingBackdropBlur& blur : pending_backdrop_blurs_) {
    pieces.clear();
    pieces.push_back(RoundedRectState{blur.bounds, blur.radii});
    for (size_t j = blur.after_view_index + 1; j < composition_order_.size();
         ++j) {
      if (pieces.size() >= kMaxBackdropBlurPieces) {
        break;
      }
      const int64_t occluder_id = composition_order_[j];
      const DlRect cut = view_rects != nullptr
                             ? view_rects->at(occluder_id)
                             : GetViewRect(occluder_id, view_params_);
      next_pieces.clear();
      for (const RoundedRectState& piece : pieces) {
        SubtractRect(piece, cut, next_pieces);
      }
      pieces.swap(next_pieces);
      if (pieces.empty()) {
        break;
      }
    }
    for (const RoundedRectState& piece : pieces) {
      const DlRect& b = piece.bounds;
      const auto& r = piece.radii;
      backdrop_blurs_.insert(
          backdrop_blurs_.end(),
          {b.GetLeft(), b.GetTop(), b.GetRight(), b.GetBottom(), blur.sigma,
           blur.alpha, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]});
    }
  }
  backdrop_blurs_dirty_ = false;
}

const std::vector<float>&
AndroidExternalViewEmbedder2::GetBackdropBlursForTesting() const {
  if (backdrop_blurs_dirty_) {
    ResolveBackdropBlurs();
  }
  return backdrop_blurs_;
}

void AndroidExternalViewEmbedder2::SetNativeBackdropBlurSupportedForTesting(
    bool supported) {
  native_backdrop_blur_supported_->store(supported);
}

void AndroidExternalViewEmbedder2::SetHasNativeBackdropBlurApiForTesting(
    bool available) {
  has_native_blur_api_ = available;
}

const std::unordered_map<int64_t, DlRect>&
AndroidExternalViewEmbedder2::GetBackdropOverlayRectsForTesting() const {
  return backdrop_overlay_rects_;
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
  // Always start a fresh native-blur-support generation so stale in-flight
  // platform tasks (including empty probe tasks when no overlay was allocated)
  // cannot overwrite the next generation's state.
  had_backdrop_blurs_last_frame_ = false;
  native_backdrop_blur_supported_ =
      std::make_shared<std::atomic<bool>>(has_native_blur_api_);
  if (!surface_pool_->HasLayers() && !surface_pool_->HasJavaOverlay()) {
    if (maybe_posted_blur_task_) {
      maybe_posted_blur_task_ = false;
      auto stale_state = std::move(overlay_layer_state_);
      overlay_layer_state_ =
          std::make_shared<OverlayLayerState>(OverlayLayerState::kHidden);
      fml::TaskRunner::RunNowOrPostTask(
          task_runners_.GetPlatformTaskRunner(),
          [stale_state = std::move(stale_state)]() {
            *stale_state = OverlayLayerState::kDestroyed;
          });
    }
    return;
  }
  maybe_posted_blur_task_ = false;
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
