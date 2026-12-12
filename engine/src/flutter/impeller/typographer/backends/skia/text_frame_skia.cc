// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/typographer/backends/skia/text_frame_skia.h"

#include <array>
#include <cstddef>
#include <vector>

#include "flutter/display_list/geometry/dl_path.h"
#include "flutter/fml/logging.h"
#include "impeller/typographer/backends/skia/typeface_skia.h"
#include "impeller/typographer/font.h"
#include "impeller/typographer/glyph.h"
#include "third_party/abseil-cpp/absl/status/status.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkFourByteTag.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/modules/skparagraph/include/Paragraph.h"  // nogncheck
#include "third_party/skia/src/core/SkStrikeSpec.h"    // nogncheck
#include "third_party/skia/src/core/SkTextBlobPriv.h"  // nogncheck

namespace impeller {

namespace {

// Returns false only when |typeface| is a valid SFNT typeface proven to lack
// all OpenType color glyph tables ('COLR', 'CBDT', 'sbix', 'SVG '). Any null,
// non-SFNT, or synthetic typeface conservatively returns true so we fall back
// to querying Skia's glyph strike.
bool TypefaceMightHaveColorGlyphs(const SkTypeface* typeface) {
  if (typeface == nullptr) {
    return true;
  }

  struct CacheEntry {
    SkTypefaceID id = 0;
    bool might_have_color = true;
  };
  constexpr size_t kCacheSize = 16;
  thread_local std::array<CacheEntry, kCacheSize> cache = {};
  thread_local size_t next_evict = 0;

  const SkTypefaceID id = typeface->uniqueID();
  for (const auto& entry : cache) {
    if (entry.id == id) {
      return entry.might_have_color;
    }
  }

  constexpr SkFontTableTag kColrTag = SkSetFourByteTag('C', 'O', 'L', 'R');
  constexpr SkFontTableTag kCbdtTag = SkSetFourByteTag('C', 'B', 'D', 'T');
  constexpr SkFontTableTag kSbixTag = SkSetFourByteTag('s', 'b', 'i', 'x');
  constexpr SkFontTableTag kSvgTag = SkSetFourByteTag('S', 'V', 'G', ' ');

  constexpr size_t kStackTags = 64;
  std::array<SkFontTableTag, kStackTags> tags;
  const int table_count =
      typeface->readTableTags(SkSpan<SkFontTableTag>(tags.data(), tags.size()));

  bool might_have_color = false;
  if (table_count <= 0) {
    // Non-SFNT or synthetic test typeface: fall back to Skia strike check.
    might_have_color = true;
  } else if (static_cast<size_t>(table_count) <= kStackTags) {
    for (int i = 0; i < table_count; ++i) {
      const SkFontTableTag tag = tags[i];
      if (tag == kColrTag || tag == kCbdtTag || tag == kSbixTag ||
          tag == kSvgTag) {
        might_have_color = true;
        break;
      }
    }
  } else {
    might_have_color = typeface->getTableSize(kColrTag) > 0 ||
                       typeface->getTableSize(kCbdtTag) > 0 ||
                       typeface->getTableSize(kSbixTag) > 0 ||
                       typeface->getTableSize(kSvgTag) > 0;
  }

  cache[next_evict] = CacheEntry{id, might_have_color};
  next_evict = (next_evict + 1) % kCacheSize;
  return might_have_color;
}

}  // namespace

static Font ToFont(const SkTextBlobRunIterator& run, AxisAlignment alignment) {
  auto& font = run.font();
  auto typeface = std::make_shared<TypefaceSkia>(font.refTypeface());

  Font::Metrics metrics;
  metrics.point_size = font.getSize();
  metrics.embolden = font.isEmbolden();
  metrics.skewX = font.getSkewX();
  metrics.scaleX = font.getScaleX();

  return Font{std::move(typeface), metrics, alignment};
}

static Rect ToRect(const SkRect& rect) {
  return Rect::MakeLTRB(rect.fLeft, rect.fTop, rect.fRight, rect.fBottom);
}

std::shared_ptr<TextFrame> MakeTextFrameFromTextBlobSkia(
    const sk_sp<SkTextBlob>& blob) {
  bool has_color = false;
  std::vector<TextRun> runs;
  for (SkTextBlobRunIterator run(blob.get()); !run.done(); run.next()) {
    const bool might_have_color =
        TypefaceMightHaveColorGlyphs(run.font().getTypeface());

    if (!might_have_color) {
      AxisAlignment alignment = AxisAlignment::kNone;
      if (run.font().isSubpixel() && run.font().isBaselineSnap() &&
          !has_color) {
        alignment = AxisAlignment::kX;
      }

      switch (run.positioning()) {
        case SkTextBlobRunIterator::kFull_Positioning: {
          const uint32_t glyph_count = run.glyphCount();
          const uint16_t* raw_glyphs = run.glyphs();
          const SkPoint* glyph_points = run.points();
          std::vector<TextRun::GlyphPosition> positions;
          positions.reserve(glyph_count);
          for (uint32_t i = 0; i < glyph_count; ++i) {
            positions.emplace_back(
                Glyph{raw_glyphs[i], Glyph::Type::kPath},
                Point{glyph_points[i].x(), glyph_points[i].y()});
          }
          runs.emplace_back(ToFont(run, alignment), positions);
          break;
        }
        default:
          FML_DLOG(ERROR) << "Unimplemented.";
          continue;
      }
      continue;
    }

    SkStrikeSpec strikeSpec = SkStrikeSpec::MakeWithNoDevice(run.font());
    SkBulkGlyphMetricsAndPaths paths{strikeSpec};
    SkSpan<const SkGlyph*> glyphs =
        paths.glyphs(SkSpan(run.glyphs(), run.glyphCount()));

    for (const auto& glyph : glyphs) {
      has_color |= glyph->isColor();
    }

    AxisAlignment alignment = AxisAlignment::kNone;
    if (run.font().isSubpixel() && run.font().isBaselineSnap() && !has_color) {
      alignment = AxisAlignment::kX;
    }

    switch (run.positioning()) {
      case SkTextBlobRunIterator::kFull_Positioning: {
        std::vector<TextRun::GlyphPosition> positions;
        positions.reserve(run.glyphCount());
        const SkPoint* glyph_points = run.points();
        for (auto i = 0u; i < run.glyphCount(); i++) {
          // kFull_Positioning has two scalars per glyph.
          const SkPoint* point = glyph_points + i;
          Glyph::Type type =
              glyphs[i]->isColor() ? Glyph::Type::kBitmap : Glyph::Type::kPath;
          positions.emplace_back(TextRun::GlyphPosition{
              Glyph{glyphs[i]->getGlyphID(), type}, Point{
                                                        point->x(),
                                                        point->y(),
                                                    }});
        }
        runs.emplace_back(ToFont(run, alignment), positions);
        break;
      }
      default:
        FML_DLOG(ERROR) << "Unimplemented.";
        continue;
    }
  }
  return std::make_shared<TextFrame>(
      runs, ToRect(blob->bounds()), has_color,
      [blob]() -> absl::StatusOr<flutter::DlPath> {
        SkPath path = skia::textlayout::Paragraph::GetPath(blob.get());
        if (path.isEmpty()) {
          return absl::Status(absl::StatusCode::kCancelled,
                              "No path available");
        }
        SkPath transformed = path.makeTransform(
            SkMatrix::Translate(blob->bounds().left(), blob->bounds().top()));
        return flutter::DlPath(transformed);
      });
}

}  // namespace impeller
