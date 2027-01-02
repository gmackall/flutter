// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_CLASSIFIER_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_CLASSIFIER_H_

#include <cstdint>
#include <vector>

#include "flutter/display_list/geometry/dl_geometry_types.h"
#include "flutter/flow/embedded_views.h"

namespace flutter {

enum class PatternFSink {
  // Direct HWC underlay SurfaceControl behind a single hole-punched Flutter
  // root surface (0 GPU copy, 18.2 ms at 120 Hz).
  kUnderlaySc,
  // Inline Impeller VkImage sampled from the exact same AHardwareBuffer with
  // GPU-side VkSemaphore acquire fence (full fidelity, still 18.2 ms).
  kInlineImpeller,
};

enum class PatternFMode {
  kDisabled,
  // Dynamic per-PV per-frame Sink 1 <-> Sink 2 selection.
  kDual,
  // Force all non-SurfaceView PVs into Sink 2 (for A/B benchmarking).
  kForceInline,
  // Force all PVs into Sink 1 when possible (for A/B benchmarking).
  kForceUnderlay,
};

struct PatternFViewInput {
  int64_t view_id = 0;
  const EmbeddedViewParams* params = nullptr;
  bool has_surface_view = false;
  bool is_opaque_hint = true;
  bool has_overlay_backdrop_filter = false;
};

struct PatternFViewDecision {
  int64_t view_id = 0;
  PatternFSink sink = PatternFSink::kUnderlaySc;
  float opacity = 1.0f;
  bool has_non_rect_clip = false;
  bool has_axis_aligned_crop = false;
  // Physical-pixel bounding rect of all ancestor clips intersected with the
  // screen (used to crop the underlay SurfaceControl cleanly).
  DlRect clip_bounds_px;
};

// Pure O(N^2) per-frame classifier (N = active platform views, typically 1-10).
// Enforces the exact single-surface hole-punch invariant:
//   - SurfaceView-backed PVs MUST use kUnderlaySc (their BufferQueue cannot be
//     imported into Impeller).
//   - Otherwise kUnderlaySc is chosen iff opaque, positive axis-aligned
//     translate+scale, no BackdropFilter/ImageFilter mutation, does NOT overlap
//     an earlier kUnderlaySc PV when opacity < 1 or non-rect clipped (avoiding
//     double-PV DstOut compositing error), and active kUnderlaySc count <
//     max_underlay_planes.
std::vector<PatternFViewDecision> ClassifyPatternFViews(
    const std::vector<PatternFViewInput>& views,
    PatternFMode mode,
    int max_underlay_planes);

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_CLASSIFIER_H_
