// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/text/paragraph_builder.h"

#include <cstring>

#include "flutter/common/settings.h"
#include "flutter/common/task_runners.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/task_runner.h"
#include "flutter/lib/ui/text/font_collection.h"
#include "flutter/lib/ui/ui_dart_state.h"
#include "flutter/lib/ui/window/platform_configuration.h"
#include "flutter/txt/src/txt/font_style.h"
#include "flutter/txt/src/txt/font_weight.h"
#include "flutter/txt/src/txt/paragraph_style.h"
#include "flutter/txt/src/txt/text_baseline.h"
#include "flutter/txt/src/txt/text_decoration.h"
#include "flutter/txt/src/txt/text_style.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/tonic/converter/dart_converter.h"
#include "third_party/tonic/dart_args.h"
#include "third_party/tonic/dart_binding_macros.h"
#include "third_party/tonic/dart_library_natives.h"
#include "third_party/tonic/typed_data/dart_byte_data.h"

namespace flutter {
namespace {

const double kTextHeightNone = 0.0;

// TextStyle

const int kTSLeadingDistributionIndex = 0;
const int kTSColorIndex = 1;
const int kTSTextDecorationIndex = 2;
const int kTSTextDecorationColorIndex = 3;
const int kTSTextDecorationStyleIndex = 4;
const int kTSFontWeightIndex = 5;
const int kTSFontStyleIndex = 6;
const int kTSTextBaselineIndex = 7;
const int kTSTextDecorationThicknessIndex = 8;
const int kTSFontFamilyIndex = 9;
const int kTSFontSizeIndex = 10;
const int kTSLetterSpacingIndex = 11;
const int kTSWordSpacingIndex = 12;
const int kTSHeightIndex = 13;
const int kTSLocaleIndex = 14;
const int kTSBackgroundIndex = 15;
const int kTSForegroundIndex = 16;
const int kTSTextShadowsIndex = 17;
const int kTSFontFeaturesIndex = 18;
const int kTSFontVariationsIndex = 19;

const int kTSLeadingDistributionMask = 1 << kTSLeadingDistributionIndex;
const int kTSColorMask = 1 << kTSColorIndex;
const int kTSTextDecorationMask = 1 << kTSTextDecorationIndex;
const int kTSTextDecorationColorMask = 1 << kTSTextDecorationColorIndex;
const int kTSTextDecorationStyleMask = 1 << kTSTextDecorationStyleIndex;
const int kTSTextDecorationThicknessMask = 1 << kTSTextDecorationThicknessIndex;
const int kTSFontWeightMask = 1 << kTSFontWeightIndex;
const int kTSFontStyleMask = 1 << kTSFontStyleIndex;
const int kTSTextBaselineMask = 1 << kTSTextBaselineIndex;
const int kTSFontFamilyMask = 1 << kTSFontFamilyIndex;
const int kTSFontSizeMask = 1 << kTSFontSizeIndex;
const int kTSLetterSpacingMask = 1 << kTSLetterSpacingIndex;
const int kTSWordSpacingMask = 1 << kTSWordSpacingIndex;
const int kTSHeightMask = 1 << kTSHeightIndex;
const int kTSLocaleMask = 1 << kTSLocaleIndex;
const int kTSBackgroundMask = 1 << kTSBackgroundIndex;
const int kTSForegroundMask = 1 << kTSForegroundIndex;
const int kTSTextShadowsMask = 1 << kTSTextShadowsIndex;
const int kTSFontFeaturesMask = 1 << kTSFontFeaturesIndex;
const int kTSFontVariationsMask = 1 << kTSFontVariationsIndex;

// ParagraphStyle

const int kPSTextAlignIndex = 1;
const int kPSTextDirectionIndex = 2;
const int kPSFontWeightIndex = 3;
const int kPSFontStyleIndex = 4;
const int kPSMaxLinesIndex = 5;
const int kPSTextHeightBehaviorIndex = 6;
const int kPSFontFamilyIndex = 7;
const int kPSFontSizeIndex = 8;
const int kPSHeightIndex = 9;
const int kPSStrutStyleIndex = 10;
const int kPSEllipsisIndex = 11;
const int kPSLocaleIndex = 12;
// render_soft_hyphens is the first field whose mask bit and encode slot differ:
// it claims the next free mask bit (13), but stores its value in the next free
// encode slot (7), since slots 7-12 are reused only as mask-bit positions.
const int kPSRenderSoftHyphensIndex = 13;
const int kPSRenderSoftHyphensEncodeIndex = 7;
// Like ellipsis, soft_hyphen_string is passed separately and only claims a
// mask bit.
const int kPSSoftHyphenStringIndex = 14;

const int kPSTextAlignMask = 1 << kPSTextAlignIndex;
const int kPSTextDirectionMask = 1 << kPSTextDirectionIndex;
const int kPSFontWeightMask = 1 << kPSFontWeightIndex;
const int kPSFontStyleMask = 1 << kPSFontStyleIndex;
const int kPSMaxLinesMask = 1 << kPSMaxLinesIndex;
const int kPSFontFamilyMask = 1 << kPSFontFamilyIndex;
const int kPSFontSizeMask = 1 << kPSFontSizeIndex;
const int kPSHeightMask = 1 << kPSHeightIndex;
const int kPSTextHeightBehaviorMask = 1 << kPSTextHeightBehaviorIndex;
const int kPSStrutStyleMask = 1 << kPSStrutStyleIndex;
const int kPSEllipsisMask = 1 << kPSEllipsisIndex;
const int kPSLocaleMask = 1 << kPSLocaleIndex;
const int kPSRenderSoftHyphensMask = 1 << kPSRenderSoftHyphensIndex;
const int kPSSoftHyphenStringMask = 1 << kPSSoftHyphenStringIndex;

// TextShadows decoding

constexpr uint32_t kColorDefault = 0xFF000000;
constexpr uint32_t kBytesPerShadow = 16;
constexpr uint32_t kShadowPropertiesCount = 4;
constexpr uint32_t kColorOffset = 0;
constexpr uint32_t kXOffset = 1;
constexpr uint32_t kYOffset = 2;
constexpr uint32_t kBlurOffset = 3;

// FontFeature decoding
constexpr uint32_t kBytesPerFontFeature = 8;
constexpr uint32_t kFontFeatureTagLength = 4;

// FontVariation decoding
constexpr uint32_t kBytesPerFontVariation = 8;
constexpr uint32_t kFontVariationTagLength = 4;

// Strut decoding
const int kSFontWeightIndex = 0;
const int kSFontStyleIndex = 1;
const int kSFontFamilyIndex = 2;
const int kSLeadingDistributionIndex = 3;
const int kSFontSizeIndex = 4;
const int kSHeightIndex = 5;
const int kSLeadingIndex = 6;
const int kSForceStrutHeightIndex = 7;

const int kSFontWeightMask = 1 << kSFontWeightIndex;
const int kSFontStyleMask = 1 << kSFontStyleIndex;
const int kSFontFamilyMask = 1 << kSFontFamilyIndex;
const int kSLeadingDistributionMask = 1 << kSLeadingDistributionIndex;
const int kSFontSizeMask = 1 << kSFontSizeIndex;
const int kSHeightMask = 1 << kSHeightIndex;
const int kSLeadingMask = 1 << kSLeadingIndex;
const int kSForceStrutHeightMask = 1 << kSForceStrutHeightIndex;

void DecodeStringListInto(Dart_Handle list_handle,
                          std::vector<std::string>& out) {
  out.clear();
  if (!Dart_IsList(list_handle)) {
    return;
  }
  intptr_t length = 0;
  Dart_Handle len_result = Dart_ListLength(list_handle, &length);
  FML_DCHECK(!Dart_IsError(len_result));
  if (Dart_IsError(len_result) || length <= 0) {
    return;
  }
  out.reserve(static_cast<size_t>(length));
  constexpr intptr_t kStackItems = 8;
  Dart_Handle stack_items[kStackItems];
  std::vector<Dart_Handle> heap_items;
  Dart_Handle* items = stack_items;
  if (length > kStackItems) {
    heap_items.resize(static_cast<size_t>(length));
    items = heap_items.data();
  }
  Dart_Handle result = Dart_ListGetRange(list_handle, 0, length, items);
  FML_DCHECK(!Dart_IsError(result));
  if (Dart_IsError(result)) {
    return;
  }
  for (intptr_t i = 0; i < length; ++i) {
    out.emplace_back(tonic::DartConverter<std::string>::FromDart(items[i]));
  }
}

}  // namespace

IMPLEMENT_WRAPPERTYPEINFO(ui, ParagraphBuilder);

void ParagraphBuilder::Create(Dart_Handle wrapper,
                              Dart_Handle encoded_handle,
                              Dart_Handle strutData,
                              Dart_Handle fontFamily,
                              Dart_Handle strutFontFamilies,
                              double fontSize,
                              double height,
                              Dart_Handle ellipsis,
                              Dart_Handle locale,
                              Dart_Handle softHyphenString) {
  UIDartState::ThrowIfUIOperationsProhibited();
  auto res = fml::MakeRefCounted<ParagraphBuilder>(
      encoded_handle, strutData, fontFamily, strutFontFamilies, fontSize,
      height, ellipsis, locale, softHyphenString);
  res->AssociateWithDartWrapper(wrapper);
}

// returns true if there is a font family defined. Font family is the only
// parameter passed directly.
void decodeStrut(Dart_Handle strut_data,
                 Dart_Handle strut_font_families,
                 txt::ParagraphStyle& paragraph_style) {  // NOLINT
  if (strut_data == Dart_Null()) {
    return;
  }

  tonic::DartByteData byte_data(strut_data);
  if (byte_data.length_in_bytes() == 0) {
    return;
  }
  paragraph_style.strut_enabled = true;

  const int32_t* int32_data = static_cast<const int32_t*>(byte_data.data());
  int32_t mask = int32_data[0];

  size_t int32_count = 1;
  if (mask & kSFontWeightMask) {
    paragraph_style.strut_font_weight = int32_data[int32_count++];
  }
  if (mask & kSFontStyleMask) {
    paragraph_style.strut_font_style =
        static_cast<txt::FontStyle>(int32_data[int32_count++]);
  }

  paragraph_style.strut_half_leading = mask & kSLeadingDistributionMask;

  auto read_next_float = [&]() {
    float val = 0.0f;
    memcpy(&val, int32_data + int32_count++, sizeof(float));
    return val;
  };
  if (mask & kSFontSizeMask) {
    paragraph_style.strut_font_size = read_next_float();
  }
  if (mask & kSHeightMask) {
    paragraph_style.strut_height = read_next_float();
    paragraph_style.strut_has_height_override = true;
  }
  if (mask & kSLeadingMask) {
    paragraph_style.strut_leading = read_next_float();
  }

  // The boolean is stored as the last bit in the bitmask, as null
  // and false have the same behavior.
  paragraph_style.force_strut_height = mask & kSForceStrutHeightMask;

  if (mask & kSFontFamilyMask) {
    DecodeStringListInto(strut_font_families,
                         paragraph_style.strut_font_families);
  } else {
    // Provide an empty font name so that the platform default font will be
    // used.
    paragraph_style.strut_font_families.push_back("");
  }
}

ParagraphBuilder::ParagraphBuilder(Dart_Handle encoded_data,
                                   Dart_Handle strutData,
                                   Dart_Handle fontFamily,
                                   Dart_Handle strutFontFamilies,
                                   double fontSize,
                                   double height,
                                   Dart_Handle ellipsis,
                                   Dart_Handle locale,
                                   Dart_Handle softHyphenString) {
  int32_t mask = 0;
  txt::ParagraphStyle style;
  {
    tonic::Int32List encoded(encoded_data);

    mask = encoded[0];

    if (mask & kPSTextAlignMask) {
      style.text_align =
          static_cast<txt::TextAlign>(encoded[kPSTextAlignIndex]);
    }

    if (mask & kPSTextDirectionMask) {
      style.text_direction =
          static_cast<txt::TextDirection>(encoded[kPSTextDirectionIndex]);
    }

    if (mask & kPSFontWeightMask) {
      style.font_weight = encoded[kPSFontWeightIndex];
    }

    if (mask & kPSFontStyleMask) {
      style.font_style =
          static_cast<txt::FontStyle>(encoded[kPSFontStyleIndex]);
    }

    if (mask & kPSFontFamilyMask) {
      style.font_family =
          tonic::DartConverter<std::string>::FromDart(fontFamily);
    }

    if (mask & kPSFontSizeMask) {
      style.font_size = fontSize;
    }

    if (mask & kPSHeightMask) {
      style.height = height;
      style.has_height_override = true;
    }

    if (mask & kPSTextHeightBehaviorMask) {
      style.text_height_behavior = encoded[kPSTextHeightBehaviorIndex];
    }

    if (mask & kPSMaxLinesMask) {
      style.max_lines = encoded[kPSMaxLinesIndex];
    }

    if (mask & kPSRenderSoftHyphensMask) {
      // Hyphens.manual (0) renders the soft hyphen glyph; Hyphens.hidden (1)
      // suppresses it.
      style.render_soft_hyphens = encoded[kPSRenderSoftHyphensEncodeIndex] == 0;
    }
  }

  if (mask & kPSStrutStyleMask) {
    decodeStrut(strutData, strutFontFamilies, style);
  }

  if (mask & kPSEllipsisMask) {
    style.ellipsis = tonic::DartConverter<std::u16string>::FromDart(ellipsis);
  }

  if (mask & kPSLocaleMask) {
    style.locale = tonic::DartConverter<std::string>::FromDart(locale);
  }

  if (mask & kPSSoftHyphenStringMask) {
    style.soft_hyphen_string =
        tonic::DartConverter<std::u16string>::FromDart(softHyphenString);
  }

  FontCollection& font_collection = UIDartState::Current()
                                        ->platform_configuration()
                                        ->client()
                                        ->GetFontCollection();

  auto impeller_enabled = UIDartState::Current()->IsImpellerEnabled();
  m_paragraph_builder_ = txt::ParagraphBuilder::CreateSkiaBuilder(
      style, font_collection.GetFontCollection(), impeller_enabled);
}

ParagraphBuilder::~ParagraphBuilder() = default;

void decodeTextShadows(
    Dart_Handle shadows_data,
    std::vector<txt::TextShadow>& decoded_shadows) {  // NOLINT
  decoded_shadows.clear();

  tonic::DartByteData byte_data(shadows_data);
  FML_CHECK(byte_data.length_in_bytes() % kBytesPerShadow == 0);

  const uint32_t* uint_data = static_cast<const uint32_t*>(byte_data.data());
  const float* float_data = static_cast<const float*>(byte_data.data());

  size_t shadow_count = byte_data.length_in_bytes() / kBytesPerShadow;
  size_t shadow_count_offset = 0;
  for (size_t shadow_index = 0; shadow_index < shadow_count; ++shadow_index) {
    shadow_count_offset = shadow_index * kShadowPropertiesCount;
    SkColor color =
        uint_data[shadow_count_offset + kColorOffset] ^ kColorDefault;
    decoded_shadows.emplace_back(
        color,
        SkPoint::Make(float_data[shadow_count_offset + kXOffset],
                      float_data[shadow_count_offset + kYOffset]),
        float_data[shadow_count_offset + kBlurOffset]);
  }
}

void decodeFontFeatures(Dart_Handle font_features_data,
                        txt::FontFeatures& font_features) {  // NOLINT
  tonic::DartByteData byte_data(font_features_data);
  FML_CHECK(byte_data.length_in_bytes() % kBytesPerFontFeature == 0);

  size_t feature_count = byte_data.length_in_bytes() / kBytesPerFontFeature;
  for (size_t feature_index = 0; feature_index < feature_count;
       ++feature_index) {
    size_t feature_offset = feature_index * kBytesPerFontFeature;
    const char* feature_bytes =
        static_cast<const char*>(byte_data.data()) + feature_offset;
    std::string tag(feature_bytes, kFontFeatureTagLength);
    int32_t value = *(reinterpret_cast<const int32_t*>(feature_bytes +
                                                       kFontFeatureTagLength));
    font_features.SetFeature(tag, value);
  }
}

void decodeFontVariations(Dart_Handle font_variations_data,
                          txt::FontVariations& font_variations) {  // NOLINT
  tonic::DartByteData byte_data(font_variations_data);
  FML_CHECK(byte_data.length_in_bytes() % kBytesPerFontVariation == 0);

  size_t variation_count = byte_data.length_in_bytes() / kBytesPerFontVariation;
  for (size_t variation_index = 0; variation_index < variation_count;
       ++variation_index) {
    size_t variation_offset = variation_index * kBytesPerFontVariation;
    const char* variation_bytes =
        static_cast<const char*>(byte_data.data()) + variation_offset;
    std::string tag(variation_bytes, kFontVariationTagLength);
    float value = *(reinterpret_cast<const float*>(variation_bytes +
                                                   kFontVariationTagLength));
    font_variations.SetAxisValue(tag, value);
  }
}

void ParagraphBuilder::pushStyle(const tonic::Int32List& encoded,
                                 Dart_Handle fontFamilies,
                                 double fontSize,
                                 double letterSpacing,
                                 double wordSpacing,
                                 double height,
                                 double decorationThickness,
                                 Dart_Handle locale,
                                 Dart_Handle background_objects,
                                 Dart_Handle background_data,
                                 Dart_Handle foreground_objects,
                                 Dart_Handle foreground_data,
                                 Dart_Handle shadows_data,
                                 Dart_Handle font_features_data,
                                 Dart_Handle font_variations_data) {
  FML_DCHECK(encoded.num_elements() == 9);

  int32_t mask = encoded[0];

  // Set to use the properties of the previous style if the property is not
  // explicitly given.
  txt::TextStyle style = m_paragraph_builder_->PeekStyle();

  style.half_leading = mask & kTSLeadingDistributionMask;
  // Only change the style property from the previous value if a new explicitly
  // set value is available
  if (mask & kTSColorMask) {
    style.color = encoded[kTSColorIndex];
  }

  if (mask & kTSTextDecorationMask) {
    style.decoration =
        static_cast<txt::TextDecoration>(encoded[kTSTextDecorationIndex]);
  }

  if (mask & kTSTextDecorationColorMask) {
    style.decoration_color = encoded[kTSTextDecorationColorIndex];
  }

  if (mask & kTSTextDecorationStyleMask) {
    style.decoration_style = static_cast<txt::TextDecorationStyle>(
        encoded[kTSTextDecorationStyleIndex]);
  }

  if (mask & kTSTextDecorationThicknessMask) {
    style.decoration_thickness_multiplier = decorationThickness;
  }

  if (mask & kTSTextBaselineMask) {
    // TODO(abarth): Implement TextBaseline. The CSS version of this
    // property wasn't wired up either.
  }

  if (mask & (kTSFontWeightMask | kTSFontStyleMask | kTSFontSizeMask |
              kTSLetterSpacingMask | kTSWordSpacingMask)) {
    if (mask & kTSFontWeightMask) {
      style.font_weight = encoded[kTSFontWeightIndex];
    }

    if (mask & kTSFontStyleMask) {
      style.font_style =
          static_cast<txt::FontStyle>(encoded[kTSFontStyleIndex]);
    }

    if (mask & kTSFontSizeMask) {
      style.font_size = fontSize;
    }

    if (mask & kTSLetterSpacingMask) {
      style.letter_spacing = letterSpacing;
    }

    if (mask & kTSWordSpacingMask) {
      style.word_spacing = wordSpacing;
    }
  }

  if (mask & kTSHeightMask) {
    style.height = height;
    style.has_height_override = style.height != kTextHeightNone;
  }

  if (mask & kTSLocaleMask) {
    style.locale = tonic::DartConverter<std::string>::FromDart(locale);
  }

  if (mask & kTSBackgroundMask) {
    Paint background(background_objects, background_data);
    if (background.isNotNull()) {
      DlPaint dl_paint;
      background.paint(dl_paint, DisplayListOpFlags::kDrawParagraphFlags,
                       DlTileMode::kDecal);
      style.background = dl_paint;
    }
  }

  if (mask & kTSForegroundMask) {
    Paint foreground(foreground_objects, foreground_data);
    if (foreground.isNotNull()) {
      DlPaint dl_paint;
      foreground.paint(dl_paint, DisplayListOpFlags::kDrawParagraphFlags,
                       DlTileMode::kDecal);
      style.foreground = dl_paint;
    }
  }

  if (mask & kTSTextShadowsMask) {
    decodeTextShadows(shadows_data, style.text_shadows);
  }

  if (mask & kTSFontFamilyMask) {
    // The child style's font families override the parent's font families.
    // If the child's fonts are not available, then the font collection will
    // use the system fallback fonts (not the parent's fonts).
    DecodeStringListInto(fontFamilies, style.font_families);
  }

  if (mask & kTSFontFeaturesMask) {
    decodeFontFeatures(font_features_data, style.font_features);
  }

  if (mask & kTSFontVariationsMask) {
    decodeFontVariations(font_variations_data, style.font_variations);
  }

  m_paragraph_builder_->PushStyle(style);
}

void ParagraphBuilder::pop() {
  m_paragraph_builder_->Pop();
}

Dart_Handle ParagraphBuilder::addText(Dart_Handle text) {
  intptr_t char_size = 0;
  intptr_t str_len = 0;
  void* peer = nullptr;
  Dart_Handle props = Dart_StringGetProperties(text, &char_size, &str_len, &peer);
  if (Dart_IsError(props) || str_len <= 0) {
    return Dart_Null();
  }

  if (char_size == 1) {
    constexpr intptr_t kStackLatin1 = 256;
    uint8_t stack_latin1[kStackLatin1];
    std::vector<uint8_t> heap_latin1;
    uint8_t* latin1 = stack_latin1;
    if (str_len > kStackLatin1) {
      heap_latin1.resize(static_cast<size_t>(str_len));
      latin1 = heap_latin1.data();
    }
    intptr_t len = str_len;
    Dart_Handle res = Dart_StringToLatin1(text, latin1, &len);
    if (Dart_IsError(res) || len <= 0) {
      return Dart_Null();
    }
    uint8_t or_all = 0;
    for (intptr_t i = 0; i < len; ++i) {
      or_all |= latin1[i];
    }
    if ((or_all & 0x80u) == 0) {
      // Pure ASCII: already valid UTF-8 and cannot contain surrogates.
      m_paragraph_builder_->AddText(latin1, static_cast<size_t>(len));
      return Dart_Null();
    }
    // Latin-1 (0x00..0xFF): cannot contain UTF-16 surrogates; encode to UTF-8.
    uint8_t stack_utf8[kStackLatin1 * 2];
    std::vector<uint8_t> heap_utf8;
    uint8_t* utf8 = stack_utf8;
    if (len > kStackLatin1) {
      heap_utf8.resize(static_cast<size_t>(len) * 2);
      utf8 = heap_utf8.data();
    }
    size_t out_len = 0;
    for (intptr_t i = 0; i < len; ++i) {
      const uint8_t b = latin1[i];
      if (b < 0x80u) {
        utf8[out_len++] = b;
      } else {
        utf8[out_len++] = static_cast<uint8_t>(0xC0u | (b >> 6));
        utf8[out_len++] = static_cast<uint8_t>(0x80u | (b & 0x3Fu));
      }
    }
    m_paragraph_builder_->AddText(utf8, out_len);
    return Dart_Null();
  }

  // Two-byte UTF-16 string: validate surrogate pairs and convert to UTF-8 in one pass.
  constexpr intptr_t kStackUtf16 = 128;
  uint16_t stack_utf16[kStackUtf16];
  std::vector<uint16_t> heap_utf16;
  uint16_t* utf16 = stack_utf16;
  if (str_len > kStackUtf16) {
    heap_utf16.resize(static_cast<size_t>(str_len));
    utf16 = heap_utf16.data();
  }
  intptr_t len = str_len;
  Dart_Handle res = Dart_StringToUTF16(text, utf16, &len);
  if (Dart_IsError(res) || len <= 0) {
    return Dart_Null();
  }

  uint8_t stack_utf8[kStackUtf16 * 3];
  std::vector<uint8_t> heap_utf8;
  uint8_t* utf8 = stack_utf8;
  if (len > kStackUtf16) {
    heap_utf8.resize(static_cast<size_t>(len) * 3);
    utf8 = heap_utf8.data();
  }
  size_t out_len = 0;
  for (intptr_t i = 0; i < len; ++i) {
    const uint32_t c = utf16[i];
    if (c < 0x80u) {
      utf8[out_len++] = static_cast<uint8_t>(c);
    } else if (c < 0x800u) {
      utf8[out_len++] = static_cast<uint8_t>(0xC0u | (c >> 6));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | (c & 0x3Fu));
    } else if (c >= 0xD800u && c <= 0xDBFFu) {
      if (i + 1 >= len) {
        return tonic::ToDart("string is not well-formed UTF-16");
      }
      const uint32_t low = utf16[++i];
      if (low < 0xDC00u || low > 0xDFFFu) {
        return tonic::ToDart("string is not well-formed UTF-16");
      }
      const uint32_t cp =
          0x10000u + (((c - 0xD800u) << 10) | (low - 0xDC00u));
      utf8[out_len++] = static_cast<uint8_t>(0xF0u | (cp >> 18));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | ((cp >> 12) & 0x3Fu));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
    } else if (c >= 0xDC00u && c <= 0xDFFFu) {
      return tonic::ToDart("string is not well-formed UTF-16");
    } else {
      utf8[out_len++] = static_cast<uint8_t>(0xE0u | (c >> 12));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | ((c >> 6) & 0x3Fu));
      utf8[out_len++] = static_cast<uint8_t>(0x80u | (c & 0x3Fu));
    }
  }
  m_paragraph_builder_->AddText(utf8, out_len);
  return Dart_Null();
}

void ParagraphBuilder::addPlaceholder(double width,
                                      double height,
                                      unsigned alignment,
                                      double baseline_offset,
                                      unsigned baseline) {
  txt::PlaceholderRun placeholder_run(
      width, height, static_cast<txt::PlaceholderAlignment>(alignment),
      static_cast<txt::TextBaseline>(baseline), baseline_offset);

  m_paragraph_builder_->AddPlaceholder(placeholder_run);
}

void ParagraphBuilder::build(Dart_Handle paragraph_handle) {
  Paragraph::Create(paragraph_handle, m_paragraph_builder_->Build());
  m_paragraph_builder_.reset();
  ClearDartWrapper();
}

}  // namespace flutter
