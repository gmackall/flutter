// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/pattern_f_classifier.h"

#include <algorithm>
#include <limits>

namespace flutter {

namespace {

bool IsPositiveTranslateScale(const DlMatrix& m) {
  return m.IsTranslationScaleOnly() && m.m[0] > 0.0f && m.m[5] > 0.0f;
}

}  // namespace

std::vector<PatternFViewDecision> ClassifyPatternFViews(
    const std::vector<PatternFViewInput>& views,
    PatternFMode mode,
    int max_underlay_planes) {
  std::vector<PatternFViewDecision> out;
  out.reserve(views.size());

  std::vector<DlRect> earlier_underlay_rects;
  int underlay_count = 0;

  for (const PatternFViewInput& input : views) {
    PatternFViewDecision d;
    d.view_id = input.view_id;

    bool has_backdrop_or_filter = false;
    bool has_non_rect_clip = false;
    bool has_clip = false;
    float opacity = 1.0f;
    DlMatrix current_transform;
    DlRect clip_bounds =
        DlRect::MakeLTRB(-std::numeric_limits<DlScalar>::infinity(),
                         -std::numeric_limits<DlScalar>::infinity(),
                         std::numeric_limits<DlScalar>::infinity(),
                         std::numeric_limits<DlScalar>::infinity());

    if (input.params != nullptr) {
      const MutatorsStack& stack = input.params->mutatorsStack();
      for (auto it = stack.Begin(); it != stack.End(); ++it) {
        const Mutator& m = **it;
        switch (m.GetType()) {
          case MutatorType::kTransform:
            current_transform = current_transform * m.GetMatrix();
            break;
          case MutatorType::kOpacity:
            opacity *= m.GetAlphaFloat();
            break;
          case MutatorType::kClipRect: {
            DlRect r = m.GetRect().TransformAndClipBounds(current_transform);
            auto inter = clip_bounds.Intersection(r);
            clip_bounds = inter.value_or(DlRect());
            has_clip = true;
            break;
          }
          case MutatorType::kClipRRect: {
            DlRect r = m.GetRRect().GetBounds().TransformAndClipBounds(
                current_transform);
            auto inter = clip_bounds.Intersection(r);
            clip_bounds = inter.value_or(DlRect());
            has_clip = true;
            has_non_rect_clip = true;
            break;
          }
          case MutatorType::kClipRSE: {
            DlRect r = m.GetRSE().GetBounds().TransformAndClipBounds(
                current_transform);
            auto inter = clip_bounds.Intersection(r);
            clip_bounds = inter.value_or(DlRect());
            has_clip = true;
            has_non_rect_clip = true;
            break;
          }
          case MutatorType::kClipPath: {
            DlRect r = m.GetPath().GetBounds().TransformAndClipBounds(
                current_transform);
            auto inter = clip_bounds.Intersection(r);
            clip_bounds = inter.value_or(DlRect());
            has_clip = true;
            has_non_rect_clip = true;
            break;
          }
          case MutatorType::kBackdropFilter:
          case MutatorType::kBackdropClipRect:
          case MutatorType::kBackdropClipRRect:
          case MutatorType::kBackdropClipRSuperellipse:
          case MutatorType::kBackdropClipPath:
            has_backdrop_or_filter = true;
            break;
        }
      }
    }

    d.opacity = std::clamp(opacity, 0.0f, 1.0f);
    d.has_non_rect_clip = has_non_rect_clip;
    d.has_axis_aligned_crop = has_clip;
    d.clip_bounds_px = clip_bounds;

    const DlRect view_bounds =
        input.params ? input.params->finalBoundingRect() : DlRect();
    const bool transform_ok =
        input.params ? IsPositiveTranslateScale(input.params->transformMatrix())
                     : true;

    bool overlaps_earlier_underlay = false;
    for (const DlRect& prev : earlier_underlay_rects) {
      if (prev.IntersectsWithRect(view_bounds)) {
        overlaps_earlier_underlay = true;
        break;
      }
    }

    if (input.has_surface_view) {
      // SurfaceView content cannot be imported into Impeller.
      d.sink = PatternFSink::kUnderlaySc;
    } else if (mode == PatternFMode::kForceInline) {
      d.sink = PatternFSink::kInlineImpeller;
    } else if (mode == PatternFMode::kForceUnderlay) {
      d.sink = transform_ok ? PatternFSink::kUnderlaySc
                            : PatternFSink::kInlineImpeller;
    } else {
      const bool conflicting_overlap =
          overlaps_earlier_underlay && (d.opacity < 1.0f || has_non_rect_clip);
      const bool within_plane_budget =
          max_underlay_planes < 0 || underlay_count < max_underlay_planes;
      if (input.is_opaque_hint && transform_ok && !has_backdrop_or_filter &&
          !input.has_overlay_backdrop_filter && !conflicting_overlap &&
          within_plane_budget) {
        d.sink = PatternFSink::kUnderlaySc;
      } else {
        d.sink = PatternFSink::kInlineImpeller;
      }
    }

    if (d.sink == PatternFSink::kUnderlaySc) {
      ++underlay_count;
      earlier_underlay_rects.push_back(view_bounds);
    }
    out.push_back(d);
  }

  return out;
}

}  // namespace flutter
