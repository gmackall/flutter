// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/typographer/backends/skia/typographer_context_skia.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "third_party/abseil-cpp/absl/container/flat_hash_map.h"

#include "flutter/fml/build_config.h"
#include "flutter/fml/concurrent_message_loop.h"
#if defined(FML_OS_ANDROID)
#include <sched.h>
#include <sys/resource.h>
#include "flutter/fml/cpu_affinity.h"
#endif
#include "flutter/fml/logging.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "fml/closure.h"

#include "impeller/base/validation.h"
#include "impeller/core/allocator.h"
#include "impeller/core/buffer_view.h"
#include "impeller/core/formats.h"
#include "impeller/core/host_buffer.h"
#include "impeller/core/texture_descriptor.h"
#include "impeller/geometry/rect.h"
#include "impeller/geometry/size.h"
#include "impeller/renderer/command_buffer.h"
#include "impeller/renderer/render_pass.h"
#include "impeller/renderer/render_target.h"
#include "impeller/typographer/backends/skia/typeface_skia.h"
#include "impeller/typographer/font_glyph_pair.h"
#include "impeller/typographer/glyph.h"
#include "impeller/typographer/glyph_atlas.h"
#include "impeller/typographer/rectangle_packer.h"
#include "impeller/typographer/typographer_context.h"

#include "third_party/abseil-cpp/absl/status/status.h"
#include "third_party/abseil-cpp/absl/status/statusor.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkSize.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/core/SkSurfaceProps.h"
#include "third_party/skia/src/core/SkArenaAlloc.h"    // nogncheck
#include "third_party/skia/src/core/SkGlyph.h"         // nogncheck
#include "third_party/skia/src/core/SkScalerContext.h" // nogncheck
#include "third_party/skia/src/core/SkStrike.h"        // nogncheck
#include "third_party/skia/src/core/SkStrikeSpec.h"    // nogncheck
#if defined(FML_OS_ANDROID) || defined(FML_OS_LINUX)
#include "third_party/skia/src/ports/SkTypeface_FreeType.h"  // nogncheck
#endif

