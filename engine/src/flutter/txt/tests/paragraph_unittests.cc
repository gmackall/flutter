// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>
#include "display_list/dl_color.h"
#include "display_list/dl_paint.h"
#include "display_list/dl_tile_mode.h"
#include "display_list/effects/dl_color_source.h"
#include "display_list/utils/dl_receiver_utils.h"
#include "gtest/gtest.h"
#include "include/core/SkScalar.h"
#include "runtime/test_font_data.h"
#include "skia/paragraph_builder_skia.h"
#include "testing/canvas_test.h"
#include "testing/testing.h"
#include "third_party/skia/modules/skshaper/include/SkShaper_harfbuzz.h"
#include "third_party/skia/modules/skunicode/include/SkUnicode_icu.h"
#include "txt/platform.h"

namespace flutter {
namespace testing {

[[maybe_unused]]
static const std::string kEmojiFontFile =
#if FML_OS_MACOSX
    "Apple Color Emoji.ttc";
#else
    "NotoColorEmoji.ttf";
#endif

[[maybe_unused]]
static const std::string kEmojiFontName =
#if FML_OS_MACOSX
    "Apple Color Emoji";
#else
    "Noto Color Emoji";
#endif

//------------------------------------------------------------------------------
/// @brief      A custom |DlOpReceiver| that records some |DlOps| it receives.
class DlOpRecorder final : public virtual DlOpReceiver,
                           private IgnoreAttributeDispatchHelper,
                           private IgnoreClipDispatchHelper,
                           private IgnoreDrawDispatchHelper,
                           private IgnoreTransformDispatchHelper {
 public:
  int lineCount() const { return lines_.size(); }
  int dashedLineCount() const { return dashed_lines_.size(); }
  int rectCount() const { return rects_.size(); }
  int pathCount() const { return paths_.size(); }
  int textFrameCount() const { return text_frames_.size(); }
  int blobCount() const { return blobs_.size(); }

 private:
  void drawLine(const DlPoint& p0, const DlPoint& p1) override {
    lines_.emplace_back(p0, p1);
  }

  void drawDashedLine(const DlPoint& p0,
                      const DlPoint& p1,
                      DlScalar on_length,
                      DlScalar off_length) override {
    dashed_lines_.emplace_back(p0, p1, DlPoint(on_length, off_length));
  }

  void drawText(const std::shared_ptr<DlText>& text,
                SkScalar x,
                SkScalar y) override {
    auto blob = text->GetTextBlob();
    if (blob) {
      blobs_.push_back(sk_ref_sp(blob));
    } else {
      auto frame = text->GetTextFrame();
      FML_CHECK(frame);
      text_frames_.push_back(frame);
    }
  }

  void drawRect(const DlRect& rect) override { rects_.push_back(rect); }

  void drawPath(const DlPath& path) override { paths_.push_back(path); }

  std::vector<std::shared_ptr<impeller::TextFrame>> text_frames_;
  std::vector<sk_sp<SkTextBlob>> blobs_;
  std::vector<std::pair<DlPoint, DlPoint>> lines_;
  std::vector<std::tuple<DlPoint, DlPoint, DlPoint>> dashed_lines_;
  std::vector<DlRect> rects_;
  std::vector<DlPath> paths_;
};

template <typename T>
class PainterTestBase : public CanvasTestBase<T> {
 public:
  PainterTestBase() = default;

  void PretendImpellerIsEnabled(bool impeller) { impeller_ = impeller; }

 protected:
  txt::TextStyle makeDecoratedStyle(txt::TextDecorationStyle style) {
    auto t_style = txt::TextStyle();
    t_style.color = SK_ColorBLACK;  // default
    t_style.font_weight = txt::FontWeight::normal;
    t_style.font_size = 14;  // default
    t_style.decoration = txt::TextDecoration::kUnderline;
    t_style.decoration_style = style;
    t_style.decoration_color = SK_ColorBLACK;
    t_style.font_families.push_back("ahem");
    return t_style;
  }

  txt::TextStyle makeEmoji() {
    auto t_style = txt::TextStyle();
    t_style.color = SK_ColorBLACK;  // default
    t_style.font_weight = txt::FontWeight::normal;
    t_style.font_size = 14;  // default
    t_style.font_families.push_back(kEmojiFontName);
    return t_style;
  }

  txt::TextStyle makeStyle() {
    auto t_style = txt::TextStyle();
    t_style.color = SK_ColorBLACK;  // default
    t_style.font_weight = txt::FontWeight::normal;
    t_style.font_size = 14;  // default
    t_style.font_families.push_back("ahem");
    return t_style;
  }

