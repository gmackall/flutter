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
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "third_party/abseil-cpp/absl/container/flat_hash_map.h"

#include "flutter/fml/build_config.h"
#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "fml/closure.h"

#if FML_OS_ANDROID
#include <pthread.h>
#include <sys/resource.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#endif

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
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkSize.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/core/SkSurfaceProps.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/src/core/SkFDot6.h"         // nogncheck
#include "third_party/skia/src/core/SkGlyph.h"         // nogncheck
#include "third_party/skia/src/core/SkMaskGamma.h"     // nogncheck
#include "third_party/skia/src/core/SkScalerContext.h" // nogncheck
#include "third_party/skia/src/core/SkStrike.h"        // nogncheck
#include "third_party/skia/src/core/SkStrikeSpec.h"    // nogncheck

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
  std::shared_ptr<const void> pixel_owner;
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

#if FML_OS_ANDROID
namespace {

template <typename D, typename S>
constexpr D SaturateCast(S s) {
  static_assert(std::is_integral_v<D>);
  const S hi = static_cast<S>(std::numeric_limits<D>::max());
  const S lo = static_cast<S>(std::numeric_limits<D>::min());
  s = s < hi ? s : hi;
  s = s > lo ? s : lo;
  return static_cast<D>(s);
}

struct PixelSlab {
  std::vector<uint8_t> data;
  size_t used = 0;
  explicit PixelSlab(size_t capacity) : data(capacity) {}
};

// Per-worker slab allocator producing stable pointers whose lifetime is shared
// with PreparedAtlasGlyph::pixel_owner until BulkUpdateAtlasBitmap finishes.
struct WorkerPixelArena {
  static constexpr size_t kDefaultSlabBytes = 65536u;
  std::shared_ptr<PixelSlab> current;

  std::pair<std::shared_ptr<const void>, uint8_t*> Alloc(size_t bytes) {
    if (!current || current->used + bytes > current->data.size()) {
      const size_t cap = std::max<size_t>(bytes, kDefaultSlabBytes);
      current = std::make_shared<PixelSlab>(cap);
    }
    uint8_t* ptr = current->data.data() + current->used;
    current->used += bytes;
    return {current, ptr};
  }
};

// Temporarily boosts a concurrent worker's nice value without touching CPU
// affinity masks (pinning away from efficiency cores starves 2-big-core SoCs).
class ScopedWorkerNiceBoost {
 public:
  ScopedWorkerNiceBoost() {
    errno = 0;
    int prev = getpriority(PRIO_PROCESS, 0);
    if (errno == 0 && prev > -5) {
      if (setpriority(PRIO_PROCESS, 0, -5) == 0) {
        prev_nice_ = prev;
        boosted_ = true;
      }
    }
  }
  ~ScopedWorkerNiceBoost() {
    if (boosted_) {
      setpriority(PRIO_PROCESS, 0, prev_nice_);
    }
  }

