// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_
#define FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "third_party/skia/modules/skunicode/include/SkUnicode.h"
#include "third_party/skia/modules/skunicode/include/SkUnicode_icu.h"

namespace txt {

namespace fast_unicode_detail {

inline bool IsAsciiWordChar(uint8_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_';
}

inline bool IsSimpleAsciiTerminalPunct(uint8_t c) {
  return c == '.' || c == ',' || c == ':' || c == ';';
}

// Returns true when `utf8[0..utf8_units)` is a single BMP Private Use Area
// code point in U+E000..U+F8FF (e.g. MaterialIcons / CupertinoIcons).
inline bool IsSinglePuaUtf8(const char* utf8, int utf8_units) {
  if (utf8_units != 3) {
    return false;
  }
  const uint8_t b0 = static_cast<uint8_t>(utf8[0]);
  const uint8_t b1 = static_cast<uint8_t>(utf8[1]);
  const uint8_t b2 = static_cast<uint8_t>(utf8[2]);
  if ((b0 & 0xF0) != 0xE0 || (b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
    return false;
  }
  const uint32_t cp =
      ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
  return cp >= 0xE000u && cp <= 0xF8FFu;
}

// Returns true when every byte is printable ASCII (0x20..0x7E). Under UAX #9
// with an LTR paragraph level, printable ASCII contains only L, EN, ES, ET,
// CS, WS, and ON classes (no R/AL/AN/explicit embedding controls), so every
// byte resolves to embedding level 0.
inline bool IsPrintableAscii(const char* utf8, int utf8_units) {
  for (int i = 0; i < utf8_units; ++i) {
    const uint8_t c = static_cast<uint8_t>(utf8[i]);
    if (c < 0x20u || c > 0x7Eu) {
      return false;
    }
  }
  return true;
}

// Returns true when `utf8[0..utf8_units)` contains only simple ASCII word
// characters, ASCII spaces, and basic trailing word punctuation ('.', ',',
// ':', ';' immediately preceded by a word character and immediately followed
// by space or end-of-string). For this subset, UAX #14 soft line breaks occur
// strictly at 0, after any space preceding a non-space, and at `utf8_units`,
// and every byte is a grapheme start.
inline bool IsSimpleAsciiForCodeUnitFlags(const char* utf8, int utf8_units) {
  for (int i = 0; i < utf8_units; ++i) {
    const uint8_t c = static_cast<uint8_t>(utf8[i]);
    if (IsAsciiWordChar(c) || c == ' ') {
      continue;
    }
    if (IsSimpleAsciiTerminalPunct(c) && i > 0 &&
        IsAsciiWordChar(static_cast<uint8_t>(utf8[i - 1])) &&
        (i + 1 == utf8_units || static_cast<uint8_t>(utf8[i + 1]) == ' ')) {
      continue;
    }
    return false;
  }
  return true;
}

class FastSkUnicode final : public SkUnicode {
 public:
  FastSkUnicode() = default;
  ~FastSkUnicode() override = default;

  static SkUnicode* GetIcuDelegate() {
    static const auto* kIcu = new sk_sp<SkUnicode>(SkUnicodes::ICU::Make());
    return kIcu->get();
  }

  SkString toUpper(const SkString& str) override {
    return GetIcuDelegate()->toUpper(str);
  }

  SkString toUpper(const SkString& str, const char* locale) override {
    return GetIcuDelegate()->toUpper(str, locale);
  }

  bool isControl(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isControl(u);
  }

  bool isWhitespace(SkUnichar u) override {
    if (u >= 0x20 && u <= 0x7E) {
      return u == ' ';
    }
    if (u >= 0xE000 && u <= 0xF8FF) {
      return false;
    }
    return GetIcuDelegate()->isWhitespace(u);
  }

  bool isSpace(SkUnichar u) override {
    if (u >= 0x20 && u <= 0x7E) {
      return u == ' ';
    }
    if (u >= 0xE000 && u <= 0xF8FF) {
      return false;
    }
    return GetIcuDelegate()->isSpace(u);
  }

  bool isTabulation(SkUnichar u) override { return u == '\t'; }

  bool isHardBreak(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isHardBreak(u);
  }

  bool isDefaultIgnorable(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isDefaultIgnorable(u);
  }

  bool isEmoji(SkUnichar u) override {
    if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == ' ' ||
        (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isEmoji(u);
  }

  bool isEmojiComponent(SkUnichar u) override {
    if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == ' ' ||
        (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isEmojiComponent(u);
  }

  bool isEmojiModifierBase(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isEmojiModifierBase(u);
  }

  bool isEmojiModifier(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isEmojiModifier(u);
  }

  bool isRegionalIndicator(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isRegionalIndicator(u);
  }

  bool isIdeographic(SkUnichar u) override {
    if ((u >= 0x20 && u <= 0x7E) || (u >= 0xE000 && u <= 0xF8FF)) {
      return false;
    }
    return GetIcuDelegate()->isIdeographic(u);
  }

  std::unique_ptr<SkBidiIterator> makeBidiIterator(
      const uint16_t text[],
      int count,
      SkBidiIterator::Direction dir) override {
    return GetIcuDelegate()->makeBidiIterator(text, count, dir);
  }

  std::unique_ptr<SkBidiIterator> makeBidiIterator(
      const char text[],
      int count,
      SkBidiIterator::Direction dir) override {
    return GetIcuDelegate()->makeBidiIterator(text, count, dir);
  }

  std::unique_ptr<SkBreakIterator> makeBreakIterator(const char locale[],
                                                     BreakType type) override {
    return GetIcuDelegate()->makeBreakIterator(locale, type);
  }

  std::unique_ptr<SkBreakIterator> makeBreakIterator(BreakType type) override {
    return GetIcuDelegate()->makeBreakIterator(type);
  }

  bool getBidiRegions(const char utf8[],
                      int utf8Units,
                      TextDirection dir,
                      std::vector<BidiRegion>* results) override {
    if (utf8Units <= 0) {
      return true;
    }
    if (dir == TextDirection::kLTR &&
        (IsPrintableAscii(utf8, utf8Units) ||
         IsSinglePuaUtf8(utf8, utf8Units))) {
      results->emplace_back(0, static_cast<Position>(utf8Units),
                            static_cast<BidiLevel>(0));
      return true;
    }
    return GetIcuDelegate()->getBidiRegions(utf8, utf8Units, dir, results);
  }

  bool getWords(const char utf8[],
                int utf8Units,
                const char* locale,
                std::vector<Position>* results) override {
    return GetIcuDelegate()->getWords(utf8, utf8Units, locale, results);
  }

  bool getUtf8Words(const char utf8[],
                    int utf8Units,
                    const char* locale,
                    std::vector<Position>* results) override {
    return GetIcuDelegate()->getUtf8Words(utf8, utf8Units, locale, results);
  }

  bool getSentences(const char utf8[],
                    int utf8Units,
                    const char* locale,
                    std::vector<Position>* results) override {
    return GetIcuDelegate()->getSentences(utf8, utf8Units, locale, results);
  }

  bool computeCodeUnitFlags(
      char utf8[],
      int utf8Units,
      bool replaceTabs,
      skia_private::TArray<SkUnicode::CodeUnitFlags, true>* results) override {
    if (utf8Units == 0) {
      results->clear();
      results->push_back(static_cast<CodeUnitFlags>(
          CodeUnitFlags::kSoftLineBreakBefore | CodeUnitFlags::kGraphemeStart));
      return true;
    }
    if (IsSinglePuaUtf8(utf8, utf8Units)) {
      results->clear();
      results->push_back_n(4, CodeUnitFlags::kNoCodeUnitFlag);
      const auto edge_flags = static_cast<CodeUnitFlags>(
          CodeUnitFlags::kSoftLineBreakBefore | CodeUnitFlags::kGraphemeStart);
      (*results)[0] = edge_flags;
      (*results)[3] = edge_flags;
      return true;
    }
    if (utf8Units > 0 && IsSimpleAsciiForCodeUnitFlags(utf8, utf8Units)) {
      results->clear();
      results->push_back_n(utf8Units + 1, CodeUnitFlags::kNoCodeUnitFlag);
      (*results)[0] = CodeUnitFlags::kSoftLineBreakBefore;
      for (int i = 0; i < utf8Units; ++i) {
        CodeUnitFlags flags = CodeUnitFlags::kGraphemeStart;
        const uint8_t c = static_cast<uint8_t>(utf8[i]);
        if (c == ' ') {
          flags = static_cast<CodeUnitFlags>(
              flags | CodeUnitFlags::kPartOfIntraWordBreak |
              CodeUnitFlags::kPartOfWhiteSpaceBreak);
        } else if (i > 0 && static_cast<uint8_t>(utf8[i - 1]) == ' ') {
          flags = static_cast<CodeUnitFlags>(
              flags | CodeUnitFlags::kSoftLineBreakBefore);
        }
        (*results)[i] = static_cast<CodeUnitFlags>((*results)[i] | flags);
      }
      (*results)[utf8Units] = static_cast<CodeUnitFlags>(
          CodeUnitFlags::kSoftLineBreakBefore | CodeUnitFlags::kGraphemeStart);
      return true;
    }
    return GetIcuDelegate()->computeCodeUnitFlags(utf8, utf8Units, replaceTabs,
                                                  results);
  }

  bool computeCodeUnitFlags(
      char16_t utf16[],
      int utf16Units,
      bool replaceTabs,
      skia_private::TArray<SkUnicode::CodeUnitFlags, true>* results) override {
    return GetIcuDelegate()->computeCodeUnitFlags(utf16, utf16Units,
                                                  replaceTabs, results);
  }

  void reorderVisual(const BidiLevel runLevels[],
                     int levelsCount,
                     int32_t logicalFromVisual[]) override {
    if (levelsCount <= 0) {
      return;
    }
    bool all_zero = true;
    for (int i = 0; i < levelsCount; ++i) {
      if (runLevels[i] != 0) {
        all_zero = false;
        break;
      }
    }
    if (all_zero) {
      for (int i = 0; i < levelsCount; ++i) {
        logicalFromVisual[i] = i;
      }
      return;
    }
    GetIcuDelegate()->reorderVisual(runLevels, levelsCount, logicalFromVisual);
  }
};

}  // namespace fast_unicode_detail

inline sk_sp<SkUnicode> GetSharedFastSkUnicode() {
  static const auto* kInstance =
      new sk_sp<SkUnicode>(sk_make_sp<fast_unicode_detail::FastSkUnicode>());
  return *kInstance;
}

inline void WarmUpSharedUnicodeBreakIterators() {
  SkUnicode* icu = fast_unicode_detail::FastSkUnicode::GetIcuDelegate();
  if (!icu) {
    return;
  }
  (void)icu->makeBreakIterator(nullptr, SkUnicode::BreakType::kLines);
  (void)icu->makeBreakIterator(nullptr, SkUnicode::BreakType::kGraphemes);
}

}  // namespace txt

#endif  // FLUTTER_TXT_SRC_SKIA_FAST_SK_UNICODE_H_