  sk_sp<DisplayList> drawText(const txt::TextStyle& style,
                              const std::u16string& text) const {
    auto pb_skia = makeParagraphBuilder();
    pb_skia.PushStyle(style);
    pb_skia.AddText(text);
    pb_skia.Pop();

    auto builder = DisplayListBuilder();
    auto paragraph = pb_skia.Build();
    paragraph->Layout(10000);
    paragraph->Paint(&builder, 0, 0);

    return builder.Build();
  }

  sk_sp<DisplayList> draw(const txt::TextStyle& style) const {
    auto pb_skia = makeParagraphBuilder();
    pb_skia.PushStyle(style);
    pb_skia.AddText(u"Hello World!");
    pb_skia.Pop();

    auto builder = DisplayListBuilder();
    auto paragraph = pb_skia.Build();
    paragraph->Layout(10000);
    paragraph->Paint(&builder, 0, 0);

    return builder.Build();
  }

  txt::ParagraphBuilderSkia makeParagraphBuilder(
      txt::TextDirection direction = txt::TextDirection::ltr) const {
    auto p_style = txt::ParagraphStyle();
    p_style.text_direction = direction;
    auto f_collection = makeFontCollection();
    return txt::ParagraphBuilderSkia(p_style, f_collection, impeller_);
  }

 private:
  std::shared_ptr<txt::FontCollection> makeFontCollection() const {
    auto f_collection = std::make_shared<txt::FontCollection>();
    auto font_provider = std::make_unique<txt::TypefaceFontAssetProvider>();
    for (auto& font : GetTestFontData()) {
      font_provider->RegisterTypeface(font);
    }
    // Load emoji font.
    {
      auto c_font_fixture = std::string(kEmojiFontFile);
      auto mapping =
          flutter::testing::OpenFixtureAsSkData(c_font_fixture.c_str());
      auto typeface = txt::GetDefaultFontManager()->makeFromData(mapping);
      font_provider->RegisterTypeface(typeface);
    }

    auto manager = sk_make_sp<txt::AssetFontManager>(std::move(font_provider));
    f_collection->SetAssetFontManager(manager);
    return f_collection;
  }

  bool impeller_ = false;
};

using PainterTest = PainterTestBase<::testing::Test>;

TEST_F(PainterTest, DrawsSolidLineSkia) {
  PretendImpellerIsEnabled(false);

  auto recorder = DlOpRecorder();
  draw(makeDecoratedStyle(txt::TextDecorationStyle::kSolid))
      ->Dispatch(recorder);

  // Skia may draw a solid underline as a filled rectangle:
  // https://skia.googlesource.com/skia/+/refs/heads/main/modules/skparagraph/src/Decorations.cpp#91
  EXPECT_EQ(recorder.rectCount(), 1);
}

TEST_F(PainterTest, DrawDashedLineSkia) {
  PretendImpellerIsEnabled(false);

  auto recorder = DlOpRecorder();
  draw(makeDecoratedStyle(txt::TextDecorationStyle::kDashed))
      ->Dispatch(recorder);

  // Skia draws a dashed underline as a filled rectangle with a path effect.
  EXPECT_EQ(recorder.lineCount(), 0);
  EXPECT_EQ(recorder.dashedLineCount(), 1);
}

#ifdef IMPELLER_SUPPORTS_RENDERING
TEST_F(PainterTest, DrawsSolidLineImpeller) {
  PretendImpellerIsEnabled(true);

  auto recorder = DlOpRecorder();
  draw(makeDecoratedStyle(txt::TextDecorationStyle::kSolid))
      ->Dispatch(recorder);

  // Skia may draw a solid underline as a filled rectangle:
  // https://skia.googlesource.com/skia/+/refs/heads/main/modules/skparagraph/src/Decorations.cpp#91
  EXPECT_EQ(recorder.rectCount(), 1);
}

TEST_F(PainterTest, DrawDashedLineImpeller) {
  PretendImpellerIsEnabled(true);

  auto recorder = DlOpRecorder();
  draw(makeDecoratedStyle(txt::TextDecorationStyle::kDashed))
      ->Dispatch(recorder);

  // Impeller draws a dashed underline as a path.
  EXPECT_EQ(recorder.pathCount(), 0);
  EXPECT_EQ(recorder.dashedLineCount(), 1);
}

TEST_F(PainterTest, DrawTextImpeller) {
  PretendImpellerIsEnabled(true);

  auto recorder = DlOpRecorder();
  draw(makeStyle())->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 1);
  EXPECT_EQ(recorder.blobCount(), 0);
}

TEST_F(PainterTest, DrawStrokedTextImpeller) {
  PretendImpellerIsEnabled(true);

  auto style = makeStyle();
  // What is your shtyle?
  DlPaint foreground;
  foreground.setDrawStyle(DlDrawStyle::kStroke);
  style.foreground = foreground;

  auto recorder = DlOpRecorder();
  draw(style)->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 1);
  EXPECT_EQ(recorder.blobCount(), 0);
  EXPECT_EQ(recorder.pathCount(), 0);
}