 private:
  int prev_nice_ = 0;
  bool boosted_ = false;
};

struct FontStreamEntry {
  SkTypefaceID typeface_id = 0;
  std::unique_ptr<SkStreamAsset> owned_stream;
  sk_sp<SkData> copied_data;
  const uint8_t* bytes = nullptr;
  size_t length = 0;
  int ttc_index = 0;
  std::vector<FT_Fixed> var_coords;
  bool has_variations = false;
  bool valid = false;
  uint64_t lru_tick = 0;
};

uint16_t ReadBE16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t ReadBE32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// Fast bounds-checked check for an OpenType 'fvar' table in raw font bytes.
// Avoids calling SkTypeface::getVariationDesignPosition() (which acquires
// Skia's global FreeType mutex and opens an extra Skia FT_Face via
// AutoFTAccess) on static non-variable fonts. Returns true conservatively on
// unrecognized or malformed headers so variable fonts are never misclassified.
bool FontMayHaveVariations(const uint8_t* bytes, size_t len, int ttc_index) {
  if (bytes == nullptr || len < 12u || ttc_index < 0) {
    return true;
  }
  const uint64_t len64 = static_cast<uint64_t>(len);
  uint64_t sfnt_offset = 0u;
  const uint32_t tag = ReadBE32(bytes);
  if (tag == 0x74746366u /* 'ttcf' */) {
    const uint32_t num_fonts = ReadBE32(bytes + 8u);
    const uint32_t idx = static_cast<uint32_t>(ttc_index);
    const uint64_t table_end = 12ULL + static_cast<uint64_t>(num_fonts) * 4ULL;
    if (idx >= num_fonts || len64 < table_end) {
      return true;
    }
    sfnt_offset = ReadBE32(bytes + 12u + static_cast<size_t>(idx) * 4u);
  } else if (ttc_index != 0) {
    return true;
  }
  if (sfnt_offset > len64 || len64 - sfnt_offset < 12ULL) {
    return true;
  }
  const size_t sfnt_off = static_cast<size_t>(sfnt_offset);
  const uint32_t sfnt_ver = ReadBE32(bytes + sfnt_off);
  if (sfnt_ver != 0x00010000u && sfnt_ver != 0x4F54544Fu /* 'OTTO' */ &&
      sfnt_ver != 0x74727565u /* 'true' */ &&
      sfnt_ver != 0x74797031u /* 'typ1' */) {
    return true;
  }
  const uint16_t num_tables = ReadBE16(bytes + sfnt_off + 4u);
  if (num_tables == 0u || num_tables > 1024u) {
    return true;
  }
  const uint64_t dir_bytes = 12ULL + static_cast<uint64_t>(num_tables) * 16ULL;
  if (len64 - sfnt_offset < dir_bytes) {
    return true;
  }
  const uint8_t* rec = bytes + sfnt_off + 12u;
  for (uint16_t i = 0; i < num_tables; ++i) {
    if (ReadBE32(rec + static_cast<size_t>(i) * 16u) ==
        0x66766172u /* 'fvar' */) {
      return true;
    }
  }
  return false;
}

std::shared_ptr<const FontStreamEntry> GetOrCreateFontStreamEntry(
    const sk_sp<SkTypeface>& typeface) {
  if (!typeface) {
    return nullptr;
  }
  const SkTypefaceID id = typeface->uniqueID();
  static std::mutex* cache_mutex = new std::mutex();
  static std::vector<std::shared_ptr<FontStreamEntry>>* cache =
      new std::vector<std::shared_ptr<FontStreamEntry>>();
  static uint64_t lru_clock = 0;
  constexpr size_t kMaxFontStreams = 32u;
  constexpr size_t kMaxCopiedStreamBytes = 4u * 1024u * 1024u;

  {
    std::scoped_lock lock(*cache_mutex);
    for (auto& entry : *cache) {
      if (entry->typeface_id == id) {
        entry->lru_tick = ++lru_clock;
        return entry->valid ? entry : nullptr;
      }
    }
  }

  auto entry = std::make_shared<FontStreamEntry>();
  entry->typeface_id = id;

  int ttc_index = 0;
  std::unique_ptr<SkStreamAsset> stream = typeface->openStream(&ttc_index);
  if (stream) {
    const size_t len = stream->getLength();
    if (len > 0) {
      const void* mem = stream->getMemoryBase();
      if (mem != nullptr) {
        entry->bytes = static_cast<const uint8_t*>(mem);
        entry->length = len;
        entry->owned_stream = std::move(stream);
      } else if (len <= kMaxCopiedStreamBytes) {
        sk_sp<SkData> data = SkData::MakeFromStream(stream.get(), len);
        if (data && data->size() == len) {
          entry->bytes = data->bytes();
          entry->length = data->size();
          entry->copied_data = std::move(data);
        }
      }
    }
  }

  if (entry->bytes != nullptr && entry->length > 0) {
    if (!FontMayHaveVariations(entry->bytes, entry->length, ttc_index)) {
      entry->ttc_index = ttc_index;
      entry->valid = true;
    } else {
      int axis_count = typeface->getVariationDesignPosition({});
      if (axis_count == 0) {
        entry->ttc_index = ttc_index;
        entry->valid = true;
      } else if (axis_count > 0) {
        std::vector<SkFontArguments::VariationPosition::Coordinate> coords(
            static_cast<size_t>(axis_count));
        if (typeface->getVariationDesignPosition(
                {coords.data(), coords.size()}) == axis_count) {
          entry->var_coords.resize(static_cast<size_t>(axis_count));
          for (int i = 0; i < axis_count; ++i) {
            entry->var_coords[i] = SkScalarToFixed(coords[i].value);
          }
          entry->has_variations = true;
          entry->ttc_index = ttc_index;
          entry->valid = true;
        }
      }
    }
  }

  {
    std::scoped_lock lock(*cache_mutex);
    for (auto& existing : *cache) {
      if (existing->typeface_id == id) {
        existing->lru_tick = ++lru_clock;
        return existing->valid ? existing : nullptr;
      }
    }
    entry->lru_tick = ++lru_clock;
    if (cache->size() >= kMaxFontStreams) {
      auto oldest = std::min_element(
          cache->begin(), cache->end(),
          [](const std::shared_ptr<FontStreamEntry>& a,
             const std::shared_ptr<FontStreamEntry>& b) {
            return a->lru_tick < b->lru_tick;
          });
      *oldest = entry;
    } else {
      cache->push_back(entry);
    }
  }
  return entry->valid ? entry : nullptr;
}

struct WorkerFTFaceSlot {
  SkTypefaceID typeface_id = 0;
  std::shared_ptr<const FontStreamEntry> stream;
  FT_Face face = nullptr;
  FT_F26Dot6 last_char_size = -1;
  bool eligible = false;
  uint64_t lru_tick = 0;
};

struct WorkerFTState {
  static constexpr size_t kMaxFaces = 16u;
  FT_Library lib = nullptr;
  std::vector<WorkerFTFaceSlot> faces;
  uint64_t lru_clock = 0;

  WorkerFTState() {
    if (FT_Init_FreeType(&lib) != 0) {
      lib = nullptr;
    }
    faces.reserve(kMaxFaces);
  }

  ~WorkerFTState() {
    for (auto& slot : faces) {
      if (slot.face != nullptr) {
        FT_Done_Face(slot.face);
        slot.face = nullptr;
      }
      slot.stream.reset();
    }
    faces.clear();
    if (lib != nullptr) {
      FT_Done_FreeType(lib);
      lib = nullptr;
    }
  }

  bool HasFace(SkTypefaceID typeface_id) const {
    for (const auto& slot : faces) {
      if (slot.typeface_id == typeface_id) {
        return true;
      }
    }
    return false;
  }

