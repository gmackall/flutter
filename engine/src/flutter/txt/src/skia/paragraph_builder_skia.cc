// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "paragraph_builder_skia.h"
#include "paragraph_skia.h"

#include "third_party/skia/modules/skparagraph/include/ParagraphStyle.h"
#include "third_party/skia/modules/skparagraph/include/TextStyle.h"
#include "txt/paragraph_style.h"
#include "txt/src/skia/fast_sk_unicode.h"

namespace skt = skia::textlayout;

namespace txt {

namespace {

constexpr std::string_view kWeightAxisTag = "wght";

template <typename T>
SkFourByteTag GetFourByteTag(const T& tag) {
  return SkSetFourByteTag(tag[0], tag[1], tag[2], tag[3]);
}

SkFontStyle MakeSkFontStyle(int font_weight, txt::FontStyle font_style) {
  return SkFontStyle(font_weight, SkFontStyle::Width::kNormal_Width,
                     font_style == txt::FontStyle::normal
                         ? SkFontStyle::Slant::kUpright_Slant
                         : SkFontStyle::Slant::kItalic_Slant);
}

}  // anonymous namespace

ParagraphBuilderSkia::ParagraphBuilderSkia(
    const ParagraphStyle& style,
    const std::shared_ptr<FontCollection>& font_collection,
    const bool impeller_enabled)
    : base_style_(style.GetTextStyle()), impeller_enabled_(impeller_enabled) {
  dl_paints_.reserve(2);
  builder_ = skt::ParagraphBuilder::make(
      TxtToSkia(style), font_collection->CreateSktFontCollection(),
      GetSharedFastSkUnicode());
}

ParagraphBuilderSkia::~ParagraphBuilderSkia() = default;

void ParagraphBuilderSkia::PushStyle(const TextStyle& style) {
  builder_->pushStyle(TxtToSkia(style));
  txt_style_stack_.push_back(style);
}

void ParagraphBuilderSkia::Pop() {
  builder_->pop();
  txt_style_stack_.pop_back();
}

const TextStyle& ParagraphBuilderSkia::PeekStyle() {
  return txt_style_stack_.empty() ? base_style_ : txt_style_stack_.back();
}

void ParagraphBuilderSkia::AddText(const std::u16string& text) {
  builder_->addText(text);
}

void ParagraphBuilderSkia::AddText(const uint8_t* utf8_data,
                                   size_t byte_length) {
  builder_->addText(reinterpret_cast<const char*>(utf8_data), byte_length);
}

void ParagraphBuilderSkia::AddPlaceholder(PlaceholderRun& span) {
  skt::PlaceholderStyle placeholder_style;
  placeholder_style.fHeight = span.height;
  placeholder_style.fWidth = span.width;
  placeholder_style.fBaseline = static_cast<skt::TextBaseline>(span.baseline);
  placeholder_style.fBaselineOffset = span.baseline_offset;
  placeholder_style.fAlignment =
      static_cast<skt::PlaceholderAlignment>(span.alignment);

  builder_->addPlaceholder(placeholder_style);
}

std::unique_ptr<Paragraph> ParagraphBuilderSkia::Build() {
  return std::make_unique<ParagraphSkia>(
      builder_->Build(), std::move(dl_paints_), impeller_enabled_);
}

skt::ParagraphPainter::PaintID ParagraphBuilderSkia::CreatePaintID(
    const flutter::DlPaint& dl_paint) {
  // Reuse existing IDs so SkParagraph can coalesce matching foreground and
  // background styles across adjacent spans
  for (size_t i = dl_paints_.size(); i > 0; --i) {
    if (dl_paints_[i - 1] == dl_paint) {
      return static_cast<skt::ParagraphPainter::PaintID>(i - 1);
    }
  }
  dl_paints_.push_back(dl_paint);
  return static_cast<skt::ParagraphPainter::PaintID>(dl_paints_.size() - 1);
}

skt::ParagraphStyle ParagraphBuilderSkia::TxtToSkia(const ParagraphStyle& txt) {
  skt::ParagraphStyle skia(skt::ParagraphStyle::EmptyTextStyleTag{});
  skt::TextStyle text_style(skt::TextStyle::EmptyFamiliesTag{});

  // Convert the default color of an SkParagraph text style into a DlPaint.
  flutter::DlPaint dl_paint;
  dl_paint.setColor(flutter::DlColor(text_style.getColor()));
  text_style.setForegroundPaintID(CreatePaintID(dl_paint));

  text_style.setFontStyle(MakeSkFontStyle(txt.font_weight, txt.font_style));
  text_style.setFontSize(SkDoubleToScalar(txt.font_size));
  text_style.setHeight(SkDoubleToScalar(txt.height));
  text_style.setHeightOverride(txt.has_height_override);
  std::vector<SkString> default_families;
  default_families.reserve(1);
  default_families.emplace_back(txt.font_family.data(), txt.font_family.size());
  text_style.setFontFamilies(std::move(default_families));
  if (!txt.locale.empty()) {
    text_style.setLocale(SkString(txt.locale.data(), txt.locale.size()));
  }
  SkFontArguments::VariationPosition::Coordinate weight_coord{
      GetFourByteTag(kWeightAxisTag), static_cast<float>(txt.font_weight)};
  text_style.setFontArguments(
      SkFontArguments().setVariationDesignPosition({&weight_coord, 1}));
  skia.setTextStyle(std::move(text_style));

  skt::StrutStyle strut_style;
  strut_style.setFontStyle(
      MakeSkFontStyle(txt.strut_font_weight, txt.strut_font_style));
  strut_style.setFontSize(SkDoubleToScalar(txt.strut_font_size));
  strut_style.setHeight(SkDoubleToScalar(txt.strut_height));
  strut_style.setHeightOverride(txt.strut_has_height_override);
  strut_style.setHalfLeading(txt.strut_half_leading);

  if (!txt.strut_font_families.empty()) {
    std::vector<SkString> strut_fonts;
    strut_fonts.reserve(txt.strut_font_families.size());
    for (const std::string& f : txt.strut_font_families) {
      strut_fonts.emplace_back(f.data(), f.size());
    }
    strut_style.setFontFamilies(std::move(strut_fonts));
  }
  strut_style.setLeading(txt.strut_leading);
  strut_style.setForceStrutHeight(txt.force_strut_height);
  strut_style.setStrutEnabled(txt.strut_enabled);
  skia.setStrutStyle(std::move(strut_style));

  skia.setTextAlign(static_cast<skt::TextAlign>(txt.text_align));
  skia.setTextDirection(static_cast<skt::TextDirection>(txt.text_direction));
  skia.setMaxLines(txt.max_lines);
  if (!txt.ellipsis.empty()) {
    skia.setEllipsis(txt.ellipsis);
  }
  skia.setTextHeightBehavior(
      static_cast<skt::TextHeightBehavior>(txt.text_height_behavior));

  skia.turnHintingOff();
  skia.setReplaceTabCharacters(true);
  skia.setApplyRoundingHack(false);
  skia.setRenderSoftHyphens(txt.render_soft_hyphens);
  if (txt.soft_hyphen_string.has_value()) {
    skia.setSoftHyphenString(txt.soft_hyphen_string.value());
  }

  return skia;
}

skt::TextStyle ParagraphBuilderSkia::TxtToSkia(const TextStyle& txt) {
  skt::TextStyle skia(skt::TextStyle::EmptyFamiliesTag{});

  skia.setColor(txt.color);
  skia.setDecoration(static_cast<skt::TextDecoration>(txt.decoration));
  skia.setDecorationColor(txt.decoration_color);
  skia.setDecorationStyle(
      static_cast<skt::TextDecorationStyle>(txt.decoration_style));
  skia.setDecorationThicknessMultiplier(
      SkDoubleToScalar(txt.decoration_thickness_multiplier));
  skia.setFontStyle(MakeSkFontStyle(txt.font_weight, txt.font_style));
  skia.setTextBaseline(static_cast<skt::TextBaseline>(txt.text_baseline));

  if (!txt.font_families.empty()) {
    std::vector<SkString> skia_fonts;
    skia_fonts.reserve(txt.font_families.size());
    for (const std::string& f : txt.font_families) {
      skia_fonts.emplace_back(f.data(), f.size());
    }
    skia.setFontFamilies(std::move(skia_fonts));
  }

  skia.setFontSize(SkDoubleToScalar(txt.font_size));
  skia.setLetterSpacing(SkDoubleToScalar(txt.letter_spacing));
  skia.setWordSpacing(SkDoubleToScalar(txt.word_spacing));
  skia.setHeight(SkDoubleToScalar(txt.height));
  skia.setHeightOverride(txt.has_height_override);
  skia.setHalfLeading(txt.half_leading);

  if (!txt.locale.empty()) {
    skia.setLocale(SkString(txt.locale.data(), txt.locale.size()));
  }
  if (txt.background.has_value()) {
    skia.setBackgroundPaintID(CreatePaintID(txt.background.value()));
  }
  if (txt.foreground.has_value()) {
    skia.setForegroundPaintID(CreatePaintID(txt.foreground.value()));
  } else {
    flutter::DlPaint dl_paint;
    dl_paint.setColor(flutter::DlColor(txt.color));
    skia.setForegroundPaintID(CreatePaintID(dl_paint));
  }

  if (!txt.font_features.GetFontFeatures().empty()) {
    skia.resetFontFeatures();
    for (const auto& ff : txt.font_features.GetFontFeatures()) {
      skia.addFontFeature(SkString(ff.first.data(), ff.first.size()), ff.second);
    }
  }

  const auto& axis_values = txt.font_variations.GetAxisValues();
  if (axis_values.empty()) {
    SkFontArguments::VariationPosition::Coordinate weight_coord{
        GetFourByteTag(kWeightAxisTag),
        static_cast<float>(txt.font_weight),
    };
    skia.setFontArguments(
        SkFontArguments().setVariationDesignPosition({&weight_coord, 1}));
  } else {
    constexpr size_t kStackCoords = 4;
    SkFontArguments::VariationPosition::Coordinate stack_coords[kStackCoords];
    std::vector<SkFontArguments::VariationPosition::Coordinate> heap_coords;
    SkFontArguments::VariationPosition::Coordinate* coords_ptr = stack_coords;
    if (axis_values.size() + 1 > kStackCoords) {
      heap_coords.resize(axis_values.size() + 1);
      coords_ptr = heap_coords.data();
    }
    int coord_count = 0;
    bool weight_axis_set = false;
    for (const auto& it : axis_values) {
      const std::string& axis = it.first;
      if (axis.length() != 4) {
        continue;
      }
      if (axis == kWeightAxisTag) {
        weight_axis_set = true;
      }
      coords_ptr[coord_count++] = {GetFourByteTag(axis), it.second};
    }
    if (!weight_axis_set) {
      coords_ptr[coord_count++] = {
          GetFourByteTag(kWeightAxisTag),
          static_cast<float>(txt.font_weight),
      };
    }
    SkFontArguments::VariationPosition position = {coords_ptr, coord_count};
    skia.setFontArguments(SkFontArguments().setVariationDesignPosition(position));
  }

  if (!txt.text_shadows.empty()) {
    skia.resetShadows();
    for (const txt::TextShadow& txt_shadow : txt.text_shadows) {
      skt::TextShadow shadow;
      shadow.fOffset = txt_shadow.offset;
      shadow.fBlurSigma = txt_shadow.blur_sigma;
      shadow.fColor = txt_shadow.color;
      skia.addShadow(shadow);
    }
  }

  return skia;
}

}  // namespace txt