namespace impeller {

constexpr auto kPadding = 2;

namespace {
SkPaint::Cap ToSkiaCap(Cap cap) {
  switch (cap) {
    case Cap::kButt:
      return SkPaint::Cap::kButt_Cap;
    case Cap::kRound:
      return SkPaint::Cap::kRound_Cap;
    case Cap::kSquare:
      return SkPaint::Cap::kSquare_Cap;
  }
  FML_UNREACHABLE();
}

SkPaint::Join ToSkiaJoin(Join join) {
  switch (join) {
    case Join::kMiter:
      return SkPaint::Join::kMiter_Join;
    case Join::kRound:
      return SkPaint::Join::kRound_Join;
    case Join::kBevel:
      return SkPaint::Join::kBevel_Join;
  }
  FML_UNREACHABLE();
}

// Create an A8 bitmap from an color bitmap.
absl::StatusOr<SkBitmap> ToA8Bitmap(const SkBitmap& src) {
  FML_DCHECK(src.colorType() == kRGBA_8888_SkColorType);

  SkBitmap a8_bitmap;
  a8_bitmap.setInfo(SkImageInfo::MakeA8(src.width(), src.height()));
  if (!a8_bitmap.tryAllocPixels()) {
    return absl::Status(absl::StatusCode::kResourceExhausted,
                        "Failed to allocate pixels for A8 bitmap");
  }
  if (!src.readPixels(a8_bitmap.pixmap())) {
    return absl::Status(absl::StatusCode::kInternal,
                        "Failed to read pixels into A8 bitmap");
  }
  return a8_bitmap;
}

}  // namespace

std::shared_ptr<TypographerContext> TypographerContextSkia::Make() {
  return std::make_shared<TypographerContextSkia>();
}

TypographerContextSkia::TypographerContextSkia() = default;

TypographerContextSkia::~TypographerContextSkia() = default;

std::shared_ptr<GlyphAtlasContext>
TypographerContextSkia::CreateGlyphAtlasContext(GlyphAtlas::Type type) const {
  return std::make_shared<GlyphAtlasContext>(type);
}

SkImageInfo TypographerContextSkia::GetImageInfo(const GlyphAtlas& atlas,
                                                 Size size,
                                                 bool support_light_glyphs) {
  SkISize skia_size = {static_cast<int32_t>(size.width),
                       static_cast<int32_t>(size.height)};

  switch (atlas.GetType()) {
    case GlyphAtlas::Type::kAlphaBitmap:
      return support_light_glyphs
                 ? SkImageInfo::Make(skia_size, kRGBA_8888_SkColorType,
                                     kPremul_SkAlphaType)
                 : SkImageInfo::MakeA8(skia_size);
    case GlyphAtlas::Type::kColorBitmap:
      return SkImageInfo::Make(skia_size, kRGBA_8888_SkColorType,
                               kPremul_SkAlphaType);
  }
  FML_UNREACHABLE();
}

/// Append as many glyphs to the texture as will fit, and return the first index
/// of [extra_pairs] that did not fit.
static size_t AppendToExistingAtlas(
    const std::shared_ptr<GlyphAtlas>& atlas,
    const std::vector<FontGlyphPair>& extra_pairs,
    std::vector<Rect>& glyph_positions,
    const std::vector<Rect>& glyph_sizes,
    ISize atlas_size,
    int64_t height_adjustment,
    const std::shared_ptr<RectanglePacker>& rect_packer) {
  TRACE_EVENT0("impeller", __FUNCTION__);
  if (!rect_packer || atlas_size.IsEmpty()) {
    return 0;
  }

  for (size_t i = 0; i < extra_pairs.size(); i++) {
    ISize glyph_size = ISize::Ceil(glyph_sizes[i].GetSize());
    IPoint16 location_in_atlas{};
    if (!rect_packer->AddRect(glyph_size.width + kPadding,   //
                              glyph_size.height + kPadding,  //
                              &location_in_atlas             //
                              )) {
      return i;
    }
    // Position the glyph in the center of the 1px padding.
    glyph_positions.push_back(Rect::MakeXYWH(
        location_in_atlas.x() + 1,                      //
        location_in_atlas.y() + height_adjustment + 1,  //
        glyph_size.width,                               //
        glyph_size.height                               //
        ));
  }

  return extra_pairs.size();
}

static size_t PairsFitInAtlasOfSize(
    const std::vector<FontGlyphPair>& pairs,
    const ISize& atlas_size,
    std::vector<Rect>& glyph_positions,
    const std::vector<Rect>& glyph_sizes,
    int64_t height_adjustment,
    const std::shared_ptr<RectanglePacker>& rect_packer,
    size_t start_index) {
  FML_DCHECK(!atlas_size.IsEmpty());

  for (size_t i = start_index; i < pairs.size(); i++) {
    ISize glyph_size = ISize::Ceil(glyph_sizes[i].GetSize());
    IPoint16 location_in_atlas{};
    if (!rect_packer->AddRect(glyph_size.width + kPadding,   //
                              glyph_size.height + kPadding,  //
                              &location_in_atlas             //
                              )) {
      return i;
    }
    glyph_positions.push_back(Rect::MakeXYWH(
        location_in_atlas.x() + 1,                      //
        location_in_atlas.y() + height_adjustment + 1,  //
        glyph_size.width,                               //
        glyph_size.height                               //
        ));
  }

  return pairs.size();
}

/// @brief Find the smallest atlas size that fits `extra_pairs` starting at
///        `glyph_index_start`, and pack them into a new rect packer that is
///        stored in `atlas_context`.
///
/// @return The size of the atlas, or an error if the glyphs don't fit in an
///         atlas of `max_texture_height`.
static absl::StatusOr<ISize> ComputeNextAtlasSize(
    const std::shared_ptr<GlyphAtlasContext>& atlas_context,
    const std::vector<FontGlyphPair>& extra_pairs,
    std::vector<Rect>& glyph_positions,
    const std::vector<Rect>& glyph_sizes,
    size_t glyph_index_start,
    int64_t max_texture_height,
    GlyphAtlas::Type type) {
  // Because we can't grow the skyline packer horizontally, pick a reasonable
  // large width for all atlases. Color bitmap atlases (RGBA8888, 4 bytes/pixel)
  // are 4x heavier per pixel than R8 alpha atlases and typically hold far fewer
  // glyphs on startup. Starting at 4096x128 (2 MiB vs 16 MiB) avoids a
  // dedicated 16 MiB allocation while holding ~53-80 emoji before doubling
  // vertically via blit-only growth and preserving full 4096 x max_height
  // capacity.
  static constexpr int64_t kAtlasWidth = 4096;
  static constexpr int64_t kMinAtlasHeight = 1024;
  static constexpr int64_t kMinColorAtlasHeight = 128;

  const int64_t min_atlas_height = type == GlyphAtlas::Type::kColorBitmap
                                       ? kMinColorAtlasHeight
                                       : kMinAtlasHeight;

  ISize current_size = ISize(kAtlasWidth, min_atlas_height);
  if (atlas_context->GetAtlasSize().height >= current_size.height) {
    current_size.height = atlas_context->GetAtlasSize().height * 2;
  }

  auto height_adjustment = atlas_context->GetAtlasSize().height;
  while (current_size.height <= max_texture_height) {
    std::shared_ptr<RectanglePacker> rect_packer;
    if (atlas_context->GetRectPacker() || glyph_index_start) {
      rect_packer = RectanglePacker::Factory(
          kAtlasWidth,
          current_size.height - atlas_context->GetAtlasSize().height);
    } else {
      rect_packer = RectanglePacker::Factory(kAtlasWidth, current_size.height);
    }
    glyph_positions.erase(glyph_positions.begin() + glyph_index_start,
                          glyph_positions.end());
    atlas_context->UpdateRectPacker(rect_packer);
    auto next_index = PairsFitInAtlasOfSize(
        extra_pairs, current_size, glyph_positions, glyph_sizes,
        height_adjustment, rect_packer, glyph_index_start);
    if (next_index == extra_pairs.size()) {
      return current_size;
    }
    current_size = ISize(current_size.width, current_size.height * 2);
  }
  return absl::ResourceExhaustedError(
      "Glyphs don't fit in an atlas of the maximum height " +
      std::to_string(max_texture_height));
}

/// Replaces the atlas in |atlas_context| with an empty one.
///
/// Used when glyph positions have been recorded in an atlas whose pixels could
/// not be uploaded, so that later frames don't sample those glyphs from
/// uninitialized texture memory.
static void ResetAtlasContext(
    const std::shared_ptr<GlyphAtlasContext>& atlas_context,
    GlyphAtlas::Type type,
    size_t generation) {
  atlas_context->UpdateRectPacker(nullptr);
  atlas_context->UpdateGlyphAtlas(
      std::make_shared<GlyphAtlas>(type, /*initial_generation=*/generation),
      /*size=*/{0, 0}, /*height_adjustment=*/0);
}

static Point SubpixelPositionToPoint(SubpixelPosition pos) {
  return Point((pos & 0xff) / 4.f, (pos >> 2 & 0xff) / 4.f);
}

static void DrawGlyph(SkCanvas* canvas,
                      const SkPoint position,
                      const ScaledFont& scaled_font,
                      const SubpixelGlyph& glyph,
                      const Rect& scaled_bounds,
                      const GlyphProperties& prop) {
  const auto& metrics = scaled_font.font.GetMetrics();
  SkGlyphID glyph_id = glyph.glyph.index;

  SkFont sk_font(
      TypefaceSkia::Cast(*scaled_font.font.GetTypeface()).GetSkiaTypeface(),
      metrics.point_size, metrics.scaleX, metrics.skewX);
  sk_font.setEdging(SkFont::Edging::kAntiAlias);
  sk_font.setHinting(SkFontHinting::kSlight);
  sk_font.setEmbolden(metrics.embolden);
  sk_font.setSubpixel(true);
  sk_font.setSize(sk_font.getSize() * static_cast<Scalar>(scaled_font.scale));

  SkColor glyph_color;
  if (prop.tone_or_color == GlyphProperties::kDarkTone) {
    glyph_color = SK_ColorBLACK;
  } else if (prop.tone_or_color == GlyphProperties::kLightTone) {
    glyph_color = SK_ColorWHITE;
  } else {
    FML_DCHECK(std::holds_alternative<Color>(prop.tone_or_color));
    glyph_color = std::get<Color>(prop.tone_or_color).ToARGB();
  }

  SkPaint glyph_paint;
  glyph_paint.setColor(glyph_color);
  glyph_paint.setBlendMode(SkBlendMode::kSrc);
  if (prop.stroke.has_value()) {
    auto stroke = prop.stroke;
    glyph_paint.setStroke(true);
    glyph_paint.setStrokeWidth(stroke->width *
                               static_cast<Scalar>(scaled_font.scale));
    glyph_paint.setStrokeCap(ToSkiaCap(stroke->cap));
    glyph_paint.setStrokeJoin(ToSkiaJoin(stroke->join));
    glyph_paint.setStrokeMiter(stroke->miter_limit);
  }
  canvas->save();
  Point subpixel_offset = SubpixelPositionToPoint(glyph.subpixel_offset);
  canvas->translate(subpixel_offset.x, subpixel_offset.y);
  // Draw a single glyph in the bounds
  canvas->drawGlyphs({&glyph_id, 1u},  // glyphs
                     {&position, 1u},  // positions
                     SkPoint::Make(-scaled_bounds.GetLeft(),
                                   -scaled_bounds.GetTop()),  // origin
                     sk_font,                                 // font
                     glyph_paint                              // paint
  );
  canvas->restore();
}

/// @brief Pre-rasterized A8 or RGBA32 glyph mask from a unified strike/scaler pass.
struct PreparedAtlasGlyph {
  sk_sp<SkStrike> strike;
  std::shared_ptr<SkArenaAlloc> arena;
  const uint8_t* pixels = nullptr;
  int16_t left = 0;
  int16_t top = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t row_bytes = 0;
  SkPoint rounding_half_freq = {0, 0};
  uint8_t bpp = 0;  // 1 for A8, 4 for RGBA32
  bool is_direct = false;
};

static constexpr bool kNativeN32MatchesRGBA =
    (kN32_SkColorType == kRGBA_8888_SkColorType);

static void BlitDirectGlyph(uint8_t* dst,
                            int32_t dst_w,
                            int32_t dst_h,
                            size_t dst_row_bytes,
                            const PreparedAtlasGlyph& prep,
                            SkScalar draw_x,
                            SkScalar draw_y) {
  if (!prep.is_direct || !prep.pixels || prep.width == 0 || prep.height == 0 ||
      prep.bpp == 0) {
    return;
  }
  int dst_x0 =
      static_cast<int>(std::floor(draw_x + prep.rounding_half_freq.x())) +
      prep.left;
  int dst_y0 =
      static_cast<int>(std::floor(draw_y + prep.rounding_half_freq.y())) +
      prep.top;
  int src_x0 = 0;
  int src_y0 = 0;
  int copy_w = prep.width;
  int copy_h = prep.height;
  if (dst_x0 < 0) {
    src_x0 = -dst_x0;
    copy_w += dst_x0;
    dst_x0 = 0;
  }
  if (dst_y0 < 0) {
    src_y0 = -dst_y0;
    copy_h += dst_y0;
    dst_y0 = 0;
  }
  if (dst_x0 + copy_w > dst_w) {
    copy_w = dst_w - dst_x0;
  }
  if (dst_y0 + copy_h > dst_h) {
    copy_h = dst_h - dst_y0;
  }
  if (copy_w <= 0 || copy_h <= 0) {
    return;
  }
  const uint8_t* src_base = prep.pixels;
  const size_t src_stride = prep.row_bytes;
  const size_t bpp = prep.bpp;
  const size_t copy_bytes = static_cast<size_t>(copy_w) * bpp;
  for (int y = 0; y < copy_h; ++y) {
    std::memcpy(dst + static_cast<size_t>(dst_y0 + y) * dst_row_bytes +
                    static_cast<size_t>(dst_x0) * bpp,
                src_base + static_cast<size_t>(src_y0 + y) * src_stride +
                    static_cast<size_t>(src_x0) * bpp,
                copy_bytes);
  }
}

/// @brief Batch render to a single surface.
///
/// This is only safe for use when updating a fresh texture.
///
/// @return OK if the upload was encoded successfully. Otherwise, glyphs may
///         have positions in `atlas` but no pixels in `texture`.
static absl::Status BulkUpdateAtlasBitmap(
    const GlyphAtlas& atlas,
    std::shared_ptr<BlitPass>& blit_pass,
    HostBuffer& data_host_buffer,
    const std::shared_ptr<Texture>& texture,
    const std::vector<FontGlyphPair>& new_pairs,
    const std::vector<PreparedAtlasGlyph>& prepared_glyphs,
    size_t start_index,
    size_t end_index) {
  TRACE_EVENT0("impeller", __FUNCTION__);

  // Tight dirty-rect + single-strike direct zero-copy A8 blit into HostBuffer.
  const ISize tex_size = texture->GetSize();
  int64_t min_x = tex_size.width;
  int64_t min_y = tex_size.height;
  int64_t max_x = 0;
  int64_t max_y = 0;

  struct GlyphEntry {
    size_t pair_index;
    const FontGlyphPair* pair;
    Rect pos;
    Rect bounds;
    bool is_light_alpha;
    bool is_direct;
  };
  std::vector<GlyphEntry> entries;
  entries.reserve(end_index - start_index);
  const PixelFormat atlas_format =
      atlas.GetTexture()->GetTextureDescriptor().format;
  const size_t bpp = BytesPerPixelForPixelFormat(atlas_format);
  const bool atlas_supports_direct =
      (atlas.GetType() == GlyphAtlas::Type::kAlphaBitmap && bpp == 1u) ||
      (atlas.GetType() == GlyphAtlas::Type::kColorBitmap &&
       kNativeN32MatchesRGBA &&
       atlas_format == PixelFormat::kR8G8B8A8UNormInt && bpp == 4u);
  bool all_direct = atlas_supports_direct;

  for (size_t i = start_index; i < end_index; i++) {
    const FontGlyphPair& pair = new_pairs[i];
    auto data = atlas.FindFontGlyphBounds(pair);
    if (!data.has_value()) {
      continue;
    }
    auto [pos, bounds, placeholder] = data.value();
    FML_DCHECK(!placeholder);
    Size size = pos.GetSize();
    if (size.IsEmpty()) {
      continue;
    }
    int64_t left = std::max<int64_t>(0, static_cast<int64_t>(std::floor(pos.GetLeft())) - 1);
    int64_t top = std::max<int64_t>(0, static_cast<int64_t>(std::floor(pos.GetTop())) - 1);
    int64_t right = std::min<int64_t>(tex_size.width, static_cast<int64_t>(std::ceil(pos.GetRight())) + 1);
    int64_t bottom = std::min<int64_t>(tex_size.height, static_cast<int64_t>(std::ceil(pos.GetBottom())) + 1);
    min_x = std::min(min_x, left);
    min_y = std::min(min_y, top);
    max_x = std::max(max_x, right);
    max_y = std::max(max_y, bottom);

    bool is_light_alpha =
        (atlas.GetType() == GlyphAtlas::Type::kAlphaBitmap) &&
        (pair.glyph.properties.tone_or_color == GlyphProperties::kLightTone);
    bool direct =
        atlas_supports_direct && i < prepared_glyphs.size() &&
        prepared_glyphs[i].is_direct && prepared_glyphs[i].bpp == bpp &&
        std::floor(pos.GetLeft()) == pos.GetLeft() &&
        std::floor(pos.GetTop()) == pos.GetTop() &&
        std::floor(bounds.GetLeft()) == bounds.GetLeft() &&
        std::floor(bounds.GetTop()) == bounds.GetTop();
    if (!direct) {
      all_direct = false;
    }
    entries.push_back(
        GlyphEntry{i, &pair, pos, bounds, is_light_alpha, direct});
  }

  if (entries.empty() || max_x <= min_x || max_y <= min_y) {
    if (!blit_pass->ConvertTextureToShaderRead(texture)) {
      return absl::InternalError(
          "Failed to transition glyph atlas texture to shader read");
    }
    return absl::OkStatus();
  }

  const IRect upload_rect = IRect::MakeLTRB(min_x, min_y, max_x, max_y);
  const int32_t upload_w = static_cast<int32_t>(upload_rect.GetWidth());
  const int32_t upload_h = static_cast<int32_t>(upload_rect.GetHeight());
  const Size upload_size(static_cast<Scalar>(upload_w),
                         static_cast<Scalar>(upload_h));
  const size_t row_bytes = static_cast<size_t>(upload_w) * bpp;
  const size_t upload_bytes = static_cast<size_t>(upload_h) * row_bytes;

  // Fast path: all glyphs have pre-rasterized A8 or RGBA32 masks from the
  // unified CollectAndPrepareNewGlyphs pass. Write directly into the staging
  // HostBuffer with pure sequential memset + memcpy (zero SkBitmap, zero
  // SkCanvas, zero SkRasterPipelineBlitter, zero extra HostBuffer memmove).
  if (all_direct) {
    BufferView buffer_view = data_host_buffer.Emplace(
        upload_bytes, data_host_buffer.GetMinimumUniformAlignment(),
        [&](uint8_t* dst) {
          std::memset(dst, 0, upload_bytes);
          for (const auto& entry : entries) {
            const PreparedAtlasGlyph& prep = prepared_glyphs[entry.pair_index];
            Point sub =
                SubpixelPositionToPoint(entry.pair->glyph.subpixel_offset);
            SkScalar draw_x = entry.pos.GetLeft() - static_cast<Scalar>(min_x) -
                              entry.bounds.GetLeft() + sub.x;
            SkScalar draw_y = entry.pos.GetTop() - static_cast<Scalar>(min_y) -
                              entry.bounds.GetTop() + sub.y;
            BlitDirectGlyph(dst, upload_w, upload_h, row_bytes, prep, draw_x,
                            draw_y);
          }
        });
    if (!blit_pass->AddCopy(std::move(buffer_view),  //
                            texture,                 //
                            upload_rect)) {
      return absl::InternalError("Failed to encode glyph atlas upload");
    }
    return absl::OkStatus();
  }

  // Always allocate the native atlas pixel format (A8 for kAlphaBitmap,
  // RGBA_8888 for kColorBitmap) sized strictly to upload_rect.
  SkBitmap bitmap;
  bitmap.setInfo(TypographerContextSkia::GetImageInfo(
                     atlas, upload_size, /*support_light_glyphs=*/false),
                 row_bytes);
  if (!bitmap.tryAllocPixels()) {
    return absl::ResourceExhaustedError(
        "Failed to allocate pixels for glyph atlas bitmap");
  }
  std::memset(bitmap.getPixels(), 0, upload_bytes);

  auto surface = SkSurfaces::WrapPixels(bitmap.pixmap());
  if (!surface) {
    return absl::InternalError("Failed to create surface for glyph atlas");
  }
  auto canvas = surface->getCanvas();
  if (!canvas) {
    return absl::InternalError("Failed to get canvas for glyph atlas");
  }

  // Group remaining non-direct glyphs by (ScaledFont, GlyphProperties).
  struct DrawItem {
    SkGlyphID glyph_id;
    SkPoint position;
  };
  struct DrawBatch {
    ScaledFont scaled_font;
    GlyphProperties properties;
    std::vector<DrawItem> items;
  };
  std::vector<DrawBatch> batches;
  std::vector<const GlyphEntry*> light_entries;

  for (const auto& entry : entries) {
    if (entry.is_direct) {
      const PreparedAtlasGlyph& prep = prepared_glyphs[entry.pair_index];
      Point sub = SubpixelPositionToPoint(entry.pair->glyph.subpixel_offset);
      SkScalar draw_x = entry.pos.GetLeft() - static_cast<Scalar>(min_x) -
                        entry.bounds.GetLeft() + sub.x;
      SkScalar draw_y = entry.pos.GetTop() - static_cast<Scalar>(min_y) -
                        entry.bounds.GetTop() + sub.y;
      BlitDirectGlyph(static_cast<uint8_t*>(bitmap.getPixels()), upload_w,
                      upload_h, row_bytes, prep, draw_x, draw_y);
      continue;
    }
    if (entry.is_light_alpha) {
      light_entries.push_back(&entry);
      continue;
    }
    const FontGlyphPair& pair = *entry.pair;
    Point subpixel_offset = SubpixelPositionToPoint(pair.glyph.subpixel_offset);
    SkPoint draw_pos = SkPoint::Make(
        entry.pos.GetLeft() - static_cast<Scalar>(min_x) -
            entry.bounds.GetLeft() + subpixel_offset.x,
        entry.pos.GetTop() - static_cast<Scalar>(min_y) -
            entry.bounds.GetTop() + subpixel_offset.y);

    DrawBatch* target = nullptr;
    for (auto& batch : batches) {
      if (ScaledFont::Equal{}(batch.scaled_font, pair.scaled_font) &&
          GlyphProperties::Equal{}(batch.properties, pair.glyph.properties)) {
        target = &batch;
        break;
      }
    }
    if (!target) {
      batches.push_back(DrawBatch{pair.scaled_font, pair.glyph.properties, {}});
      target = &batches.back();
    }
    target->items.push_back(DrawItem{pair.glyph.glyph.index, draw_pos});
  }

  std::vector<SkGlyphID> sorted_glyph_ids;
  std::vector<SkPoint> sorted_positions;
  for (auto& batch : batches) {
    // Sort disjoint atlas glyphs by SkGlyphID so subpixel variants (0.0, 0.25,
    // 0.50, 0.75) hit FreeType's last-outline cache consecutively.
    std::sort(batch.items.begin(), batch.items.end(),
              [](const DrawItem& a, const DrawItem& b) {
                return a.glyph_id < b.glyph_id;
              });
    sorted_glyph_ids.clear();
    sorted_positions.clear();
    sorted_glyph_ids.reserve(batch.items.size());
    sorted_positions.reserve(batch.items.size());
    for (const auto& item : batch.items) {
      sorted_glyph_ids.push_back(item.glyph_id);
      sorted_positions.push_back(item.position);
    }
    const auto& metrics = batch.scaled_font.font.GetMetrics();
    SkFont sk_font(
        TypefaceSkia::Cast(*batch.scaled_font.font.GetTypeface()).GetSkiaTypeface(),
        metrics.point_size, metrics.scaleX, metrics.skewX);
    sk_font.setEdging(SkFont::Edging::kAntiAlias);
    sk_font.setHinting(SkFontHinting::kSlight);
    sk_font.setEmbolden(metrics.embolden);
    sk_font.setSubpixel(true);
    sk_font.setSize(sk_font.getSize() *
                    static_cast<Scalar>(batch.scaled_font.scale));

    SkColor glyph_color;
    if (batch.properties.tone_or_color == GlyphProperties::kDarkTone) {
      glyph_color = SK_ColorBLACK;
    } else if (batch.properties.tone_or_color == GlyphProperties::kLightTone) {
      glyph_color = SK_ColorWHITE;
    } else {
      FML_DCHECK(std::holds_alternative<Color>(batch.properties.tone_or_color));
      glyph_color = std::get<Color>(batch.properties.tone_or_color).ToARGB();
    }

    SkPaint glyph_paint;
    glyph_paint.setColor(glyph_color);
    // Destination bitmap is freshly zero-cleared and every packed glyph rect
    // is disjoint, so kSrcOver produces bit-identical output to kSrc while
    // hitting Skia's faster kSrcOver A8/RGBA mask blit path.
    glyph_paint.setBlendMode(SkBlendMode::kSrcOver);
    if (batch.properties.stroke.has_value()) {
      const auto& stroke = batch.properties.stroke;
      glyph_paint.setStroke(true);
      glyph_paint.setStrokeWidth(stroke->width *
                                 static_cast<Scalar>(batch.scaled_font.scale));
      glyph_paint.setStrokeCap(ToSkiaCap(stroke->cap));
      glyph_paint.setStrokeJoin(ToSkiaJoin(stroke->join));
      glyph_paint.setStrokeMiter(stroke->miter_limit);
    }

    canvas->drawGlyphs(sorted_glyph_ids, sorted_positions, SkPoint::Make(0, 0),
                       sk_font, glyph_paint);
  }

  // Render light-tone alpha glyphs into a small reusable RGBA_8888 scratch
  // bitmap so Skia applies light-text gamma/contrast, then copy only each
  // glyph's alpha channel into the tight A8 atlas bitmap.
  if (!light_entries.empty()) {
    std::sort(light_entries.begin(), light_entries.end(),
              [](const GlyphEntry* a, const GlyphEntry* b) {
                const auto& fa = a->pair->scaled_font;
                const auto& fb = b->pair->scaled_font;
                if (fa.font.GetTypeface().get() != fb.font.GetTypeface().get()) {
                  return fa.font.GetTypeface().get() < fb.font.GetTypeface().get();
                }
                if (fa.font.GetMetrics().point_size != fb.font.GetMetrics().point_size) {
                  return fa.font.GetMetrics().point_size < fb.font.GetMetrics().point_size;
                }
                return a->pair->glyph.glyph.index < b->pair->glyph.glyph.index;
              });
    int32_t max_w = 0;
    int32_t max_h = 0;
    for (const auto* entry : light_entries) {
      int32_t w = static_cast<int32_t>(std::ceil(entry->pos.GetWidth())) + 2;
      int32_t h = static_cast<int32_t>(std::ceil(entry->pos.GetHeight())) + 2;
      max_w = std::max(max_w, w);
      max_h = std::max(max_h, h);
    }
    SkBitmap scratch;
    scratch.setInfo(SkImageInfo::Make(max_w, max_h, kRGBA_8888_SkColorType,
                                      kPremul_SkAlphaType));
    if (!scratch.tryAllocPixels()) {
      return absl::ResourceExhaustedError(
          "Failed to allocate scratch pixels for light glyph");
    }
    auto scratch_surface = SkSurfaces::WrapPixels(scratch.pixmap());
    if (!scratch_surface || !scratch_surface->getCanvas()) {
      return absl::InternalError(
          "Failed to create scratch surface for light glyph");
    }
    SkCanvas* scratch_canvas = scratch_surface->getCanvas();
    for (const auto* entry : light_entries) {
      int32_t gw = static_cast<int32_t>(std::ceil(entry->pos.GetWidth())) + 2;
      int32_t gh = static_cast<int32_t>(std::ceil(entry->pos.GetHeight())) + 2;
      // Zero only the sub-rect needed for this glyph.
      const size_t clear_bytes = static_cast<size_t>(gw) * 4u;
      for (int32_t y = 0; y < gh; ++y) {
        std::memset(scratch.getAddr(0, y), 0, clear_bytes);
      }
      DrawGlyph(scratch_canvas, SkPoint::Make(1, 1), entry->pair->scaled_font,
                entry->pair->glyph, entry->bounds,
                entry->pair->glyph.properties);
      int64_t dst_x0 = static_cast<int64_t>(std::floor(entry->pos.GetLeft())) - 1 - min_x;
      int64_t dst_y0 = static_cast<int64_t>(std::floor(entry->pos.GetTop())) - 1 - min_y;
      int32_t copy_w = std::min<int32_t>(gw, static_cast<int32_t>(upload_rect.GetWidth() - dst_x0));
      int32_t copy_h = std::min<int32_t>(gh, static_cast<int32_t>(upload_rect.GetHeight() - dst_y0));
      for (int32_t y = 0; y < copy_h; ++y) {
        const uint8_t* src_row = static_cast<const uint8_t*>(scratch.getAddr(0, y));
        uint8_t* dst_row = bitmap.getAddr8(static_cast<int>(dst_x0),
                                           static_cast<int>(dst_y0 + y));
        for (int32_t x = 0; x < copy_w; ++x) {
          dst_row[x] = src_row[x * 4 + 3];
        }
      }
    }
  }

  // Writing to a malloc'd buffer and then copying to the staging buffers
  // benchmarks as substantially faster on a number of Android devices.
  BufferView buffer_view = data_host_buffer.Emplace(
      bitmap.getAddr(0, 0),
      static_cast<size_t>(upload_rect.GetHeight()) * row_bytes,
      data_host_buffer.GetMinimumUniformAlignment());

  if (!blit_pass->AddCopy(std::move(buffer_view),  //
                          texture,                 //
                          upload_rect)) {
    return absl::InternalError("Failed to encode glyph atlas upload");
  }
  return absl::OkStatus();
}

/// @brief Render glyphs individually and upload them into an existing texture.
///
/// Each glyph in `new_pairs[start_index, end_index)` is drawn into its own
/// bitmap, padded by 1px on each side, and copied into `texture` at the
/// position already recorded for it in `atlas`. Glyphs without a recorded
/// position or with empty bounds are skipped. Unlike BulkUpdateAtlasBitmap,
/// this leaves the rest of the texture untouched, so it is safe to use for
/// appending glyphs to an atlas that already contains glyphs.
///
/// @param[in] atlas            The atlas holding the glyph positions.
/// @param[in] blit_pass        The blit pass the uploads are encoded into.
/// @param[in] data_host_buffer The host buffer used to stage the glyph pixels.
/// @param[in] texture          The atlas texture to upload into.
/// @param[in] new_pairs        The glyphs to render.
/// @param[in] start_index      The index of the first glyph to render.
/// @param[in] end_index        One past the index of the last glyph to render.
///
/// @return OK if all of the uploads were encoded successfully. Otherwise, some
///         glyphs may have positions in `atlas` but no pixels in `texture`.
static absl::Status UpdateAtlasBitmap(
    const GlyphAtlas& atlas,
    std::shared_ptr<BlitPass>& blit_pass,
    HostBuffer& data_host_buffer,
    const std::shared_ptr<Texture>& texture,
    const std::vector<FontGlyphPair>& new_pairs,
    const std::vector<PreparedAtlasGlyph>& prepared_glyphs,
    size_t start_index,
    size_t end_index) {
  TRACE_EVENT0("impeller", __FUNCTION__);
  const PixelFormat atlas_format =
      atlas.GetTexture()->GetTextureDescriptor().format;
  const size_t bpp = BytesPerPixelForPixelFormat(atlas_format);
  const bool atlas_supports_direct =
      (atlas.GetType() == GlyphAtlas::Type::kAlphaBitmap && bpp == 1u) ||
      (atlas.GetType() == GlyphAtlas::Type::kColorBitmap &&
       kNativeN32MatchesRGBA &&
       atlas_format == PixelFormat::kR8G8B8A8UNormInt && bpp == 4u);

  for (size_t i = start_index; i < end_index; i++) {
    const FontGlyphPair& pair = new_pairs[i];
    auto data = atlas.FindFontGlyphBounds(pair);
    if (!data.has_value()) {
      continue;
    }
    auto [pos, bounds, placeholder] = data.value();
    FML_DCHECK(!placeholder);

    Size size = pos.GetSize();
    if (size.IsEmpty()) {
      continue;
    }
    // The uploaded bitmap is expanded by 1px of padding
    // on each side.
    size.width += 2;
    size.height += 2;

    if (atlas_supports_direct && i < prepared_glyphs.size() &&
        prepared_glyphs[i].is_direct && prepared_glyphs[i].bpp == bpp &&
        std::floor(bounds.GetLeft()) == bounds.GetLeft() &&
        std::floor(bounds.GetTop()) == bounds.GetTop()) {
      const int32_t gw = static_cast<int32_t>(size.width);
      const int32_t gh = static_cast<int32_t>(size.height);
      const size_t row_bytes = static_cast<size_t>(gw) * bpp;
      const size_t gbytes = row_bytes * static_cast<size_t>(gh);
      const PreparedAtlasGlyph& prep = prepared_glyphs[i];
      Point sub = SubpixelPositionToPoint(pair.glyph.subpixel_offset);
      SkScalar draw_x = 1.0f - bounds.GetLeft() + sub.x;
      SkScalar draw_y = 1.0f - bounds.GetTop() + sub.y;
      BufferView buffer_view = data_host_buffer.Emplace(
          gbytes, data_host_buffer.GetMinimumUniformAlignment(),
          [&](uint8_t* dst) {
            std::memset(dst, 0, gbytes);
            BlitDirectGlyph(dst, gw, gh, row_bytes, prep, draw_x, draw_y);
          });
      if (!blit_pass->AddCopy(std::move(buffer_view),
                              texture,
                              IRect::MakeXYWH(pos.GetLeft() - 1, pos.GetTop() - 1,
                                              size.width, size.height),
                              /*label=*/"",
                              /*mip_level=*/0,
                              /*slice=*/0,
                              /*convert_to_read=*/false)) {
        return absl::InternalError("Failed to encode glyph upload");
      }
      continue;
    }

    SkBitmap bitmap;
    bool is_light_glyph =
        pair.glyph.properties.tone_or_color == GlyphProperties::kLightTone;

    bitmap.setInfo(
        TypographerContextSkia::GetImageInfo(atlas, size, is_light_glyph));
    if (!bitmap.tryAllocPixels()) {
      return absl::ResourceExhaustedError(
          "Failed to allocate pixels for glyph bitmap");
    }

    auto surface = SkSurfaces::WrapPixels(bitmap.pixmap());
    if (!surface) {
      return absl::InternalError("Failed to create surface for glyph bitmap");
    }
    auto canvas = surface->getCanvas();
    if (!canvas) {
      return absl::InternalError("Failed to get canvas for glyph bitmap");
    }

    DrawGlyph(canvas, SkPoint::Make(1, 1), pair.scaled_font, pair.glyph, bounds,
              pair.glyph.properties);

    if (is_light_glyph) {
      absl::StatusOr<SkBitmap> a8_bitmap = ToA8Bitmap(bitmap);
      if (!a8_bitmap.ok()) {
        return a8_bitmap.status();
      }
      bitmap = std::move(a8_bitmap).value();
    }

    // Writing to a malloc'd buffer and then copying to the staging buffers
    // benchmarks as substantially faster on a number of Android devices.
    BufferView buffer_view = data_host_buffer.Emplace(
        bitmap.getAddr(0, 0),
        size.Area() * BytesPerPixelForPixelFormat(
                          atlas.GetTexture()->GetTextureDescriptor().format),
        data_host_buffer.GetMinimumUniformAlignment());

    // convert_to_read is set to false so that the texture remains in a transfer
    // dst layout until we finish writing to it below. This only has an impact
    // on Vulkan where we are responsible for managing image layouts.
    if (!blit_pass->AddCopy(std::move(buffer_view),  //
                            texture,                 //
                            IRect::MakeXYWH(pos.GetLeft() - 1, pos.GetTop() - 1,
                                            size.width, size.height),  //
                            /*label=*/"",                              //
                            /*mip_level=*/0,                           //
                            /*slice=*/0,                               //
                            /*convert_to_read=*/false                  //
                            )) {
      return absl::InternalError("Failed to encode glyph upload");
    }
  }
  if (!blit_pass->ConvertTextureToShaderRead(texture)) {
    return absl::InternalError(
        "Failed to transition glyph atlas texture to shader read");
  }
  return absl::OkStatus();
}

static std::tuple<std::vector<FontGlyphPair>,
                  std::vector<Rect>,
                  std::vector<PreparedAtlasGlyph>>
CollectAndPrepareNewGlyphs(
    const std::shared_ptr<GlyphAtlas>& atlas,
    const std::vector<RenderableText>& renderable_texts,
    bool prepare_masks,
    const std::shared_ptr<fml::ConcurrentTaskRunner>& worker_runner = nullptr,
    size_t worker_count = 1u) {
  TRACE_EVENT0("impeller", __FUNCTION__);
  std::vector<FontGlyphPair> new_glyphs;
  std::vector<Rect> glyph_sizes;
  std::vector<PreparedAtlasGlyph> prepared_glyphs;

  // Batch per unique (ScaledFont, GlyphProperties) across all runs. For direct
  // non-stroked glyphs (A8 alpha or RGBA32 color emoji), resolve canonical
  // subpixel-0 bounds AND rasterize all subpixel variants per SkGlyphID in a
  // single pass so FT_Load_Glyph runs at most once per unique (FT_Size, gid).
  struct BoundsBatch {
    ScaledFont scaled_font;
    GlyphProperties properties;
    struct PendingItem {
      size_t new_glyph_index;
      SkGlyphID glyph_id;
      SubpixelGlyph subpixel_glyph;
    };
    std::vector<PendingItem> items;
  };
  std::vector<BoundsBatch> batches;

  for (const auto& frame : renderable_texts) {
    Rational rounded_scale = TextFrame::RoundScaledFontSize(
        frame.origin_transform.GetMaxBasisLengthXY());
    for (const auto& run : frame.text_frame->GetRuns()) {
      ScaledFont scaled_font{.font = run.GetFont(), .scale = rounded_scale};
      FontGlyphAtlas* font_glyph_atlas =
          atlas->GetOrCreateFontGlyphAtlas(scaled_font);
      FML_DCHECK(!!font_glyph_atlas);

      BoundsBatch* batch = nullptr;
      for (const auto& glyph_position : run.GetGlyphPositions()) {
        SubpixelPosition subpixel = TextFrame::ComputeSubpixelPosition(
            glyph_position, scaled_font.font.GetAxisAlignment(),
            frame.origin_transform);
        SubpixelGlyph subpixel_glyph(glyph_position.glyph, subpixel,
                                     frame.properties);
        const auto& font_glyph_bounds =
            font_glyph_atlas->FindGlyphBounds(subpixel_glyph);

        if (!font_glyph_bounds.has_value()) {
          if (!batch) {
            for (auto& existing : batches) {
              if (ScaledFont::Equal{}(existing.scaled_font, scaled_font) &&
                  GlyphProperties::Equal{}(existing.properties,
                                           frame.properties)) {
                batch = &existing;
                break;
              }
            }
            if (!batch) {
              batches.push_back(
                  BoundsBatch{scaled_font, frame.properties, {}});
              batch = &batches.back();
            }
          }

          size_t new_idx = new_glyphs.size();
          new_glyphs.push_back(FontGlyphPair{scaled_font, subpixel_glyph});
          glyph_sizes.emplace_back();
          if (prepare_masks) {
            prepared_glyphs.emplace_back();
          }

          // Insert placeholder immediately so duplicates in later runs are skipped.
          font_glyph_atlas->AppendGlyph(
              subpixel_glyph,
              FrameBounds{Rect::MakeLTRB(0, 0, 0, 0), Rect::MakeLTRB(0, 0, 0, 0),
                          /*placeholder=*/true});

          batch->items.push_back(BoundsBatch::PendingItem{
              new_idx, glyph_position.glyph.index, subpixel_glyph});
        }
      }
    }
  }

  const bool is_color_atlas =
      (atlas->GetType() == GlyphAtlas::Type::kColorBitmap);
  const SkMask::Format expected_mask_format =
      is_color_atlas ? SkMask::kARGB32_Format : SkMask::kA8_Format;
  const uint8_t expected_bpp = is_color_atlas ? 4u : 1u;
  const bool direct_supported_for_atlas =
      prepare_masks && (!is_color_atlas || kNativeN32MatchesRGBA);

  struct DirectBatchPlan {
    size_t batch_index;
    FontGlyphAtlas* font_glyph_atlas;
    SkTypefaceID typeface_id;
    SkStrikeSpec strike_spec;
    std::vector<std::pair<size_t, size_t>> groups;
  };
  std::vector<DirectBatchPlan> direct_plans;

  std::vector<SkGlyphID> unique_ids;
  std::vector<SkRect> unique_bounds;
  absl::flat_hash_map<SkGlyphID, size_t> id_to_unique_idx;

  for (size_t b_idx = 0; b_idx < batches.size(); ++b_idx) {
    auto& batch = batches[b_idx];
    if (batch.items.empty()) {
      continue;
    }
    const auto& metrics = batch.scaled_font.font.GetMetrics();
    sk_sp<SkTypeface> sk_typeface =
        TypefaceSkia::Cast(*batch.scaled_font.font.GetTypeface())
            .GetSkiaTypeface();
    SkFont sk_font(sk_typeface, metrics.point_size, metrics.scaleX,
                   metrics.skewX);
    sk_font.setEdging(SkFont::Edging::kAntiAlias);
    sk_font.setHinting(SkFontHinting::kSlight);
    sk_font.setEmbolden(metrics.embolden);
    sk_font.setSize(sk_font.getSize() *
                    static_cast<Scalar>(batch.scaled_font.scale));
    sk_font.setSubpixel(true);

    SkColor glyph_color = SK_ColorBLACK;
    if (batch.properties.tone_or_color == GlyphProperties::kDarkTone) {
      glyph_color = SK_ColorBLACK;
    } else if (batch.properties.tone_or_color == GlyphProperties::kLightTone) {
      glyph_color = SK_ColorWHITE;
    } else {
      glyph_color = std::get<Color>(batch.properties.tone_or_color).ToARGB();
    }

    SkPaint glyph_paint;
    glyph_paint.setColor(glyph_color);
    glyph_paint.setBlendMode(SkBlendMode::kSrcOver);
    if (batch.properties.stroke.has_value()) {
      glyph_paint.setStroke(true);
      glyph_paint.setStrokeWidth(batch.properties.stroke->width *
                                 static_cast<Scalar>(batch.scaled_font.scale));
      glyph_paint.setStrokeCap(ToSkiaCap(batch.properties.stroke->cap));
      glyph_paint.setStrokeJoin(ToSkiaJoin(batch.properties.stroke->join));
      glyph_paint.setStrokeMiter(batch.properties.stroke->miter_limit);
    }

    FontGlyphAtlas* font_glyph_atlas =
        atlas->GetOrCreateFontGlyphAtlas(batch.scaled_font);
    FML_DCHECK(!!font_glyph_atlas);

    const bool use_direct_strike =
        direct_supported_for_atlas && !batch.properties.stroke.has_value() &&
        !SkStrikeSpec::ShouldDrawAsPath(glyph_paint, sk_font, SkMatrix::I());

    if (use_direct_strike) {
      // Sort by (glyph_id, subpixel_offset) so kSubpixel00 comes first and all
      // subpixel variants of each glyph_id execute consecutively while the
      // FreeType outline is hot in FaceRec::fLastOutline (1x FT_Load_Glyph).
      std::sort(batch.items.begin(), batch.items.end(),
                [](const BoundsBatch::PendingItem& a,
                   const BoundsBatch::PendingItem& b) {
                  if (a.glyph_id != b.glyph_id) {
                    return a.glyph_id < b.glyph_id;
                  }
                  return static_cast<uint8_t>(a.subpixel_glyph.subpixel_offset) <
                         static_cast<uint8_t>(b.subpixel_glyph.subpixel_offset);
                });

      std::vector<std::pair<size_t, size_t>> groups;
      size_t idx = 0;
      while (idx < batch.items.size()) {
        const SkGlyphID gid = batch.items[idx].glyph_id;
        size_t group_end = idx + 1;
        while (group_end < batch.items.size() &&
               batch.items[group_end].glyph_id == gid) {
          ++group_end;
        }
        groups.emplace_back(idx, group_end);
        idx = group_end;
      }

      SkStrikeSpec strike_spec = SkStrikeSpec::MakeMask(
          sk_font, glyph_paint, SkSurfaceProps(),
          SkScalerContextFlags::kFakeGammaAndBoostContrast, SkMatrix::I());
      direct_plans.push_back(DirectBatchPlan{
          b_idx, font_glyph_atlas,
          sk_typeface ? sk_typeface->uniqueID() : 0u, std::move(strike_spec),
          std::move(groups)});
      continue;
    }

    // Fallback bounds path for stroked / path-sized / non-native-N32 color glyphs.
    unique_ids.clear();
    id_to_unique_idx.clear();
    for (const auto& item : batch.items) {
      auto [it, inserted] =
          id_to_unique_idx.try_emplace(item.glyph_id, unique_ids.size());
      if (inserted) {
        unique_ids.push_back(item.glyph_id);
      }
    }
    unique_bounds.resize(unique_ids.size());
    sk_font.getBounds(unique_ids, unique_bounds, &glyph_paint);

    for (const auto& item : batch.items) {
      const SkRect& sb = unique_bounds[id_to_unique_idx[item.glyph_id]];
      Scalar adjustment =
          (item.subpixel_glyph.subpixel_offset != SubpixelPosition::kSubpixel00)
              ? 1.0f
              : 0.0f;
      Rect glyph_bounds = Rect::MakeLTRB(
          sb.fLeft - adjustment, sb.fTop, sb.fRight + adjustment, sb.fBottom);
      glyph_sizes[item.new_glyph_index] = glyph_bounds;
      font_glyph_atlas->AppendGlyph(
          item.subpixel_glyph,
          FrameBounds{Rect::MakeLTRB(0, 0, 0, 0), glyph_bounds,
                      /*placeholder=*/true});
    }
  }

  struct WorkSlice {
    size_t plan_index;
    size_t group_begin;
    size_t group_end;
    SkTypefaceID typeface_id;
  };

  absl::flat_hash_map<SkTypefaceID, size_t> typeface_total_groups;
  for (const auto& plan : direct_plans) {
    typeface_total_groups[plan.typeface_id] += plan.groups.size();
  }

  // Keep small-count fallback typefaces (e.g., 2 CJK glyphs in NotoSansCJK,
  // 4-6 Arabic/Devanagari glyphs) on 1.raster's global FT_Library so worker
  // threads never pay cold FT_Open_Face + af_face_globals_compute_style_coverage
  // on a 65k-glyph font for just a handful of glyphs.
  const size_t min_groups_for_worker_tf = is_color_atlas ? 3u : 12u;
  const size_t max_groups_per_slice = is_color_atlas ? 1u : 4u;
  const size_t group_weight = is_color_atlas ? 8u : 1u;

  std::vector<WorkSlice> shared_slices;
  std::vector<WorkSlice> raster_only_slices;
  size_t shared_work = 0u;
  SkTypefaceID dominant_tf = 0u;
  size_t dominant_groups = 0u;

  for (const auto& [tf_id, ng] : typeface_total_groups) {
    if (ng >= min_groups_for_worker_tf && ng > dominant_groups) {
      dominant_groups = ng;
      dominant_tf = tf_id;
    }
  }

  for (size_t p_idx = 0; p_idx < direct_plans.size(); ++p_idx) {
    const auto& plan = direct_plans[p_idx];
    const size_t ng = plan.groups.size();
    const bool allow_worker =
        typeface_total_groups[plan.typeface_id] >= min_groups_for_worker_tf;
    if (!allow_worker) {
      raster_only_slices.push_back(WorkSlice{p_idx, 0u, ng, plan.typeface_id});
      continue;
    }
    shared_work += ng * group_weight;
    for (size_t g0 = 0; g0 < ng; g0 += max_groups_per_slice) {
      const size_t g1 = std::min(ng, g0 + max_groups_per_slice);
      shared_slices.push_back(WorkSlice{p_idx, g0, g1, plan.typeface_id});
    }
  }

#if defined(FML_OS_ANDROID) || defined(FML_OS_LINUX)
  const bool run_parallel = worker_runner && worker_count > 1u &&
                            shared_slices.size() >= 2u && shared_work >= 24u;
#else
  const bool run_parallel = false;
#endif

  if (run_parallel) {
    // Sort shared slices so the dominant typeface (usually already warm in
    // 1.raster's global FT_Library from Paragraph::layout) is at the front and
    // contiguous by (typeface_id, plan_index). 1.raster steals from the front
    // while io.worker threads steal from the back, eliminating static-sharding
    // tail stalls on heterogeneous big.LITTLE CPUs.
    std::sort(shared_slices.begin(), shared_slices.end(),
              [dominant_tf](const WorkSlice& a, const WorkSlice& b) {
                const bool a_dom = (a.typeface_id == dominant_tf);
                const bool b_dom = (b.typeface_id == dominant_tf);
                if (a_dom != b_dom) {
                  return a_dom;
                }
                if (a.typeface_id != b.typeface_id) {
                  return a.typeface_id < b.typeface_id;
                }
                if (a.plan_index != b.plan_index) {
                  return a.plan_index < b.plan_index;
                }
                return a.group_begin < b.group_begin;
              });

    // Heap-allocated gated state so 1.raster never blocks on queued helper tasks
    // behind unrelated pool work (image decodes, pipeline compiles). Helpers
    // atomically claim an active slot in `gate` before reading any batch
    // pointers; once 1.raster drains `range_state` it closes `gate` and waits
    // ONLY for helpers that already entered, never for queued/unstarted tasks.
    struct ParallelBatchState {
      enum : uint32_t { kClosedBit = 1u << 31 };
      // Packed [front, back) half-open range for lock-free double-ended steal.
      std::atomic<uint64_t> range_state{0};
      // Bit 31 = closed; bits 0..30 = active helpers currently executing.
      std::atomic<uint32_t> gate{0};
      fml::ManualResetWaitableEvent done_event;

      // Non-owning pointers are dereferenced strictly while TryEnter() holds an
      // active slot, which happens-before CloseAndWait() returns on 1.raster.
      const std::vector<DirectBatchPlan>* direct_plans = nullptr;
      const std::vector<BoundsBatch>* batches = nullptr;
      const std::vector<WorkSlice>* shared_slices = nullptr;
      const std::vector<WorkSlice>* raster_only_slices = nullptr;
      std::vector<Rect>* glyph_sizes = nullptr;
      std::vector<PreparedAtlasGlyph>* prepared_glyphs = nullptr;
      SkMask::Format expected_mask_format = SkMask::kA8_Format;
      uint8_t expected_bpp = 1u;

      bool TryEnter() {
        uint32_t cur = gate.load(std::memory_order_acquire);
        while ((cur & kClosedBit) == 0u) {
          if (gate.compare_exchange_weak(cur, cur + 1u,
                                         std::memory_order_acq_rel,
                                         std::memory_order_acquire)) {
            return true;
          }
        }
        return false;
      }

      void Leave() {
        const uint32_t prev = gate.fetch_sub(1u, std::memory_order_acq_rel);
        if (prev == (kClosedBit | 1u)) {
          done_event.Signal();
        }
      }

      void CloseAndWait() {
        const uint32_t prev =
            gate.fetch_or(kClosedBit, std::memory_order_acq_rel);
        if ((prev & ~kClosedBit) != 0u) {
          done_event.Wait();
        }
      }

      int32_t ClaimFront() {
        uint64_t cur = range_state.load(std::memory_order_relaxed);
        while (true) {
          const uint32_t front = static_cast<uint32_t>(cur >> 32);
          const uint32_t back = static_cast<uint32_t>(cur & 0xFFFFFFFFu);
          if (front >= back) {
            return -1;
          }
          const uint64_t next =
              (static_cast<uint64_t>(front + 1u) << 32) | back;
          if (range_state.compare_exchange_weak(cur, next,
                                                std::memory_order_acq_rel,
                                                std::memory_order_relaxed)) {
            return static_cast<int32_t>(front);
          }
        }
      }

      int32_t ClaimBack() {
        uint64_t cur = range_state.load(std::memory_order_relaxed);
        while (true) {
          const uint32_t front = static_cast<uint32_t>(cur >> 32);
          const uint32_t back = static_cast<uint32_t>(cur & 0xFFFFFFFFu);
          if (front >= back) {
            return -1;
          }
          const uint64_t next =
              (static_cast<uint64_t>(front) << 32) | (back - 1u);
          if (range_state.compare_exchange_weak(cur, next,
                                                std::memory_order_acq_rel,
                                                std::memory_order_relaxed)) {
            return static_cast<int32_t>(back - 1u);
          }
        }
      }

      void ExecuteLoop(bool use_worker_ft) {
        TRACE_EVENT0("impeller", "RasterizeGlyphShard");
#if defined(FML_OS_ANDROID)
        // Temporarily inherit the blocked raster thread's priority and
        // non-efficiency core affinity while executing synchronous Frame-1
        // glyph shards so background async work (e.g., image decoding on
        // DartVM workers) never preempts 1.raster's CloseAndWait() barrier.
        int prev_prio = 0;
        bool have_prev_prio = false;
        cpu_set_t prev_affinity;
        CPU_ZERO(&prev_affinity);
        bool have_prev_affinity = false;
        bool changed_affinity = false;
        std::optional<fml::ScopedCleanupClosure> restore_sched;
        if (use_worker_ft) {
          errno = 0;
          prev_prio = ::getpriority(PRIO_PROCESS, 0);
          have_prev_prio = (errno == 0);
          // Avoid pinning 3-4 parallel glyph workers onto just 2 cores on 2+N
          // topologies (e.g. Moto G85 2+6, Galaxy S25 2+6), where R3-6 Perfetto
          // showed ~10.2 ms runnable starvation while 6 cores sat idle. On
          // topologies with >2 non-efficiency cores, steer off LITTLE cores.
          static const bool kPinWorkersOffEfficiency = []() {
            const auto eff_count = fml::EfficiencyCoreCount();
            const auto total_cpus = std::thread::hardware_concurrency();
            return !eff_count.has_value() || total_cpus <= eff_count.value() ||
                   (total_cpus - eff_count.value()) > 2u;
          }();
          if (kPinWorkersOffEfficiency) {
            have_prev_affinity = (::sched_getaffinity(0, sizeof(prev_affinity),
                                                      &prev_affinity) == 0);
            fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
            changed_affinity = true;
          }
          if (!have_prev_prio || prev_prio > -5) {
            if (::setpriority(PRIO_PROCESS, 0, -5) != 0) {
              ::setpriority(PRIO_PROCESS, 0, -2);
            }
          }
          restore_sched.emplace([prev_prio, have_prev_prio, prev_affinity,
                                 have_prev_affinity, changed_affinity]() {
            if (changed_affinity) {
              if (have_prev_affinity) {
                ::sched_setaffinity(0, sizeof(prev_affinity), &prev_affinity);
              } else {
                fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
              }
            }
            if (have_prev_prio) {
              ::setpriority(PRIO_PROCESS, 0, prev_prio);
            }
          });
        }
#endif
#if defined(FML_OS_ANDROID) || defined(FML_OS_LINUX)
        std::optional<SkTypeface_FreeType::ScopedWorkerFreeType>
            worker_ft_scope;
        if (use_worker_ft) {
          worker_ft_scope.emplace();
        }
#endif
        auto arena = std::make_shared<SkArenaAlloc>(16384);
        size_t active_plan = std::numeric_limits<size_t>::max();
        std::unique_ptr<SkScalerContext> scaler;
        SkIPoint ignore_mask = {0, 0};
        SkPoint half_freq = {0, 0};

        auto run_slice = [&](const WorkSlice& sl) {
          const auto& plan = (*direct_plans)[sl.plan_index];
          const auto& batch = (*batches)[plan.batch_index];
          if (sl.plan_index != active_plan) {
            scaler = plan.strike_spec.createScalerContext();
            active_plan = sl.plan_index;
            if (scaler) {
              SkGlyphPositionRoundingSpec rounding_spec{
                  scaler->isSubpixel(), scaler->computeAxisAlignmentForHText()};
              ignore_mask = rounding_spec.ignorePositionFieldMask;
              half_freq = rounding_spec.halfAxisSampleFreq;
            }
          }
          if (!scaler) {
            return;
          }

          for (size_t gi = sl.group_begin; gi < sl.group_end; ++gi) {
            const auto [idx, group_end] = plan.groups[gi];
            const SkGlyphID gid = batch.items[idx].glyph_id;

            SkGlyph g0 = scaler->makeGlyph(SkPackedGlyphID(gid), arena.get());
            const SkRect sb = g0.rect();
            const bool first_is_sub0 =
                (batch.items[idx].subpixel_glyph.subpixel_offset ==
                 SubpixelPosition::kSubpixel00);
            bool have_sub0_direct = false;
            if (first_is_sub0 && !sb.isEmpty() &&
                g0.maskFormat() == expected_mask_format &&
                !g0.imageTooLarge()) {
              g0.setImage(arena.get(), scaler.get());
              if (g0.image() != nullptr && !g0.isEmpty()) {
                have_sub0_direct = true;
              }
            }

            for (size_t k = idx; k < group_end; ++k) {
              const auto& item = batch.items[k];
              const Scalar adjustment =
                  (item.subpixel_glyph.subpixel_offset !=
                   SubpixelPosition::kSubpixel00)
                      ? 1.0f
                      : 0.0f;
              (*glyph_sizes)[item.new_glyph_index] = Rect::MakeLTRB(
                  sb.fLeft - adjustment, sb.fTop, sb.fRight + adjustment,
                  sb.fBottom);

              if (sb.isEmpty()) {
                continue;
              }
              if (item.subpixel_glyph.subpixel_offset ==
                  SubpixelPosition::kSubpixel00) {
                if (have_sub0_direct) {
                  (*prepared_glyphs)[item.new_glyph_index] = PreparedAtlasGlyph{
                      /*strike=*/nullptr,
                      arena,
                      static_cast<const uint8_t*>(g0.image()),
                      static_cast<int16_t>(g0.left()),
                      static_cast<int16_t>(g0.top()),
                      static_cast<uint16_t>(g0.width()),
                      static_cast<uint16_t>(g0.height()),
                      static_cast<uint32_t>(g0.rowBytes()),
                      half_freq,
                      expected_bpp,
                      /*is_direct=*/true};
                }
              } else {
                Point sub = SubpixelPositionToPoint(
                    item.subpixel_glyph.subpixel_offset);
                SkPoint mapped_sub =
                    SkPoint::Make(sub.x + half_freq.x(), sub.y + half_freq.y());
                SkPackedGlyphID packed_id{gid, mapped_sub, ignore_mask};
                SkGlyph g = scaler->makeGlyph(packed_id, arena.get());
                if (g.maskFormat() == expected_mask_format &&
                    !g.imageTooLarge() && !g.isEmpty()) {
                  g.setImage(arena.get(), scaler.get());
                  if (g.image() != nullptr && !g.isEmpty()) {
                    (*prepared_glyphs)[item.new_glyph_index] =
                        PreparedAtlasGlyph{
                            /*strike=*/nullptr,
                            arena,
                            static_cast<const uint8_t*>(g.image()),
                            static_cast<int16_t>(g.left()),
                            static_cast<int16_t>(g.top()),
                            static_cast<uint16_t>(g.width()),
                            static_cast<uint16_t>(g.height()),
                            static_cast<uint32_t>(g.rowBytes()),
                            half_freq,
                            expected_bpp,
                            /*is_direct=*/true};
                  }
                }
              }
            }
          }
        };

        if (!use_worker_ft) {
          // Overlap small fallback typefaces on 1.raster's warm global
          // FT_Library while remote workers claim from the back.
          for (const WorkSlice& sl : *raster_only_slices) {
            run_slice(sl);
          }
          while (true) {
            const int32_t si = ClaimFront();
            if (si < 0) {
              break;
            }
            run_slice((*shared_slices)[static_cast<size_t>(si)]);
          }
        } else {
          while (true) {
            const int32_t si = ClaimBack();
            if (si < 0) {
              break;
            }
            run_slice((*shared_slices)[static_cast<size_t>(si)]);
          }
        }
        // Explicitly destroy SkScalerContext before worker_ft_scope exits.
        scaler.reset();
      }
    };

    auto state = std::make_shared<ParallelBatchState>();
    state->range_state.store(static_cast<uint64_t>(shared_slices.size()),
                             std::memory_order_relaxed);
    state->direct_plans = &direct_plans;
    state->batches = &batches;
    state->shared_slices = &shared_slices;
    state->raster_only_slices = &raster_only_slices;
    state->glyph_sizes = &glyph_sizes;
    state->prepared_glyphs = &prepared_glyphs;
    state->expected_mask_format = expected_mask_format;
    state->expected_bpp = expected_bpp;

    const size_t remote_count = std::min<size_t>(
        {worker_count - 1u, 3u, shared_slices.size() - 1u});
    for (size_t r = 0; r < remote_count; ++r) {
      worker_runner->PostTask([state]() {
        if (!state->TryEnter()) {
          return;
        }
        state->ExecuteLoop(/*use_worker_ft=*/true);
        state->Leave();
      });
    }
    state->ExecuteLoop(/*use_worker_ft=*/false);
    state->CloseAndWait();

    // Commit resolved glyph bounds on the raster thread after all shards join.
    for (const auto& plan : direct_plans) {
      const auto& batch = batches[plan.batch_index];
      for (const auto& item : batch.items) {
        plan.font_glyph_atlas->AppendGlyph(
            item.subpixel_glyph,
            FrameBounds{Rect::MakeLTRB(0, 0, 0, 0),
                        glyph_sizes[item.new_glyph_index],
                        /*placeholder=*/true});
      }
    }
  } else {
    // Fast single-threaded SkStrike path for small incremental glyph batches.
    for (const auto& plan : direct_plans) {
      const auto& batch = batches[plan.batch_index];
      sk_sp<SkStrike> strike = plan.strike_spec.findOrCreateStrike();
      const SkIPoint ignore_mask =
          strike->roundingSpec().ignorePositionFieldMask;
      const SkPoint half_freq = strike->roundingSpec().halfAxisSampleFreq;

      strike->lock();
      for (const auto [idx, group_end] : plan.groups) {
        const SkGlyphID gid = batch.items[idx].glyph_id;

        // Canonical subpixel-(0,0) bounds matching SkFont::getBounds.
        SkRect sb = SkRect::MakeEmpty();
        bool have_sub0_direct = false;
        const SkGlyph* sub0_glyph = nullptr;
        if (batch.items[idx].subpixel_glyph.subpixel_offset ==
            SubpixelPosition::kSubpixel00) {
          SkGlyphDigest d0 = strike->digestFor(skglyph::kDirectMaskCPU,
                                               SkPackedGlyphID(gid));
          const SkGlyph* g0 = strike->glyph(d0);
          sb = g0->rect();
          if (d0.actionFor(skglyph::kDirectMaskCPU) ==
                  skglyph::GlyphAction::kAccept &&
              g0->maskFormat() == expected_mask_format &&
              g0->image() != nullptr && !g0->isEmpty()) {
            have_sub0_direct = true;
            sub0_glyph = g0;
          }
        } else {
          SkGlyphDigest d0 =
              strike->digestFor(skglyph::kDirectMask, SkPackedGlyphID(gid));
          const SkGlyph* g0 = strike->glyph(d0);
          sb = g0->rect();
        }

        for (size_t k = idx; k < group_end; ++k) {
          const auto& item = batch.items[k];
          Scalar adjustment =
              (item.subpixel_glyph.subpixel_offset !=
               SubpixelPosition::kSubpixel00)
                  ? 1.0f
                  : 0.0f;
          Rect glyph_bounds = Rect::MakeLTRB(
              sb.fLeft - adjustment, sb.fTop, sb.fRight + adjustment,
              sb.fBottom);
          glyph_sizes[item.new_glyph_index] = glyph_bounds;
          plan.font_glyph_atlas->AppendGlyph(
              item.subpixel_glyph,
              FrameBounds{Rect::MakeLTRB(0, 0, 0, 0), glyph_bounds,
                          /*placeholder=*/true});

          if (sb.isEmpty()) {
            continue;
          }
          if (item.subpixel_glyph.subpixel_offset ==
              SubpixelPosition::kSubpixel00) {
            if (have_sub0_direct) {
              prepared_glyphs[item.new_glyph_index] = PreparedAtlasGlyph{
                  strike,
                  /*arena=*/nullptr,
                  static_cast<const uint8_t*>(sub0_glyph->image()),
                  static_cast<int16_t>(sub0_glyph->left()),
                  static_cast<int16_t>(sub0_glyph->top()),
                  static_cast<uint16_t>(sub0_glyph->width()),
                  static_cast<uint16_t>(sub0_glyph->height()),
                  static_cast<uint32_t>(sub0_glyph->rowBytes()),
                  half_freq,
                  expected_bpp,
                  /*is_direct=*/true};
            }
          } else {
            Point sub =
                SubpixelPositionToPoint(item.subpixel_glyph.subpixel_offset);
            SkPoint mapped_sub =
                SkPoint::Make(sub.x + half_freq.x(), sub.y + half_freq.y());
            SkPackedGlyphID packed_id{gid, mapped_sub, ignore_mask};
            SkGlyphDigest d =
                strike->digestFor(skglyph::kDirectMaskCPU, packed_id);
            if (d.actionFor(skglyph::kDirectMaskCPU) ==
                skglyph::GlyphAction::kAccept) {
              const SkGlyph* g = strike->glyph(d);
              if (g->maskFormat() == expected_mask_format &&
                  g->image() != nullptr && !g->isEmpty()) {
                prepared_glyphs[item.new_glyph_index] = PreparedAtlasGlyph{
                    strike,
                    /*arena=*/nullptr,
                    static_cast<const uint8_t*>(g->image()),
                    static_cast<int16_t>(g->left()),
                    static_cast<int16_t>(g->top()),
                    static_cast<uint16_t>(g->width()),
                    static_cast<uint16_t>(g->height()),
                    static_cast<uint32_t>(g->rowBytes()),
                    half_freq,
                    expected_bpp,
                    /*is_direct=*/true};
              }
            }
          }
        }
      }
      strike->unlock();
    }
  }

  return {std::move(new_glyphs), std::move(glyph_sizes),
          std::move(prepared_glyphs)};
}

std::pair<std::vector<FontGlyphPair>, std::vector<Rect>>
TypographerContextSkia::CollectNewGlyphs(
    const std::shared_ptr<GlyphAtlas>& atlas,
    const std::vector<RenderableText>& renderable_texts) {
  auto [new_glyphs, glyph_sizes, _] =
      CollectAndPrepareNewGlyphs(atlas, renderable_texts,
                                 /*prepare_masks=*/false);
  return {std::move(new_glyphs), std::move(glyph_sizes)};
}

std::shared_ptr<GlyphAtlas> TypographerContextSkia::CreateGlyphAtlas(
    Context& context,
    GlyphAtlas::Type type,
    HostBuffer& data_host_buffer,
    const std::shared_ptr<GlyphAtlasContext>& atlas_context,
    const std::vector<RenderableText>& renderable_texts) const {
  TRACE_EVENT0("impeller", __FUNCTION__);
  if (!IsValid()) {
    return nullptr;
  }
  std::shared_ptr<GlyphAtlas> last_atlas = atlas_context->GetGlyphAtlas();
  FML_DCHECK(last_atlas->GetType() == type);

  if (renderable_texts.empty()) {
    return last_atlas;
  }

  // ---------------------------------------------------------------------------
  // Step 1: Determine if the atlas type and font glyph pairs are compatible
  //         with the current atlas and reuse if possible. For each new font and
  //         glyph pair, compute the glyph size at scale.
  // ---------------------------------------------------------------------------
  auto [new_glyphs, glyph_sizes, prepared_glyphs] = CollectAndPrepareNewGlyphs(
      last_atlas, renderable_texts, /*prepare_masks=*/true,
      context.GetConcurrentWorkerTaskRunner(),
      context.GetConcurrentWorkerCount());
  if (new_glyphs.size() == 0) {
    return last_atlas;
  }

  // ---------------------------------------------------------------------------
  // Step 2: Determine if the additional missing glyphs can be appended to the
  //         existing bitmap without recreating the atlas.
  // ---------------------------------------------------------------------------
  std::vector<Rect> glyph_positions;
  glyph_positions.reserve(new_glyphs.size());
  size_t first_missing_index = 0;

  if (last_atlas->GetTexture()) {
    // Append all glyphs that fit into the current atlas.
    first_missing_index = AppendToExistingAtlas(
        last_atlas, new_glyphs, glyph_positions, glyph_sizes,
        atlas_context->GetAtlasSize(), atlas_context->GetHeightAdjustment(),
        atlas_context->GetRectPacker());

    // ---------------------------------------------------------------------------
    // Step 3a: Record the positions in the glyph atlas of the newly added
    //          glyphs.
    // ---------------------------------------------------------------------------
    for (size_t i = 0; i < first_missing_index; i++) {
      last_atlas->AddTypefaceGlyphPositionAndBounds(
          new_glyphs[i], glyph_positions[i], glyph_sizes[i]);
    }

    std::shared_ptr<CommandBuffer> cmd_buffer = context.CreateCommandBuffer();
    std::shared_ptr<BlitPass> blit_pass = cmd_buffer->CreateBlitPass();

    fml::ScopedCleanupClosure closure([&]() {
      blit_pass->EncodeCommands();
      if (!context.EnqueueCommandBuffer(std::move(cmd_buffer))) {
        VALIDATION_LOG << "Failed to submit glyph atlas command buffer";
      }
    });

    // ---------------------------------------------------------------------------
    // Step 4a: Draw new font-glyph pairs into the a host buffer and encode
    // the uploads into the blit pass.
    // ---------------------------------------------------------------------------
    absl::Status status = UpdateAtlasBitmap(
        *last_atlas, blit_pass, data_host_buffer, last_atlas->GetTexture(),
        new_glyphs, prepared_glyphs, 0, first_missing_index);
    if (!status.ok()) {
      VALIDATION_LOG << "Failed to update glyph atlas: " << status.message();
      ResetAtlasContext(atlas_context, type,
                        last_atlas->GetAtlasGeneration() + 1);
      return nullptr;
    }

    // If all glyphs fit, just return the old atlas.
    if (first_missing_index == new_glyphs.size()) {
      return last_atlas;
    }
  }

  // Growing the atlas below can fail. When it does, the atlas context is
  // restored to this state so that it keeps describing the texture of
  // |last_atlas|, which is still valid. Otherwise later frames would place new
  // glyphs on top of existing glyphs or outside of the texture. The glyphs
  // that couldn't be added are removed so that they are tried again on the
  // next frame instead of being skipped as placeholders.
  const ISize last_atlas_size = atlas_context->GetAtlasSize();
  const int64_t last_height_adjustment = atlas_context->GetHeightAdjustment();
  const std::shared_ptr<RectanglePacker> last_rect_packer =
      atlas_context->GetRectPacker();
  auto restore_atlas_context = [&]() {
    last_atlas->RemovePlaceholderGlyphs();
    atlas_context->UpdateRectPacker(last_rect_packer);
    atlas_context->UpdateGlyphAtlas(last_atlas, last_atlas_size,
                                    last_height_adjustment);
  };

  int64_t height_adjustment = atlas_context->GetAtlasSize().height;
  const int64_t max_texture_height =
      context.GetResourceAllocator()->GetMaxTextureSizeSupported().height;

  // IF the current atlas size is as big as it can get, then "GC" and create an
  // atlas with only the required glyphs. OpenGLES cannot reliably perform the
  // blit required here, as 1) it requires attaching textures as read and write
  // framebuffers which has substantially smaller size limits that max textures
  // and 2) is missing a GLES 2.0 implementation and cap check.
  bool blit_old_atlas = true;
  std::shared_ptr<GlyphAtlas> new_atlas = last_atlas;
  if (last_atlas->GetTexture() &&
      (atlas_context->GetAtlasSize().height >= max_texture_height ||
       context.GetBackendType() == Context::BackendType::kOpenGLES)) {
    blit_old_atlas = false;
    new_atlas = std::make_shared<GlyphAtlas>(
        type, /*initial_generation=*/last_atlas->GetAtlasGeneration() + 1);

    auto [update_glyphs, update_sizes, update_prepared] =
        CollectAndPrepareNewGlyphs(new_atlas, renderable_texts,
                                   /*prepare_masks=*/true,
                                   context.GetConcurrentWorkerTaskRunner(),
                                   context.GetConcurrentWorkerCount());
    new_glyphs = std::move(update_glyphs);
    glyph_sizes = std::move(update_sizes);
    prepared_glyphs = std::move(update_prepared);

    glyph_positions.clear();
    glyph_positions.reserve(new_glyphs.size());
    first_missing_index = 0;

    height_adjustment = 0;
    atlas_context->UpdateRectPacker(nullptr);
    atlas_context->UpdateGlyphAtlas(new_atlas, /*size=*/{0, 0},
                                    /*height_adjustment=*/0);
  }

  // A new glyph atlas must be created.
  absl::StatusOr<ISize> next_atlas_size =
      ComputeNextAtlasSize(atlas_context,        //
                           new_glyphs,           //
                           glyph_positions,      //
                           glyph_sizes,          //
                           first_missing_index,  //
                           max_texture_height,   //
                           type                  //
      );
  if (!next_atlas_size.ok()) {
    FML_DLOG(INFO) << "Failed to grow glyph atlas: "
                   << next_atlas_size.status().message();
    // Keep rendering from the last atlas. Glyphs that couldn't be added are
    // skipped.
    restore_atlas_context();
    return last_atlas;
  }
  const ISize atlas_size = next_atlas_size.value();
  atlas_context->UpdateGlyphAtlas(new_atlas, atlas_size, height_adjustment);
  FML_DCHECK(new_glyphs.size() == glyph_positions.size());

  TextureDescriptor descriptor;
  switch (type) {
    case GlyphAtlas::Type::kAlphaBitmap:
      descriptor.format =
          context.GetCapabilities()->GetDefaultGlyphAtlasFormat();
      break;
    case GlyphAtlas::Type::kColorBitmap:
      descriptor.format = PixelFormat::kR8G8B8A8UNormInt;
      break;
  }
  descriptor.size = atlas_size;
  descriptor.storage_mode = StorageMode::kDevicePrivate;
  descriptor.usage = TextureUsage::kShaderRead;
  std::shared_ptr<Texture> new_texture =
      atlas_context->TakePreallocatedTexture(descriptor.size,
                                             descriptor.format);
  if (!new_texture) {
    new_texture = context.GetResourceAllocator()->CreateTexture(descriptor);
  }
  if (!new_texture) {
    // Keep rendering from the last atlas. Glyphs that couldn't be added are
    // skipped.
    FML_DLOG(ERROR) << "Failed to allocate new glyph atlas.";
    restore_atlas_context();
    return last_atlas;
  }

  new_texture->SetLabel("GlyphAtlas");

  std::shared_ptr<CommandBuffer> cmd_buffer = context.CreateCommandBuffer();
  std::shared_ptr<BlitPass> blit_pass = cmd_buffer->CreateBlitPass();

  fml::ScopedCleanupClosure closure([&]() {
    blit_pass->EncodeCommands();
    if (!context.EnqueueCommandBuffer(std::move(cmd_buffer))) {
      VALIDATION_LOG << "Failed to submit glyph atlas command buffer";
    }
  });

  // Now append all remaining glyphs. This should never have any missing data...
  auto old_texture = new_atlas->GetTexture();
  new_atlas->SetTexture(std::move(new_texture));

  // ---------------------------------------------------------------------------
  // Step 3a: Record the positions in the glyph atlas of the newly added
  //          glyphs.
  // ---------------------------------------------------------------------------
  for (size_t i = first_missing_index; i < glyph_positions.size(); i++) {
    new_atlas->AddTypefaceGlyphPositionAndBounds(
        new_glyphs[i], glyph_positions[i], glyph_sizes[i]);
  }

  // ---------------------------------------------------------------------------
  // Step 4a: Draw new font-glyph pairs into the a host buffer and encode
  // the uploads into the blit pass.
  // ---------------------------------------------------------------------------
  absl::Status status = BulkUpdateAtlasBitmap(
      *new_atlas, blit_pass, data_host_buffer, new_atlas->GetTexture(),
      new_glyphs, prepared_glyphs, first_missing_index, new_glyphs.size());
  if (!status.ok()) {
    FML_DLOG(ERROR) << "Failed to populate glyph atlas: " << status.message();
    // Glyph positions have already been recorded in |new_atlas|, which may be
    // |last_atlas|, so neither atlas can be used anymore.
    ResetAtlasContext(atlas_context, type, new_atlas->GetAtlasGeneration() + 1);
    return nullptr;
  }

  // Blit the old texture to the top left of the new atlas.
  if (blit_old_atlas && old_texture) {
    blit_pass->AddCopy(old_texture, new_atlas->GetTexture(),
                       IRect::MakeSize(new_atlas->GetTexture()->GetSize()),
                       {0, 0});
  }

  // ---------------------------------------------------------------------------
  // Step 8b: Record the texture in the glyph atlas.
  // ---------------------------------------------------------------------------

  return new_atlas;
}

}  // namespace impeller
