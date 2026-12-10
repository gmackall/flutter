// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/typographer/backends/skia/startup_glyph_prewarmer.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <utility>

#include "flutter/fml/trace_event.h"
#include "impeller/typographer/backends/skia/typeface_skia.h"
#include "impeller/typographer/font_glyph_pair.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkFontTypes.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkSurfaceProps.h"
#include "third_party/skia/src/core/SkGlyph.h"        // nogncheck
#include "third_party/skia/src/core/SkStrike.h"       // nogncheck
#include "third_party/skia/src/core/SkStrikeSpec.h"   // nogncheck

namespace impeller {

namespace {

constexpr size_t kMaxQueuedLayoutRuns = 128;
constexpr size_t kMaxQueuedPaintItems = 128;

thread_local float g_current_paint_dpr = 0.0f;

struct QueuedLayoutRun {
  StartupGlyphPrewarmer::LayoutRun run;
  float device_pixel_ratio = 0.0f;
};

struct QueuedPaintItem {
  std::shared_ptr<TextFrame> text_frame;
  Matrix approx_transform;
};

struct PrewarmerState {
  std::atomic<bool> active{false};
  std::atomic<bool> abort_requested{true};
  std::mutex mutex;
  std::shared_ptr<fml::ConcurrentTaskRunner> task_runner;
  uint64_t generation = 0;
  bool worker_scheduled = false;
  std::vector<QueuedLayoutRun> layout_queue;
  std::vector<QueuedPaintItem> paint_queue;
};

PrewarmerState& GetState() {
  static PrewarmerState* state = new PrewarmerState();
  return *state;
}

SkFont MakeImpellerMaskSkFont(sk_sp<SkTypeface> typeface,
                              float point_size,
                              float scale_x,
                              float skew_x,
                              bool embolden,
                              Rational rounded_scale) {
  SkFont sk_font(std::move(typeface), point_size, scale_x, skew_x);
  sk_font.setEdging(SkFont::Edging::kAntiAlias);
  sk_font.setHinting(SkFontHinting::kSlight);
  sk_font.setEmbolden(embolden);
  sk_font.setSize(sk_font.getSize() * static_cast<Scalar>(rounded_scale));
  sk_font.setSubpixel(true);
  return sk_font;
}

SkPaint MakeImpellerMaskSkPaint() {
  SkPaint paint;
  paint.setColor(SK_ColorBLACK);
  paint.setBlendMode(SkBlendMode::kSrcOver);
  return paint;
}

Point SubpixelPositionToPoint(SubpixelPosition pos) {
  return Point((pos & 0xff) / 4.f, (pos >> 2 & 0xff) / 4.f);
}

void PrewarmLayoutRun(const QueuedLayoutRun& item,
                      const std::atomic<bool>& abort_requested) {
  const auto& run = item.run;
  if (!run.typeface || run.glyphs.empty() || item.device_pixel_ratio <= 0.0f) {
    return;
  }

  const Rational rounded_scale =
      TextFrame::RoundScaledFontSize(item.device_pixel_ratio);
  SkFont sk_font = MakeImpellerMaskSkFont(
      run.typeface, run.point_size, run.scale_x, run.skew_x, run.embolden,
      rounded_scale);
  SkPaint glyph_paint = MakeImpellerMaskSkPaint();
  if (SkStrikeSpec::ShouldDrawAsPath(glyph_paint, sk_font, SkMatrix::I())) {
    return;
  }

  SkStrikeSpec strike_spec = SkStrikeSpec::MakeMask(
      sk_font, glyph_paint, SkSurfaceProps(),
      SkScalerContextFlags::kFakeGammaAndBoostContrast, SkMatrix::I());
  sk_sp<SkStrike> strike = strike_spec.findOrCreateStrike();
  if (!strike) {
    return;
  }

  std::vector<SkGlyphID> sorted_glyphs = run.glyphs;
  std::sort(sorted_glyphs.begin(), sorted_glyphs.end());
  sorted_glyphs.erase(std::unique(sorted_glyphs.begin(), sorted_glyphs.end()),
                      sorted_glyphs.end());

  for (SkGlyphID gid : sorted_glyphs) {
    if (abort_requested.load(std::memory_order_acquire)) {
      return;
    }
    strike->lock();
    (void)strike->digestFor(skglyph::kDirectMaskCPU, SkPackedGlyphID(gid));
    strike->unlock();
  }
}

void PrewarmPaintItem(const QueuedPaintItem& item,
                      const std::atomic<bool>& abort_requested) {
  if (!item.text_frame || item.text_frame->HasColor()) {
    return;
  }

  const Scalar max_basis = item.approx_transform.GetMaxBasisLengthXY();
  if (max_basis <= 0.0f) {
    return;
  }
  const Rational rounded_scale = TextFrame::RoundScaledFontSize(max_basis);
  SkPaint glyph_paint = MakeImpellerMaskSkPaint();

  struct GlyphVariant {
    SkGlyphID gid;
    SubpixelPosition subpixel;
    bool operator<(const GlyphVariant& other) const {
      if (gid != other.gid) {
        return gid < other.gid;
      }
      return static_cast<uint8_t>(subpixel) <
             static_cast<uint8_t>(other.subpixel);
    }
    bool operator==(const GlyphVariant& other) const {
      return gid == other.gid && subpixel == other.subpixel;
    }
  };

  std::vector<GlyphVariant> variants;
  for (const auto& run : item.text_frame->GetRuns()) {
    if (abort_requested.load(std::memory_order_acquire)) {
      return;
    }
    const auto& font = run.GetFont();
    const auto& typeface_base = font.GetTypeface();
    if (!typeface_base) {
      continue;
    }
    const auto& metrics = font.GetMetrics();
    sk_sp<SkTypeface> sk_typeface =
        TypefaceSkia::Cast(*typeface_base).GetSkiaTypeface();
    if (!sk_typeface) {
      continue;
    }
    SkFont sk_font = MakeImpellerMaskSkFont(
        std::move(sk_typeface), metrics.point_size, metrics.scaleX,
        metrics.skewX, metrics.embolden, rounded_scale);
    if (SkStrikeSpec::ShouldDrawAsPath(glyph_paint, sk_font, SkMatrix::I())) {
      continue;
    }

    SkStrikeSpec strike_spec = SkStrikeSpec::MakeMask(
        sk_font, glyph_paint, SkSurfaceProps(),
        SkScalerContextFlags::kFakeGammaAndBoostContrast, SkMatrix::I());
    sk_sp<SkStrike> strike = strike_spec.findOrCreateStrike();
    if (!strike) {
      continue;
    }

    variants.clear();
    variants.reserve(run.GetGlyphPositions().size() * 2);
    const AxisAlignment alignment = font.GetAxisAlignment();
    for (const auto& glyph_pos : run.GetGlyphPositions()) {
      const SkGlyphID gid = glyph_pos.glyph.index;
      const SubpixelPosition subpixel = TextFrame::ComputeSubpixelPosition(
          glyph_pos, alignment, item.approx_transform);
      // Warm canonical (0,0) first so bounds lookup hits, then exact subpixel.
      variants.push_back(GlyphVariant{gid, SubpixelPosition::kSubpixel00});
      if (subpixel != SubpixelPosition::kSubpixel00) {
        variants.push_back(GlyphVariant{gid, subpixel});
      }
    }
    std::sort(variants.begin(), variants.end());
    variants.erase(std::unique(variants.begin(), variants.end()),
                   variants.end());

    const SkIPoint ignore_mask =
        strike->roundingSpec().ignorePositionFieldMask;
    const SkPoint half_freq = strike->roundingSpec().halfAxisSampleFreq;

    for (const auto& v : variants) {
      if (abort_requested.load(std::memory_order_acquire)) {
        return;
      }
      SkPackedGlyphID packed_id(v.gid);
      if (v.subpixel != SubpixelPosition::kSubpixel00) {
        Point sub = SubpixelPositionToPoint(v.subpixel);
        SkPoint mapped_sub =
            SkPoint::Make(sub.x + half_freq.x(), sub.y + half_freq.y());
        packed_id = SkPackedGlyphID{v.gid, mapped_sub, ignore_mask};
      }
      strike->lock();
      (void)strike->digestFor(skglyph::kDirectMaskCPU, packed_id);
      strike->unlock();
    }
  }
}

void DrainQueue(uint64_t expected_generation) {
  TRACE_EVENT0("impeller", "StartupGlyphPrewarmer::Drain");
  PrewarmerState& state = GetState();
  std::vector<QueuedLayoutRun> local_layout;
  std::vector<QueuedPaintItem> local_paint;

  while (true) {
    local_layout.clear();
    local_paint.clear();
    {
      std::scoped_lock lock(state.mutex);
      if (state.generation != expected_generation) {
        return;
      }
      if (state.abort_requested.load(std::memory_order_relaxed) ||
          (state.layout_queue.empty() && state.paint_queue.empty())) {
        state.worker_scheduled = false;
        return;
      }
      local_layout.swap(state.layout_queue);
      local_paint.swap(state.paint_queue);
    }

    for (const auto& item : local_layout) {
      if (state.abort_requested.load(std::memory_order_acquire)) {
        break;
      }
      PrewarmLayoutRun(item, state.abort_requested);
    }
    for (const auto& item : local_paint) {
      if (state.abort_requested.load(std::memory_order_acquire)) {
        break;
      }
      PrewarmPaintItem(item, state.abort_requested);
    }
  }
}

void StopAndClear() {
  PrewarmerState& state = GetState();
  if (!state.active.load(std::memory_order_relaxed) &&
      state.abort_requested.load(std::memory_order_relaxed)) {
    return;
  }
  state.abort_requested.store(true, std::memory_order_release);
  state.active.store(false, std::memory_order_release);
  std::scoped_lock lock(state.mutex);
  state.generation++;
  state.layout_queue.clear();
  state.paint_queue.clear();
  state.task_runner.reset();
}

}  // namespace

StartupGlyphPrewarmer::PaintScope::PaintScope(float device_pixel_ratio)
    : previous_dpr_(g_current_paint_dpr) {
  g_current_paint_dpr = device_pixel_ratio;
}

StartupGlyphPrewarmer::PaintScope::~PaintScope() {
  g_current_paint_dpr = previous_dpr_;
}

float StartupGlyphPrewarmer::CurrentPaintDevicePixelRatio() {
  return g_current_paint_dpr;
}

void StartupGlyphPrewarmer::BeginStartup(
    std::shared_ptr<fml::ConcurrentTaskRunner> task_runner) {
  if (!task_runner) {
    return;
  }
  PrewarmerState& state = GetState();
  std::scoped_lock lock(state.mutex);
  state.generation++;
  state.layout_queue.clear();
  state.paint_queue.clear();
  state.worker_scheduled = false;
  state.task_runner = std::move(task_runner);
  state.abort_requested.store(false, std::memory_order_release);
  state.active.store(true, std::memory_order_release);
}

void StartupGlyphPrewarmer::OnRasterCreateGlyphAtlas() {
  StopAndClear();
}

void StartupGlyphPrewarmer::OnShellDestroyed() {
  StopAndClear();
}

bool StartupGlyphPrewarmer::IsActive() {
  return GetState().active.load(std::memory_order_relaxed);
}

void StartupGlyphPrewarmer::EnqueueLayoutRuns(std::vector<LayoutRun> runs,
                                              float device_pixel_ratio) {
  if (runs.empty() || device_pixel_ratio <= 0.0f) {
    return;
  }
  PrewarmerState& state = GetState();
  if (!state.active.load(std::memory_order_acquire) ||
      state.abort_requested.load(std::memory_order_acquire)) {
    return;
  }

  std::shared_ptr<fml::ConcurrentTaskRunner> runner;
  uint64_t gen = 0;
  {
    std::scoped_lock lock(state.mutex);
    if (!state.active.load(std::memory_order_relaxed) ||
        state.abort_requested.load(std::memory_order_relaxed) ||
        !state.task_runner) {
      return;
    }
    for (auto& run : runs) {
      if (state.layout_queue.size() >= kMaxQueuedLayoutRuns) {
        break;
      }
      state.layout_queue.push_back(
          QueuedLayoutRun{std::move(run), device_pixel_ratio});
    }
    if (!state.worker_scheduled && !state.layout_queue.empty()) {
      state.worker_scheduled = true;
      runner = state.task_runner;
      gen = state.generation;
    }
  }
  if (runner) {
    runner->PostTask([gen]() { DrainQueue(gen); });
  }
}

void StartupGlyphPrewarmer::EnqueuePaintTextFrame(
    std::shared_ptr<TextFrame> text_frame,
    const Matrix& approx_transform) {
  if (!text_frame || text_frame->HasColor()) {
    return;
  }
  PrewarmerState& state = GetState();
  if (!state.active.load(std::memory_order_acquire) ||
      state.abort_requested.load(std::memory_order_acquire)) {
    return;
  }

  std::shared_ptr<fml::ConcurrentTaskRunner> runner;
  uint64_t gen = 0;
  {
    std::scoped_lock lock(state.mutex);
    if (!state.active.load(std::memory_order_relaxed) ||
        state.abort_requested.load(std::memory_order_relaxed) ||
        !state.task_runner ||
        state.paint_queue.size() >= kMaxQueuedPaintItems) {
      return;
    }
    state.paint_queue.push_back(
        QueuedPaintItem{std::move(text_frame), approx_transform});
    if (!state.worker_scheduled) {
      state.worker_scheduled = true;
      runner = state.task_runner;
      gen = state.generation;
    }
  }
  if (runner) {
    runner->PostTask([gen]() { DrainQueue(gen); });
  }
}

}  // namespace impeller