TEST_F(PainterTest, DrawStrokedTextWithLargeWidthImpeller) {
  PretendImpellerIsEnabled(true);

  auto style = makeStyle();
  DlPaint foreground;
  foreground.setDrawStyle(DlDrawStyle::kStroke);
  foreground.setStrokeWidth(10);
  style.foreground = foreground;

  auto recorder = DlOpRecorder();
  draw(style)->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 0);
  EXPECT_EQ(recorder.blobCount(), 0);
  EXPECT_EQ(recorder.pathCount(), 1);
}

TEST_F(PainterTest, DrawTextWithGradientImpeller) {
  PretendImpellerIsEnabled(true);

  auto style = makeStyle();
  // how do you like my shtyle?
  DlPaint foreground;
  std::vector<DlColor> colors = {DlColor::kRed(), DlColor::kCyan()};
  std::vector<float> stops = {0.0, 1.0};
  foreground.setColorSource(DlColorSource::MakeLinear(
      DlPoint(0, 0), DlPoint(100, 100), 2, colors.data(), stops.data(),
      DlTileMode::kClamp));
  style.foreground = foreground;

  auto recorder = DlOpRecorder();
  draw(style)->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 0);
  EXPECT_EQ(recorder.blobCount(), 0);
  EXPECT_EQ(recorder.pathCount(), 1);
}

TEST_F(PainterTest, DrawEmojiTextWithGradientImpeller) {
  PretendImpellerIsEnabled(true);

  auto style = makeEmoji();
  // how do you like my shtyle?
  DlPaint foreground;
  std::vector<DlColor> colors = {DlColor::kRed(), DlColor::kCyan()};
  std::vector<float> stops = {0.0, 1.0};
  foreground.setColorSource(DlColorSource::MakeLinear(
      DlPoint(0, 0), DlPoint(100, 100), 2, colors.data(), stops.data(),
      DlTileMode::kClamp));
  style.foreground = foreground;

  auto recorder = DlOpRecorder();
  drawText(style, u"😀 😃 😄 😁 😆 😅 😂 🤣 🥲 😊")->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 1);
  EXPECT_EQ(recorder.blobCount(), 0);
  EXPECT_EQ(recorder.pathCount(), 0);
}

TEST_F(PainterTest, DrawTextBlobNoImpeller) {
  PretendImpellerIsEnabled(false);

  auto recorder = DlOpRecorder();
  draw(makeStyle())->Dispatch(recorder);

  EXPECT_EQ(recorder.textFrameCount(), 0);
  EXPECT_EQ(recorder.blobCount(), 1);
}
#endif  // IMPELLER_SUPPORTS_RENDERING

