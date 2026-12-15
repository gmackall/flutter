// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_FLOW_VIEW_SLICER_H_
#define FLUTTER_FLOW_VIEW_SLICER_H_

#include <functional>
#include <unordered_map>
#include <vector>
#include "display_list/dl_canvas.h"
#include "flow/embedded_views.h"

namespace flutter {

/// Optional hook invoked by |SliceViews| to replay a slice into
/// `background_canvas` when at least one earlier or current overlay rect has
/// been clipped out of `background_canvas` via |DlClipOp::kDifference|.
using SliceBackgroundRenderCallback =
    std::function<void(int64_t view_id,
                       EmbedderViewSlice* slice,
                       DlCanvas* background_canvas,
                       const std::vector<DlRect>& clipped_out_rects)>;

/// @brief Compute the required overlay layers and clip the view slices
///        according to the size and position of the platform views.
///
/// `extra_overlay_rects` forces the given region of a view's slice into that
/// view's overlay layer, even where it does not intersect a platform view. This
/// keeps content that must composite above a native backdrop effect (such as
/// the children of a backdrop filter) out of the background layer.
///
/// When `render_slice_to_background` is non-null and at least one overlay rect
/// is clipped out of `background_canvas`, it is called instead of
/// `slice->render_into(background_canvas)` with the cumulative list of exact
/// difference-clipped overlay rects so callers can skip ops wholly hidden
/// inside those cutouts (for example, backdrop filters that would otherwise
/// still run offscreen blur passes).
std::unordered_map<int64_t, DlRect> SliceViews(
    DlCanvas* background_canvas,
    const std::vector<int64_t>& composition_order,
    const std::unordered_map<int64_t, std::unique_ptr<EmbedderViewSlice>>&
        slices,
    const std::unordered_map<int64_t, DlRect>& view_rects,
    const std::unordered_map<int64_t, DlRect>& extra_overlay_rects = {},
    const SliceBackgroundRenderCallback& render_slice_to_background = {});

}  // namespace flutter

#endif  // FLUTTER_FLOW_VIEW_SLICER_H_