  FT_Face GetOrOpenFace(const std::shared_ptr<const FontStreamEntry>& entry,
                        FT_F26Dot6 char_size) {
    if (!lib || !entry || !entry->bytes || entry->length == 0 ||
        char_size <= 0) {
      return nullptr;
    }
    for (auto& slot : faces) {
      if (slot.typeface_id == entry->typeface_id) {
        slot.lru_tick = ++lru_clock;
        if (!slot.eligible || !slot.face) {
          return nullptr;
        }
        if (slot.last_char_size != char_size) {
          if (FT_Set_Char_Size(slot.face, char_size, char_size, 72, 72) != 0) {
            return nullptr;
          }
          FT_Set_Transform(slot.face, nullptr, nullptr);
          slot.last_char_size = char_size;
        }
        return slot.face;
      }
    }

    if (faces.size() >= kMaxFaces) {
      auto oldest = std::min_element(
          faces.begin(), faces.end(),
          [](const WorkerFTFaceSlot& a, const WorkerFTFaceSlot& b) {
            return a.lru_tick < b.lru_tick;
          });
      if (oldest->face != nullptr) {
        FT_Done_Face(oldest->face);
        oldest->face = nullptr;
      }
      oldest->stream.reset();
      *oldest = WorkerFTFaceSlot{};
      faces.erase(oldest);
    }

    WorkerFTFaceSlot slot;
    slot.typeface_id = entry->typeface_id;
    slot.stream = entry;
    slot.lru_tick = ++lru_clock;

    FT_Face raw_face = nullptr;
    if (FT_New_Memory_Face(lib, entry->bytes,
                           static_cast<FT_Long>(entry->length),
                           entry->ttc_index, &raw_face) == 0 &&
        raw_face != nullptr) {
      bool ok = FT_IS_SCALABLE(raw_face) && !FT_HAS_COLOR(raw_face);
      if (ok && FT_HAS_MULTIPLE_MASTERS(raw_face)) {
        if (!entry->has_variations || entry->var_coords.empty() ||
            FT_Set_Var_Design_Coordinates(
                raw_face, static_cast<FT_UInt>(entry->var_coords.size()),
                const_cast<FT_Fixed*>(entry->var_coords.data())) != 0) {
          ok = false;
        }
      }
      if (ok && FT_Set_Char_Size(raw_face, char_size, char_size, 72, 72) == 0) {
        FT_Set_Transform(raw_face, nullptr, nullptr);
        slot.face = raw_face;
        slot.last_char_size = char_size;
        slot.eligible = true;
      } else {
        FT_Done_Face(raw_face);
        slot.stream.reset();
      }
    } else {
      slot.stream.reset();
    }

    faces.push_back(std::move(slot));
    return faces.back().eligible ? faces.back().face : nullptr;
  }
};

pthread_once_t gWorkerFTKeyOnce = PTHREAD_ONCE_INIT;
pthread_key_t gWorkerFTKey;
bool gWorkerFTKeyReady = false;

void DestroyWorkerFTState(void* ptr) {
  delete static_cast<WorkerFTState*>(ptr);
}

void InitWorkerFTKey() {
  gWorkerFTKeyReady =
      (pthread_key_create(&gWorkerFTKey, DestroyWorkerFTState) == 0);
}

// Uses pthread_key_t (not C++ thread_local) to avoid __cxa_thread_atexit
// contending on Bionic's global g_dl_mutex during Android startup.
WorkerFTState* GetWorkerFTState() {
  pthread_once(&gWorkerFTKeyOnce, InitWorkerFTKey);
  if (!gWorkerFTKeyReady) {
    return nullptr;
  }
  auto* state = static_cast<WorkerFTState*>(pthread_getspecific(gWorkerFTKey));
  if (!state) {
    state = new WorkerFTState();
    if (pthread_setspecific(gWorkerFTKey, state) != 0) {
      delete state;
      return nullptr;
    }
  }
  return state;
}

}  // namespace
#endif  // FML_OS_ANDROID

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
    SkFont sk_font;
    SkPaint glyph_paint;
    std::vector<std::pair<size_t, size_t>> groups;
#if FML_OS_ANDROID
    std::shared_ptr<const FontStreamEntry> ft_stream;
    FT_F26Dot6 ft_char_size = 0;
    std::optional<SkMaskGamma::PreBlend> pre_blend;
    SkIPoint ignore_mask = {0, 0};
    SkPoint half_freq = {0, 0};
    bool direct_ft_eligible = false;
#endif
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

      DirectBatchPlan plan{
          b_idx, font_glyph_atlas,
          sk_typeface ? sk_typeface->uniqueID() : 0u, sk_font, glyph_paint,
          std::move(groups)};