// Adjacent spans with equal background paints share one paint ID and one
// background rect in LTR and RTL; distinct backgrounds keep separate rects.
TEST_F(PainterTest, CoalescesAdjacentSameBackgroundSpans) {
  PretendImpellerIsEnabled(false);

  for (auto direction : {txt::TextDirection::ltr, txt::TextDirection::rtl}) {
    const bool is_rtl = direction == txt::TextDirection::rtl;
    auto pb_skia = makeParagraphBuilder(direction);

    auto style_a = makeStyle();
    style_a.color = SK_ColorRED;
    style_a.background = DlPaint(DlColor::kYellow());
    pb_skia.PushStyle(style_a);
    pb_skia.AddText(is_rtl ? u"\u05D0\u05D1" : u"Hello ");
    pb_skia.Pop();

    auto style_b = makeStyle();
    style_b.color = SK_ColorBLUE;
    style_b.background = DlPaint(DlColor::kYellow());
    pb_skia.PushStyle(style_b);
    pb_skia.AddText(is_rtl ? u"\u05D2\u05D3" : u"world");
    pb_skia.Pop();

    auto builder = DisplayListBuilder();
    auto paragraph = pb_skia.Build();
    paragraph->Layout(10000);
    paragraph->Paint(&builder, 0, 0);

    auto recorder = DlOpRecorder();
    builder.Build()->Dispatch(recorder);

    EXPECT_EQ(recorder.rectCount(), 1);
    EXPECT_EQ(recorder.blobCount(), 2);
  }

  auto pb_distinct = makeParagraphBuilder();
  auto yellow_style = makeStyle();
  yellow_style.background = DlPaint(DlColor::kYellow());
  pb_distinct.PushStyle(yellow_style);
  pb_distinct.AddText(u"Hello ");
  pb_distinct.Pop();

  auto cyan_style = makeStyle();
  cyan_style.background = DlPaint(DlColor::kCyan());
  pb_distinct.PushStyle(cyan_style);
  pb_distinct.AddText(u"world");
  pb_distinct.Pop();

  auto distinct_builder = DisplayListBuilder();
  auto distinct_paragraph = pb_distinct.Build();
  distinct_paragraph->Layout(10000);
  distinct_paragraph->Paint(&distinct_builder, 0, 0);

  auto distinct_recorder = DlOpRecorder();
  distinct_builder.Build()->Dispatch(distinct_recorder);

  EXPECT_EQ(distinct_recorder.rectCount(), 2);
  EXPECT_EQ(distinct_recorder.blobCount(), 1);
}

namespace {
struct CapturedRun {
  std::vector<SkGlyphID> glyphs;
  std::vector<SkPoint> positions;
  std::vector<SkPoint> offsets;
  std::vector<uint32_t> clusters;
  SkVector advance{0, 0};
  uint8_t bidi_level = 0;
  SkFourByteTag script = 0;
  size_t utf8_begin = 0;
  size_t utf8_size = 0;
};

class RecordingRunHandler final : public SkShaper::RunHandler {
 public:
  void beginLine() override {}
  void runInfo(const RunInfo&) override {}
  void commitRunInfo() override {}
  Buffer runBuffer(const RunInfo& info) override {
    runs.emplace_back();
    auto& r = runs.back();
    r.glyphs.resize(info.glyphCount);
    r.positions.resize(info.glyphCount);
    r.offsets.resize(info.glyphCount);
    r.clusters.resize(info.glyphCount);
    r.advance = info.fAdvance;
    r.bidi_level = info.fBidiLevel;
    r.script = info.fScript;
    r.utf8_begin = info.utf8Range.begin();
    r.utf8_size = info.utf8Range.size();
    return {r.glyphs.data(), r.positions.data(), r.offsets.data(),
            r.clusters.data(), {0, 0}};
  }
  void commitRunBuffer(const RunInfo&) override {}
  void commitLine() override {}

  std::vector<CapturedRun> runs;
};
}  // namespace

