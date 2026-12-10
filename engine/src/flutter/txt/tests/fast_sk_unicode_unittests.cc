// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/fml/icu_util.h"
#include "gtest/gtest.h"
#include "third_party/skia/modules/skunicode/include/SkUnicode_icu.h"
#include "txt/src/skia/fast_sk_unicode.h"

namespace txt {
namespace testing {

namespace {

void AssertFullParity(const std::string& input, bool replace_tabs = true) {
  fml::icu::InitializeICU("icudtl.dat");
  sk_sp<SkUnicode> fast = GetSharedFastSkUnicode();
  sk_sp<SkUnicode> icu = SkUnicodes::ICU::Make();
  ASSERT_NE(fast, nullptr);
  ASSERT_NE(icu, nullptr);

  // 1. Code unit flags parity.
  std::string buf_fast = input;
  std::string buf_icu = input;
  skia_private::TArray<SkUnicode::CodeUnitFlags, true> flags_fast;
  skia_private::TArray<SkUnicode::CodeUnitFlags, true> flags_icu;
  EXPECT_EQ(
      fast->computeCodeUnitFlags(buf_fast.data(),
                                 static_cast<int>(buf_fast.size()),
                                 replace_tabs, &flags_fast),
      icu->computeCodeUnitFlags(buf_icu.data(),
                                static_cast<int>(buf_icu.size()),
                                replace_tabs, &flags_icu))
      << "input=\"" << input << "\"";
  EXPECT_EQ(buf_fast, buf_icu) << "input=\"" << input << "\"";
  ASSERT_EQ(flags_fast.size(), flags_icu.size()) << "input=\"" << input << "\"";
  for (int i = 0; i < flags_fast.size(); ++i) {
    EXPECT_EQ(static_cast<uint32_t>(flags_fast[i]),
              static_cast<uint32_t>(flags_icu[i]))
        << "Mismatch at index " << i << " for input=\"" << input << "\"";
  }

  // 2. Bidi regions parity for both LTR and RTL base directions.
  for (auto dir :
       {SkUnicode::TextDirection::kLTR, SkUnicode::TextDirection::kRTL}) {
    std::vector<SkUnicode::BidiRegion> bidi_fast;
    std::vector<SkUnicode::BidiRegion> bidi_icu;
    EXPECT_EQ(fast->getBidiRegions(input.c_str(), static_cast<int>(input.size()),
                                   dir, &bidi_fast),
              icu->getBidiRegions(input.c_str(), static_cast<int>(input.size()),
                                  dir, &bidi_icu))
        << "input=\"" << input << "\"";
    ASSERT_EQ(bidi_fast.size(), bidi_icu.size()) << "input=\"" << input << "\"";
    for (size_t i = 0; i < bidi_fast.size(); ++i) {
      EXPECT_EQ(bidi_fast[i].start, bidi_icu[i].start)
          << "input=\"" << input << "\"";
      EXPECT_EQ(bidi_fast[i].end, bidi_icu[i].end)
          << "input=\"" << input << "\"";
      EXPECT_EQ(bidi_fast[i].level, bidi_icu[i].level)
          << "input=\"" << input << "\"";
    }
  }
}

}  // namespace

TEST(FastSkUnicodeTest, ParityAcrossSimpleAndComplexStrings) {
  const std::vector<std::string> cases = {
      "",
      " ",
      "  ",
      "   ",
      "a",
      "0",
      " a",
      "a ",
      " a ",
      "a  b",
      "a   b   c",
      "Flutter Demo Home Page",
      "You have pushed the button this many times:",
      "Normal App",
      "Card 0",
      "Subtitle text for item 3.",
      "Hello, world: 123; done.",
      "a.b",
      "1,000",
      "foo:bar",
      "foo-bar",
      "a/b",
      "hello! world?",
      "(parens) [brackets]",
      "line1\nline2",
      "tab\there",
      // Single PUA Material / Cupertino icons (U+E000, U+E047, U+F8FF)
      "\xEE\x80\x80",
      "\xEE\x81\x87",
      "\xEF\xA3\xBF",
      // Multiple PUA icons
      "\xEE\x81\x87\xEE\x81\x87",
      // RTL / Arabic / Hebrew / CJK / Emoji
      "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7",
      "Hello \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 123",
      "\xE4\xB8\xAD\xE6\x96\x87\xE6\xB5\x8B\xE8\xAF\x95",
      "Emoji \xF0\x9F\x98\x80 test",
  };
  for (const auto& s : cases) {
    AssertFullParity(s, /*replace_tabs=*/true);
    AssertFullParity(s, /*replace_tabs=*/false);
  }
}

TEST(FastSkUnicodeTest, ExhaustiveAsciiPropertyParity) {
  sk_sp<SkUnicode> fast = GetSharedFastSkUnicode();
  sk_sp<SkUnicode> icu = SkUnicodes::ICU::Make();
  ASSERT_NE(fast, nullptr);
  ASSERT_NE(icu, nullptr);

  // Every ASCII codepoint + boundary PUA codepoints.
  std::vector<SkUnichar> codepoints;
  for (SkUnichar c = 0; c <= 0x7F; ++c) {
    codepoints.push_back(c);
  }
  for (SkUnichar c : {0xDFFF, 0xE000, 0xE047, 0xF000, 0xF8FF, 0xF900}) {
    codepoints.push_back(c);
  }
  for (SkUnichar c : codepoints) {
    EXPECT_EQ(fast->isControl(c), icu->isControl(c)) << "cp=" << c;
    EXPECT_EQ(fast->isWhitespace(c), icu->isWhitespace(c)) << "cp=" << c;
    EXPECT_EQ(fast->isSpace(c), icu->isSpace(c)) << "cp=" << c;
    EXPECT_EQ(fast->isTabulation(c), icu->isTabulation(c)) << "cp=" << c;
    EXPECT_EQ(fast->isHardBreak(c), icu->isHardBreak(c)) << "cp=" << c;
    EXPECT_EQ(fast->isDefaultIgnorable(c), icu->isDefaultIgnorable(c))
        << "cp=" << c;
    EXPECT_EQ(fast->isEmoji(c), icu->isEmoji(c)) << "cp=" << c;
    EXPECT_EQ(fast->isEmojiComponent(c), icu->isEmojiComponent(c))
        << "cp=" << c;
    EXPECT_EQ(fast->isEmojiModifierBase(c), icu->isEmojiModifierBase(c))
        << "cp=" << c;
    EXPECT_EQ(fast->isEmojiModifier(c), icu->isEmojiModifier(c)) << "cp=" << c;
    EXPECT_EQ(fast->isRegionalIndicator(c), icu->isRegionalIndicator(c))
        << "cp=" << c;
    EXPECT_EQ(fast->isIdeographic(c), icu->isIdeographic(c)) << "cp=" << c;
  }
}

TEST(FastSkUnicodeTest, ExhaustiveSimpleAsciiPairAndTripleParity) {
  const std::string alphabet = "Aa0_ .,:;";
  for (char a : alphabet) {
    AssertFullParity(std::string(1, a));
    for (char b : alphabet) {
      AssertFullParity(std::string{a, b});
      for (char c : alphabet) {
        AssertFullParity(std::string{a, b, c});
      }
    }
  }
}

}  // namespace testing
}  // namespace txt
