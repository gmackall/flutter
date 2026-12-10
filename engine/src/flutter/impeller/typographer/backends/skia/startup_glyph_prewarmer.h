// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_TYPOGRAPHER_BACKENDS_SKIA_STARTUP_GLYPH_PREWARMER_H_
#define FLUTTER_IMPELLER_TYPOGRAPHER_BACKENDS_SKIA_STARTUP_GLYPH_PREWARMER_H_

#include <atomic>
#include <memory>
#include <vector>

#include "flutter/fml/concurrent_message_loop.h"
#include "impeller/geometry/matrix.h"
#include "impeller/typographer/text_frame.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkRefCnt.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/core/SkTypes.h"

namespace impeller {

//------------------------------------------------------------------------------
/// @brief      Asynchronously pre-rasterizes first-frame glyph masks into
///             Skia's global SkStrikeCache on a single concurrent worker while
///             the UI/Main thread is still running Dart Frame 1 layout and
///             paint, overlapping FreeType initialization/loading/rendering
///             with Frame 1 construction.
///
///             Immediately aborts on the very first raster CreateGlyphAtlas()
///             call (or Shell teardown) so there is zero contention with
///             1.raster and near-zero overhead (one relaxed atomic load) on all
///             subsequent frames.
///
class StartupGlyphPrewarmer {
 public:
  struct LayoutRun {
    sk_sp<SkTypeface> typeface;
    float point_size = 0.0f;
    float scale_x = 1.0f;
    float skew_x = 0.0f;
    bool embolden = false;
    std::vector<SkGlyphID> glyphs;
  };

  /// RAII scope carrying the active view's device pixel ratio across
  /// Paragraph::paint() -> DisplayListParagraphPainter::drawTextBlob().
  class PaintScope {
   public:
    explicit PaintScope(float device_pixel_ratio);
    ~PaintScope();

    PaintScope(const PaintScope&) = delete;
    PaintScope& operator=(const PaintScope&) = delete;

   private:
    float previous_dpr_ = 0.0f;
  };

  static void BeginStartup(
      std::shared_ptr<fml::ConcurrentTaskRunner> task_runner);

  static void OnRasterCreateGlyphAtlas();

  static void OnShellDestroyed();

  static bool IsActive();

  static float CurrentPaintDevicePixelRatio();

  static void EnqueueLayoutRuns(std::vector<LayoutRun> runs,
                                float device_pixel_ratio);

  static void EnqueuePaintTextFrame(std::shared_ptr<TextFrame> text_frame,
                                    const Matrix& approx_transform);
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_TYPOGRAPHER_BACKENDS_SKIA_STARTUP_GLYPH_PREWARMER_H_