#if FML_OS_ANDROID
      const float scaled_size = sk_font.getSize();
      if (!is_color_atlas && !metrics.embolden && metrics.scaleX == 1.0f &&
          metrics.skewX == 0.0f && std::isfinite(scaled_size) &&
          scaled_size >= 1.0f && sk_typeface != nullptr) {
        SkScalerContextRec rec;
        SkScalerContextEffects effects;
        SkScalerContext::MakeRecAndEffects(
            sk_font, glyph_paint, SkSurfaceProps(),
            SkScalerContextFlags::kFakeGammaAndBoostContrast, SkMatrix::I(),
            &rec, &effects);
        const bool rec_matches_direct_ft =
            effects.fPathEffect == nullptr && effects.fMaskFilter == nullptr &&
            rec.fMaskFormat == SkMask::kA8_Format &&
            rec.getHinting() == SkFontHinting::kSlight &&
            (rec.fFlags & SkScalerContext::kSubpixelPositioning_Flag) != 0 &&
            (rec.fFlags & (SkScalerContext::kEmbolden_Flag |
                           SkScalerContext::kForceAutohinting_Flag |
                           SkScalerContext::kEmbeddedBitmapText_Flag |
                           SkScalerContext::kFrameAndFill_Flag)) == 0;
        const FT_F26Dot6 ft_char_size = SkScalarToFDot6(scaled_size);
        if (rec_matches_direct_ft && ft_char_size > 0) {
          auto stream_entry = GetOrCreateFontStreamEntry(sk_typeface);
          if (stream_entry != nullptr) {
            SkGlyphPositionRoundingSpec rounding_spec(true,
                                                      SkAxisAlignment::kX);
            plan.ft_stream = std::move(stream_entry);
            plan.ft_char_size = ft_char_size;
            plan.pre_blend.emplace(SkScalerContext::GetMaskPreBlend(rec));
            plan.ignore_mask = rounding_spec.ignorePositionFieldMask;
            plan.half_freq = rounding_spec.halfAxisSampleFreq;
            plan.direct_ft_eligible = true;
          }
        }
      }
#endif
      direct_plans.push_back(std::move(plan));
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

  // Pure-Flutter zero-Skia-fork lock-free parallel FreeType A8 outline
  // rasterization on Android (per-worker pthread_key_t FT_Library + FT_Face
  // LRU, work-stealing across 1.raster + up to 3 concurrent workers), with
  // seamless SkStrike fallback for color/emoji/bitmap/stroked/emboldened fonts.
  std::vector<std::vector<uint8_t>> group_done(direct_plans.size());
  for (size_t p_idx = 0; p_idx < direct_plans.size(); ++p_idx) {
    group_done[p_idx].assign(direct_plans[p_idx].groups.size(), 0u);
  }