TEST_F(PainterTest, ScopedShaperZeroCopyParityAndPurge) {
  sk_sp<SkUnicode> unicode = SkUnicodes::ICU::Make();
  ASSERT_NE(unicode, nullptr);
  auto test_fonts = GetTestFontData();
  ASSERT_FALSE(test_fonts.empty());

  SkFont font(test_fonts[0], 16.0f);
  font.setSubpixel(true);
  font.setHinting(SkFontHinting::kNone);

  auto ref_shaper = SkShapers::HB::ShapeThenWrap(unicode, SkFontMgr::RefEmpty());
  ASSERT_NE(ref_shaper, nullptr);

  const std::vector<std::pair<std::string, uint8_t>> cases = {
      {"Hello World!", 0},
      {"$49.99", 0},
      {"AVToWa fi fl", 0},
      {"\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D", 1},  // RTL Hebrew
      {"Hello \xE4\xB8\x96\xE7\x95\x8C", 0},    // Multi-script run
  };

  for (int pass = 0; pass < 3; ++pass) {
    if (pass == 2) {
      SkShapers::HB::PurgeCaches();
    }
    SkShapers::HB::ScopedShapeDontWrapOrReorder scoped_shaper(
        unicode, SkFontMgr::RefEmpty());
    ASSERT_TRUE(scoped_shaper);
    // Also exercise re-entrant checkout while outer scoped_shaper is held.
    SkShapers::HB::ScopedShapeDontWrapOrReorder nested_shaper(
        unicode, SkFontMgr::RefEmpty());
    ASSERT_TRUE(nested_shaper);

    for (const auto& [text, level] : cases) {
      RecordingRunHandler got, expected;
      SkShaper::TrivialFontRunIterator font_it1(font, text.size());
      SkShaper::TrivialBiDiRunIterator bidi_it1(level, text.size());
      SkShapers::HB::InlineScriptRunIterator script_it1(text.data(), text.size());
      SkShaper::TrivialLanguageRunIterator lang_it1("en", text.size());
      scoped_shaper->shape({text.data(), text.size()}, font_it1, bidi_it1,
                           script_it1, lang_it1, {}, {.width = 1e9f}, &got);

      SkShaper::TrivialFontRunIterator font_it2(font, text.size());
      SkShaper::TrivialBiDiRunIterator bidi_it2(level, text.size());
      auto script_it2 = SkShapers::HB::ScriptRunIterator(text.data(), text.size());
      SkShaper::TrivialLanguageRunIterator lang_it2("en", text.size());
      ref_shaper->shape({text.data(), text.size()}, font_it2, bidi_it2,
                        *script_it2, lang_it2, {}, {.width = 1e9f}, &expected);

      ASSERT_EQ(got.runs.size(), expected.runs.size()) << "text=" << text;
      for (size_t r = 0; r < got.runs.size(); ++r) {
        EXPECT_EQ(got.runs[r].glyphs, expected.runs[r].glyphs) << "text=" << text;
        EXPECT_EQ(got.runs[r].clusters, expected.runs[r].clusters) << "text=" << text;
        EXPECT_EQ(got.runs[r].positions.size(), expected.runs[r].positions.size());
        for (size_t i = 0; i < got.runs[r].positions.size(); ++i) {
          EXPECT_FLOAT_EQ(got.runs[r].positions[i].fX, expected.runs[r].positions[i].fX);
          EXPECT_FLOAT_EQ(got.runs[r].positions[i].fY, expected.runs[r].positions[i].fY);
          EXPECT_FLOAT_EQ(got.runs[r].offsets[i].fX, expected.runs[r].offsets[i].fX);
          EXPECT_FLOAT_EQ(got.runs[r].offsets[i].fY, expected.runs[r].offsets[i].fY);
        }
        EXPECT_NEAR(got.runs[r].advance.fX, expected.runs[r].advance.fX, 1e-4f);
        EXPECT_NEAR(got.runs[r].advance.fY, expected.runs[r].advance.fY, 1e-4f);
      }
    }
  }
}

TEST_F(PainterTest, ParagraphCacheViewAndBuilderEdgeCases) {
  PretendImpellerIsEnabled(false);

  // Empty paragraph without PushStyle.
  {
    auto pb = makeParagraphBuilder();
    auto p = pb.Build();
    p->Layout(200);
    EXPECT_GE(p->GetHeight(), 0.0);
  }
  // Empty paragraph with PushStyle.
  {
    auto pb = makeParagraphBuilder();
    pb.PushStyle(makeStyle());
    auto p = pb.Build();
    p->Layout(200);
    EXPECT_GE(p->GetHeight(), 0.0);
  }
  // Nested PushStyle (>2 levels to exercise STArray<2> spill) + >2 font variations.
  {
    auto pb = makeParagraphBuilder();
    auto s1 = makeStyle();
    s1.font_variations.SetAxisValue("wght", 500.0f);
    s1.font_variations.SetAxisValue("opsz", 14.0f);
    s1.font_variations.SetAxisValue("wdth", 100.0f);
    auto s2 = makeStyle();
    s2.font_size = 20.0;
    auto s3 = makeStyle();
    s3.font_size = 12.0;
    pb.PushStyle(s1);
    const std::string utf8 = "Price: $49.99 caf\xC3\xA9";
    pb.AddText(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size());
    pb.PushStyle(s2);
    pb.AddText(u" bold");
    pb.PushStyle(s3);
    pb.AddText(u" small");
    pb.Pop();
    pb.Pop();
    pb.Pop();
    auto p1 = pb.Build();
    p1->Layout(500);

    // Repeat to verify ParagraphCache view-key hit produces identical layout metrics.
    auto pb2 = makeParagraphBuilder();
    pb2.PushStyle(s1);
    pb2.AddText(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size());
    pb2.PushStyle(s2);
    pb2.AddText(u" bold");
    pb2.PushStyle(s3);
    pb2.AddText(u" small");
    pb2.Pop();
    pb2.Pop();
    pb2.Pop();
    auto p2 = pb2.Build();
    p2->Layout(500);
    EXPECT_DOUBLE_EQ(p1->GetMaxIntrinsicWidth(), p2->GetMaxIntrinsicWidth());
    EXPECT_DOUBLE_EQ(p1->GetHeight(), p2->GetHeight());
  }
}

}  // namespace testing
}  // namespace flutter