#if FML_OS_ANDROID
  struct DirectFTWorkSlice {
    size_t plan_index;
    size_t group_begin;
    size_t group_end;
    SkTypefaceID typeface_id;
  };
  struct TypefaceBucket {
    SkTypefaceID typeface_id = 0;
    size_t total_groups = 0;
    std::vector<DirectFTWorkSlice> slices;
  };

  constexpr size_t kMaxGroupsPerSlice = 4u;
  absl::flat_hash_map<SkTypefaceID, size_t> bucket_index;
  std::vector<TypefaceBucket> buckets;
  size_t total_ft_groups = 0u;
  for (size_t p_idx = 0; p_idx < direct_plans.size(); ++p_idx) {
    const auto& plan = direct_plans[p_idx];
    if (!plan.direct_ft_eligible) {
      continue;
    }
    const size_t ng = plan.groups.size();
    if (ng == 0u) {
      continue;
    }
    auto [it, inserted] =
        bucket_index.try_emplace(plan.typeface_id, buckets.size());
    if (inserted) {
      buckets.push_back(TypefaceBucket{plan.typeface_id, 0u, {}});
    }
    auto& bucket = buckets[it->second];
    bucket.total_groups += ng;
    total_ft_groups += ng;
    for (size_t g0 = 0; g0 < ng; g0 += kMaxGroupsPerSlice) {
      const size_t g1 = std::min(ng, g0 + kMaxGroupsPerSlice);
      bucket.slices.push_back(
          DirectFTWorkSlice{p_idx, g0, g1, plan.typeface_id});
    }
  }

  if (total_ft_groups > 0u) {
    std::sort(buckets.begin(), buckets.end(),
              [](const TypefaceBucket& a, const TypefaceBucket& b) {
                if (a.total_groups != b.total_groups) {
                  return a.total_groups > b.total_groups;
                }
                return a.typeface_id < b.typeface_id;
              });

    constexpr FT_Int32 kDirectFTLoadFlags =
        FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP |
        FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH;
    constexpr uint16_t kMaxDirectFTDim = 256u;
    constexpr int64_t kMaxOutlineCoord = (int64_t{1} << 22) - SK_FDot6One;

    auto rasterize_group = [&](WorkerFTState& ft, WorkerPixelArena& arena,
                               const DirectBatchPlan& plan,
                               size_t group_index) -> bool {
      const auto& batch = batches[plan.batch_index];
      const auto [idx, group_end] = plan.groups[group_index];
      const SkGlyphID gid = batch.items[idx].glyph_id;

      FT_Face face = ft.GetOrOpenFace(plan.ft_stream, plan.ft_char_size);
      if (!face) {
        return false;
      }
      if (FT_Load_Glyph(face, gid, kDirectFTLoadFlags) != 0) {
        return false;
      }
      if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
        return false;
      }

      FT_Outline* outline = &face->glyph->outline;
      SkRect sb = SkRect::MakeEmpty();
      SkRect raw_bounds = SkRect::MakeEmpty();
      FT_BBox bbox{};
      bool has_outline = false;
      if (outline->n_contours > 0 && outline->n_points > 0) {
        FT_Outline_Get_CBox(outline, &bbox);
        if (SkTFitsIn<SkFDot6>(bbox.xMin) && SkTFitsIn<SkFDot6>(bbox.xMax) &&
            SkTFitsIn<SkFDot6>(bbox.yMin) && SkTFitsIn<SkFDot6>(bbox.yMax) &&
            bbox.xMin < bbox.xMax && bbox.yMin < bbox.yMax) {
          raw_bounds = SkRect::MakeLTRB(
              SkFDot6ToScalar(bbox.xMin), -SkFDot6ToScalar(bbox.yMax),
              SkFDot6ToScalar(bbox.xMax), -SkFDot6ToScalar(bbox.yMin));
          SkRect rounded0 = raw_bounds;
          rounded0.roundOut(&rounded0);
          const int16_t l0 = SaturateCast<int16_t>(rounded0.fLeft);
          const int16_t t0 = SaturateCast<int16_t>(rounded0.fTop);
          const uint16_t w0 = SaturateCast<uint16_t>(rounded0.width());
          const uint16_t h0 = SaturateCast<uint16_t>(rounded0.height());
          if (w0 > kMaxDirectFTDim || h0 > kMaxDirectFTDim) {
            return false;
          }
          if (w0 > 0 && h0 > 0) {
            sb = SkRect::MakeXYWH(l0, t0, w0, h0);
            has_outline = true;
          }
        }
      }

      const int orig_outline_flags = outline->flags;
      int64_t applied_x = 0;
      int64_t applied_y = 0;

      for (size_t k = idx; k < group_end; ++k) {
        const auto& item = batch.items[k];
        const Scalar adjustment =
            (item.subpixel_glyph.subpixel_offset !=
             SubpixelPosition::kSubpixel00)
                ? 1.0f
                : 0.0f;
        glyph_sizes[item.new_glyph_index] = Rect::MakeLTRB(
            sb.fLeft - adjustment, sb.fTop, sb.fRight + adjustment, sb.fBottom);

        if (!has_outline) {
          continue;
        }

        SkFixed sub_x_fixed = 0;
        SkFixed sub_y_fixed = 0;
        if (item.subpixel_glyph.subpixel_offset !=
            SubpixelPosition::kSubpixel00) {
          Point sub =
              SubpixelPositionToPoint(item.subpixel_glyph.subpixel_offset);
          SkPoint mapped_sub = SkPoint::Make(sub.x + plan.half_freq.x(),
                                             sub.y + plan.half_freq.y());
          SkPackedGlyphID packed_id{gid, mapped_sub, plan.ignore_mask};
          sub_x_fixed = packed_id.getSubXFixed();
          sub_y_fixed = packed_id.getSubYFixed();
        }

        SkRect sub_bounds = raw_bounds.makeOffset(SkFixedToScalar(sub_x_fixed),
                                                  SkFixedToScalar(sub_y_fixed));
        sub_bounds.roundOut(&sub_bounds);
        const int16_t g_left = SaturateCast<int16_t>(sub_bounds.fLeft);
        const int16_t g_top = SaturateCast<int16_t>(sub_bounds.fTop);
        const uint16_t g_width = SaturateCast<uint16_t>(sub_bounds.width());
        const uint16_t g_height = SaturateCast<uint16_t>(sub_bounds.height());
        if (g_width == 0 || g_height == 0) {
          continue;
        }
        if (g_width > kMaxDirectFTDim || g_height > kMaxDirectFTDim) {
          for (size_t r = idx; r <= k; ++r) {
            prepared_glyphs[batch.items[r].new_glyph_index] =
                PreparedAtlasGlyph{};
          }
          return false;
        }

        const SkFDot6 dx = SkFixedToFDot6(sub_x_fixed);
        const SkFDot6 dy = -SkFixedToFDot6(sub_y_fixed);
        const int64_t x_min = bbox.xMin;
        const int64_t x_max = bbox.xMax;
        const int64_t y_min = bbox.yMin;
        const int64_t y_max = bbox.yMax;
        const size_t row_bytes = static_cast<size_t>(g_width);
        const size_t img_bytes = row_bytes * static_cast<size_t>(g_height);
        auto [owner, dst_buf] = arena.Alloc(img_bytes);
        std::memset(dst_buf, 0, img_bytes);

        if (SkTFitsIn<SkFDot6>(x_min + dx) && SkTFitsIn<SkFDot6>(x_max + dx) &&
            SkTFitsIn<SkFDot6>(y_min + dy) && SkTFitsIn<SkFDot6>(y_max + dy)) {
          const int64_t x_shift =
              int64_t{dx} - int64_t{g_left} * SK_FDot6One;
          const int64_t y_shift =
              int64_t{dy} + (int64_t{g_top} + g_height) * SK_FDot6One;
          const int64_t tx_min = x_min + x_shift;
          const int64_t tx_max = x_max + x_shift;
          const int64_t ty_min = y_min + y_shift;
          const int64_t ty_max = y_max + y_shift;
          const int64_t target_w = int64_t{g_width} * SK_FDot6One;
          const int64_t target_h = int64_t{g_height} * SK_FDot6One;
          if (!(tx_max <= 0 || tx_min >= target_w || ty_max <= 0 ||
                ty_min >= target_h) &&
              !(tx_min < -kMaxOutlineCoord || tx_max > kMaxOutlineCoord ||
                ty_min < -kMaxOutlineCoord || ty_max > kMaxOutlineCoord)) {
            outline->flags = orig_outline_flags;
            if (tx_min < 0 || ty_min < 0 || tx_max > target_w ||
                ty_max > target_h) {
              outline->flags &= ~FT_OUTLINE_HIGH_PRECISION;
            }
            FT_Outline_Translate(outline,
                                 static_cast<FT_Pos>(x_shift - applied_x),
                                 static_cast<FT_Pos>(y_shift - applied_y));
            applied_x = x_shift;
            applied_y = y_shift;

            FT_Bitmap target{};
            target.width = g_width;
            target.rows = g_height;
            target.pitch = static_cast<int>(row_bytes);
            target.buffer = dst_buf;
            target.pixel_mode = FT_PIXEL_MODE_GRAY;
            target.num_grays = 256;
            if (FT_Outline_Get_Bitmap(ft.lib, outline, &target) != 0) {
              for (size_t r = idx; r <= k; ++r) {
                prepared_glyphs[batch.items[r].new_glyph_index] =
                    PreparedAtlasGlyph{};
              }
              return false;
            }

            if (plan.pre_blend.has_value() && plan.pre_blend->isApplicable()) {
              const uint8_t* lut = plan.pre_blend->fG.get();
              for (size_t p = 0; p < img_bytes; ++p) {
                dst_buf[p] = lut[dst_buf[p]];
              }
            }
          }
        }

        prepared_glyphs[item.new_glyph_index] = PreparedAtlasGlyph{
            /*strike=*/nullptr,
            /*pixel_owner=*/std::move(owner),
            /*pixels=*/dst_buf,
            g_left,
            g_top,
            g_width,
            g_height,
            static_cast<uint32_t>(row_bytes),
            plan.half_freq,
            /*bpp=*/1u,
            /*is_direct=*/true};
      }
      return true;
    };

    auto run_slice = [&](WorkerFTState& ft, WorkerPixelArena& arena,
                         const DirectFTWorkSlice& sl) {
      const auto& plan = direct_plans[sl.plan_index];
      for (size_t gi = sl.group_begin; gi < sl.group_end; ++gi) {
        if (rasterize_group(ft, arena, plan, gi)) {
          group_done[sl.plan_index][gi] = 1u;
        }
      }
    };

    // Cost-aware whole-typeface LPT bin-packing across 1.raster + up to 3
    // helpers. Each cold FT_Face open runs FreeType's auto-hinter style
    // coverage scan (~16 glyph-equivalents), so keeping each typeface intact
    // on one lane eliminates redundant cold opens while parallelizing across
    // distinct typefaces; giant single typefaces split only when their work
    // outweighs the extra face open.
    constexpr size_t kMaxLanes = 4u;
    constexpr size_t kOpenFaceCost = 16u;
    constexpr size_t kMinGroupsToSplitTf = 32u;
    constexpr size_t kMinGroupsPerSplitChunk = 20u;

    size_t useful_lanes = 0u;
    for (const auto& bucket : buckets) {
      if (bucket.total_groups >= kMinGroupsToSplitTf) {
        useful_lanes += std::max<size_t>(
            1u, bucket.total_groups / kMinGroupsPerSplitChunk);
      } else {
        useful_lanes += 1u;
      }
    }

    size_t target_lanes = 1u;
    if (worker_runner != nullptr && worker_count > 1u && useful_lanes >= 2u &&
        (buckets.size() >= 2u || total_ft_groups >= kMinGroupsToSplitTf)) {
      const size_t max_lanes = std::min<size_t>(worker_count, kMaxLanes);
      target_lanes = std::min<size_t>(max_lanes, useful_lanes);
    }

    std::vector<DirectFTWorkSlice> lane_slices[kMaxLanes];
    size_t lane_load[kMaxLanes] = {};
    if (target_lanes > 1u) {
      size_t total_cost = 0u;
      for (const auto& bucket : buckets) {
        total_cost += kOpenFaceCost + bucket.total_groups;
      }
      const size_t avg_lane_cost =
          std::max<size_t>(1u, (total_cost + target_lanes - 1u) / target_lanes);

      for (const auto& bucket : buckets) {
        const size_t whole_cost = kOpenFaceCost + bucket.total_groups;
        if (bucket.total_groups >= kMinGroupsToSplitTf &&
            bucket.slices.size() >= 2u &&
            whole_cost > (avg_lane_cost * 5u) / 4u) {
          const size_t denom =
              std::max<size_t>(avg_lane_cost, kMinGroupsPerSplitChunk);
          const size_t desired_k =
              std::max<size_t>(2u, (bucket.total_groups + denom - 1u) / denom);
          const size_t split_k =
              std::min<size_t>({target_lanes, bucket.slices.size(), desired_k});
          size_t order[kMaxLanes] = {0u, 1u, 2u, 3u};
          std::sort(order, order + target_lanes, [&](size_t a, size_t b) {
            return lane_load[a] < lane_load[b];
          });
          const size_t ns = bucket.slices.size();
          for (size_t c = 0; c < split_k; ++c) {
            const size_t s0 = (ns * c) / split_k;
            const size_t s1 = (ns * (c + 1u)) / split_k;
            if (s0 >= s1) {
              continue;
            }
            const size_t dst_lane = order[c];
            size_t chunk_groups = 0u;
            for (size_t si = s0; si < s1; ++si) {
              lane_slices[dst_lane].push_back(bucket.slices[si]);
              chunk_groups +=
                  bucket.slices[si].group_end - bucket.slices[si].group_begin;
            }
            lane_load[dst_lane] += kOpenFaceCost + chunk_groups;
          }
        } else {
          size_t best_lane = 0u;
          for (size_t l = 1u; l < target_lanes; ++l) {
            if (lane_load[l] < lane_load[best_lane]) {
              best_lane = l;
            }
          }
          for (const auto& sl : bucket.slices) {
            lane_slices[best_lane].push_back(sl);
          }
          lane_load[best_lane] += whole_cost;
        }
      }
    }

    // Compact non-empty lanes into a flat slice array for lock-free stealing.
    std::vector<DirectFTWorkSlice> all_slices;
    uint32_t lane_begin[kMaxLanes] = {};
    uint32_t lane_end[kMaxLanes] = {};
    size_t lane_count = 0u;
    if (target_lanes > 1u) {
      for (size_t l = 0; l < target_lanes; ++l) {
        if (lane_slices[l].empty()) {
          continue;
        }
        lane_begin[lane_count] = static_cast<uint32_t>(all_slices.size());
        all_slices.insert(all_slices.end(), lane_slices[l].begin(),
                          lane_slices[l].end());
        lane_end[lane_count] = static_cast<uint32_t>(all_slices.size());
        ++lane_count;
      }
    }

    if (lane_count > 1u) {
      constexpr uint32_t kCancelledBit = 0x80000000u;
      constexpr uint32_t kCountMask = 0x7fffffffu;
      const size_t helper_count = lane_count - 1u;

      struct DirectFTDispatchState {
        std::atomic<uint64_t> lane_ranges[kMaxLanes];
        std::atomic<uint8_t> lane_started[kMaxLanes];
        std::atomic<size_t> completed_slices{0u};
        std::atomic<uint32_t> active_gate{0u};
        fml::ManualResetWaitableEvent work_done;
        fml::ManualResetWaitableEvent active_drained;
        size_t total_slices = 0u;
        size_t lane_count = 1u;
        std::function<void(size_t, bool)> run_lane;

        int32_t ClaimFront(size_t lane) {
          uint64_t cur = lane_ranges[lane].load(std::memory_order_relaxed);
          while (true) {
            const uint32_t front = static_cast<uint32_t>(cur >> 32);
            const uint32_t back = static_cast<uint32_t>(cur & 0xFFFFFFFFu);
            if (front >= back) {
              return -1;
            }
            const uint64_t next =
                (static_cast<uint64_t>(front + 1u) << 32) | back;
            if (lane_ranges[lane].compare_exchange_weak(
                    cur, next, std::memory_order_acq_rel,
                    std::memory_order_relaxed)) {
              return static_cast<int32_t>(front);
            }
          }
        }

        int32_t ClaimBack(size_t lane) {
          uint64_t cur = lane_ranges[lane].load(std::memory_order_relaxed);
          while (true) {
            const uint32_t front = static_cast<uint32_t>(cur >> 32);
            const uint32_t back = static_cast<uint32_t>(cur & 0xFFFFFFFFu);
            if (front >= back) {
              return -1;
            }
            const uint64_t next =
                (static_cast<uint64_t>(front) << 32) | (back - 1u);
            if (lane_ranges[lane].compare_exchange_weak(
                    cur, next, std::memory_order_acq_rel,
                    std::memory_order_relaxed)) {
              return static_cast<int32_t>(back - 1u);
            }
          }
        }
      };

      auto dispatch = std::make_shared<DirectFTDispatchState>();
      dispatch->total_slices = all_slices.size();
      dispatch->lane_count = lane_count;
      for (size_t l = 0; l < kMaxLanes; ++l) {
        dispatch->lane_ranges[l].store(
            (l < lane_count)
                ? ((static_cast<uint64_t>(lane_begin[l]) << 32) | lane_end[l])
                : 0u,
            std::memory_order_relaxed);
        dispatch->lane_started[l].store(0u, std::memory_order_relaxed);
      }

      dispatch->run_lane = [&](size_t home_lane, bool is_helper) {
        TRACE_EVENT0("impeller",
                     is_helper ? "DirectFTRasterizeShard"
                               : "DirectFTRasterizeMain");
        dispatch->lane_started[home_lane].store(1u, std::memory_order_release);
        std::optional<ScopedWorkerNiceBoost> nice_boost;
        if (is_helper) {
          nice_boost.emplace();
        }
        WorkerFTState* ft = GetWorkerFTState();
        WorkerPixelArena arena;
        auto execute_one = [&](int32_t si) {
          if (ft && ft->lib) {
            run_slice(*ft, arena, all_slices[static_cast<size_t>(si)]);
          }
          if (dispatch->completed_slices.fetch_add(1u,
                                                   std::memory_order_acq_rel) +
                  1u ==
              dispatch->total_slices) {
            dispatch->work_done.Signal();
          }
        };
        // 1. Drain own typeface-affine home lane from front.
        while (true) {
          const int32_t si = dispatch->ClaimFront(home_lane);
          if (si < 0) {
            break;
          }
          execute_one(si);
        }
        // 2. Work-steal from the back of other lanes: always rescue unstarted
        //    lanes (so delayed helpers never stall 1.raster), or steal from
        //    active lanes when we already hold the face or >=4 slices remain
        //    (avoiding paying a cold FT_Face open just to steal <16 glyphs).
        for (size_t off = 1u; off < dispatch->lane_count; ++off) {
          const size_t victim = (home_lane + off) % dispatch->lane_count;
          while (true) {
            const uint64_t cur =
                dispatch->lane_ranges[victim].load(std::memory_order_acquire);
            const uint32_t front = static_cast<uint32_t>(cur >> 32);
            const uint32_t back = static_cast<uint32_t>(cur & 0xFFFFFFFFu);
            if (front >= back) {
              break;
            }
            const bool victim_started =
                dispatch->lane_started[victim].load(
                    std::memory_order_acquire) != 0u;
            const bool has_warm_face =
                (ft != nullptr) &&
                ft->HasFace(all_slices[back - 1u].typeface_id);
            if (victim_started && !has_warm_face && (back - front) < 4u) {
              break;
            }
            const int32_t si = dispatch->ClaimBack(victim);
            if (si < 0) {
              break;
            }
            execute_one(si);
          }
        }
      };

      for (size_t h = 0; h < helper_count; ++h) {
        const size_t helper_lane = 1u + h;
        worker_runner->PostTask([dispatch, helper_lane]() {
          uint32_t cur = dispatch->active_gate.load(std::memory_order_acquire);
          while (true) {
            if (cur & kCancelledBit) {
              return;
            }
            if (dispatch->active_gate.compare_exchange_weak(
                    cur, cur + 1u, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
              break;
            }
          }
          dispatch->run_lane(helper_lane, /*is_helper=*/true);
          const uint32_t prev =
              dispatch->active_gate.fetch_sub(1u, std::memory_order_acq_rel);
          if ((prev & kCancelledBit) && ((prev & kCountMask) == 1u)) {
            dispatch->active_drained.Signal();
          }
        });
      }
      dispatch->run_lane(/*home_lane=*/0u, /*is_helper=*/false);
      if (dispatch->completed_slices.load(std::memory_order_acquire) <
          dispatch->total_slices) {
        dispatch->work_done.Wait();
      }
      const uint32_t prev = dispatch->active_gate.fetch_or(
          kCancelledBit, std::memory_order_acq_rel);
      if ((prev & kCountMask) > 0u) {
        dispatch->active_drained.Wait();
      }
      dispatch->run_lane = nullptr;
    } else {
      TRACE_EVENT0("impeller", "DirectFTRasterizeMain");
      WorkerFTState* ft = GetWorkerFTState();
      if (ft && ft->lib) {
        WorkerPixelArena arena;
        for (const auto& bucket : buckets) {
          for (const auto& sl : bucket.slices) {
            run_slice(*ft, arena, sl);
          }
        }
      }
    }

    // Commit glyph bounds into FontGlyphAtlas on the raster thread.
    for (size_t p_idx = 0; p_idx < direct_plans.size(); ++p_idx) {
      const auto& plan = direct_plans[p_idx];
      if (!plan.direct_ft_eligible) {
        continue;
      }
      const auto& batch = batches[plan.batch_index];
      for (size_t g_idx = 0; g_idx < plan.groups.size(); ++g_idx) {
        if (!group_done[p_idx][g_idx]) {
          continue;
        }
        const auto [idx, group_end] = plan.groups[g_idx];
        for (size_t k = idx; k < group_end; ++k) {
          const auto& item = batch.items[k];
          plan.font_glyph_atlas->AppendGlyph(
              item.subpixel_glyph,
              FrameBounds{Rect::MakeLTRB(0, 0, 0, 0),
                          glyph_sizes[item.new_glyph_index],
                          /*placeholder=*/true});
        }
      }
    }
  }
#endif  // FML_OS_ANDROID

  // Pure-Flutter single-strike zero-copy fallback for color/emoji/emboldened/
  // skewed/non-outline glyphs (and non-Android platforms).
  for (size_t p_idx = 0; p_idx < direct_plans.size(); ++p_idx) {
    const auto& plan = direct_plans[p_idx];
    bool any_remaining = false;
    for (uint8_t done : group_done[p_idx]) {
      if (!done) {
        any_remaining = true;
        break;
      }
    }
    if (!any_remaining) {
      continue;
    }

    const auto& batch = batches[plan.batch_index];
    SkStrikeSpec strike_spec = SkStrikeSpec::MakeMask(
        plan.sk_font, plan.glyph_paint, SkSurfaceProps(),
        SkScalerContextFlags::kFakeGammaAndBoostContrast, SkMatrix::I());
    sk_sp<SkStrike> strike = strike_spec.findOrCreateStrike();
    const SkIPoint ignore_mask =
        strike->roundingSpec().ignorePositionFieldMask;
    const SkPoint half_freq = strike->roundingSpec().halfAxisSampleFreq;

    strike->lock();
    for (size_t g_idx = 0; g_idx < plan.groups.size(); ++g_idx) {
      if (group_done[p_idx][g_idx]) {
        continue;
      }
      const auto [idx, group_end] = plan.groups[g_idx];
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
                /*pixel_owner=*/nullptr,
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
                  /*pixel_owner=*/nullptr,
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
