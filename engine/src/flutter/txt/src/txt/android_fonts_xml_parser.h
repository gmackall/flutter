// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_TXT_SRC_TXT_ANDROID_FONTS_XML_PARSER_H_
#define FLUTTER_TXT_SRC_TXT_ANDROID_FONTS_XML_PARSER_H_

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFourByteTag.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/private/SkFixed.h"
#include "third_party/skia/include/private/SkTArray.h"
#include "third_party/skia/src/core/SkTHash.h"
#include "third_party/skia/src/ports/SkFontMgr_android_parser.h"

namespace txt {

enum class FastFontsXmlResult {
  kOk,
  kFileNotFound,
  kFallback,
};

namespace internal {

inline bool IsXmlWhitespace(char c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

inline bool IsLangSeparator(char c) {
  return c == ',' || IsXmlWhitespace(c);
}

inline SkString AsciiLowerSkString(std::string_view sv) {
  SkString out(sv.data(), sv.size());
  char* dst = out.data();
  for (size_t i = 0; i < sv.size(); ++i) {
    char c = dst[i];
    if (c >= 'A' && c <= 'Z') {
      dst[i] = static_cast<char>(c + ('a' - 'A'));
    }
  }
  return out;
}

inline bool AsciiCaseEquals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') {
      ca = static_cast<char>(ca + ('a' - 'A'));
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb = static_cast<char>(cb + ('a' - 'A'));
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

inline bool ParseNonNegativeIntView(std::string_view sv, int* value) {
  if (sv.empty()) {
    return false;
  }
  constexpr int kMax = std::numeric_limits<int>::max() / 10;
  constexpr int kDMax = std::numeric_limits<int>::max() - (kMax * 10);
  int n = 0;
  for (char c : sv) {
    if (c < '0' || c > '9') {
      return false;
    }
    int d = c - '0';
    if (n > kMax || (n == kMax && d > kDMax)) {
      return false;
    }
    n = (n * 10) + d;
  }
  *value = n;
  return true;
}

inline bool ParseFixed16View(std::string_view sv, SkFixed* value) {
  if (sv.empty()) {
    return false;
  }
  char stack_buf[64];
  if (sv.size() < sizeof(stack_buf)) {
    std::memcpy(stack_buf, sv.data(), sv.size());
    stack_buf[sv.size()] = '\0';
    return parse_fixed<16>(stack_buf, value);
  }
  std::string heap_buf(sv);
  return parse_fixed<16>(heap_buf.c_str(), value);
}

inline void ParseLangListView(std::string_view sv,
                              skia_private::TArray<SkLanguage, true>& langs) {
  size_t i = 0;
  const size_t n = sv.size();
  while (true) {
    while (i < n && IsLangSeparator(sv[i])) {
      ++i;
    }
    if (i == n) {
      break;
    }
    size_t j = i + 1;
    while (j < n && !IsLangSeparator(sv[j])) {
      ++j;
    }
    langs.emplace_back(sv.data() + i, j - i);
    i = j;
    if (i == n) {
      break;
    }
  }
}

inline bool IsValidXmlNameChar(char c) {
  return !IsXmlWhitespace(c) && c != '<' && c != '>' && c != '/' && c != '=' &&
         c != '"' && c != '\'' && c != '?' && c != '!';
}

inline bool CheckXmlDeclarationEncoding(std::string_view pi_body) {
  // If this is an XML declaration (`<?xml ...?>`), verify encoding if present
  // is UTF-8 or ASCII; otherwise fall back to Expat.
  if (pi_body.size() < 3 || !AsciiCaseEquals(pi_body.substr(0, 3), "xml")) {
    return true;
  }
  if (pi_body.size() > 3 && !IsXmlWhitespace(pi_body[3])) {
    return true;
  }
  const char* p = pi_body.data() + 3;
  const char* end = pi_body.data() + pi_body.size();
  while (p < end) {
    while (p < end && IsXmlWhitespace(*p)) {
      ++p;
    }
    if (p >= end) {
      break;
    }
    const char* name_start = p;
    while (p < end && IsValidXmlNameChar(*p)) {
      ++p;
    }
    std::string_view name(name_start, static_cast<size_t>(p - name_start));
    while (p < end && IsXmlWhitespace(*p)) {
      ++p;
    }
    if (p >= end || *p != '=') {
      return false;
    }
    ++p;
    while (p < end && IsXmlWhitespace(*p)) {
      ++p;
    }
    if (p >= end || (*p != '"' && *p != '\'')) {
      return false;
    }
    const char quote = *p++;
    const char* val_start = p;
    const char* val_end =
        static_cast<const char*>(std::memchr(p, quote, end - p));
    if (!val_end) {
      return false;
    }
    std::string_view val(val_start, static_cast<size_t>(val_end - val_start));
    p = val_end + 1;
    if (name == "encoding") {
      if (!AsciiCaseEquals(val, "utf-8") && !AsciiCaseEquals(val, "utf8") &&
          !AsciiCaseEquals(val, "us-ascii") && !AsciiCaseEquals(val, "ascii")) {
        return false;
      }
    }
  }
  return true;
}

class FontFilenameAccumulator {
 public:
  void Reset() {
    stack_len_ = 0;
    using_heap_ = false;
    heap_.clear();
  }

  void Append(const char* data, size_t len) {
    if (len == 0) {
      return;
    }
    if (!using_heap_) {
      if (stack_len_ + len <= sizeof(stack_)) {
        std::memcpy(stack_ + stack_len_, data, len);
        stack_len_ += len;
        return;
      }
      heap_.assign(stack_, stack_len_);
      using_heap_ = true;
    }
    heap_.append(data, len);
  }

  SkString FinalizeTrimmed() const {
    const char* start = using_heap_ ? heap_.data() : stack_;
    const char* end = start + (using_heap_ ? heap_.size() : stack_len_);
    while (start < end && IsXmlWhitespace(*start)) {
      ++start;
    }
    while (end > start && IsXmlWhitespace(*(end - 1))) {
      --end;
    }
    return SkString(start, static_cast<size_t>(end - start));
  }

 private:
  char stack_[256];
  size_t stack_len_ = 0;
  bool using_heap_ = false;
  std::string heap_;
};

}  // namespace internal

// Fast, single-pass streaming XML parser for Android API 21+ font configuration
// files (`/system/etc/fonts.xml` with `<familyset version=">=21">` and
// `/product/etc/fonts_customization.xml` with `<fonts-modification>`).
//
// Produces identical `FontFamily` structures to Skia's Expat-based `lmpParser`
// while avoiding Expat setup, 512-byte chunked reads, and per-token
// allocations. Returns `FastFontsXmlResult::kFallback` on pre-v21 configs,
// entity references, DOCTYPE/CDATA, non-UTF-8 encodings, or malformed XML so
// callers can fall back seamlessly to Skia's `SkFontMgr_Android_Parser`.
inline FastFontsXmlResult ParseAndroidFontsXmlBuffer(
    std::string_view xml,
    const SkString& base_path,
    bool is_fallback,
    std::vector<std::unique_ptr<FontFamily>>& families,
    skia_private::THashMap<SkString, FontFamily*>& name_index) {
  using namespace internal;

  const char* p = xml.data();
  const char* end = xml.data() + xml.size();

  // Reject embedded NUL bytes (Expat treats them as parse errors).
  if (xml.size() > 0 && std::memchr(p, '\0', xml.size()) != nullptr) {
    return FastFontsXmlResult::kFallback;
  }

  // Handle UTF-8 BOM; reject UTF-16 BOMs.
  if (end - p >= 3 && static_cast<unsigned char>(p[0]) == 0xEF &&
      static_cast<unsigned char>(p[1]) == 0xBB &&
      static_cast<unsigned char>(p[2]) == 0xBF) {
    p += 3;
  } else if (end - p >= 2 && ((static_cast<unsigned char>(p[0]) == 0xFF &&
                               static_cast<unsigned char>(p[1]) == 0xFE) ||
                              (static_cast<unsigned char>(p[0]) == 0xFE &&
                               static_cast<unsigned char>(p[1]) == 0xFF))) {
    return FastFontsXmlResult::kFallback;
  }

  enum class State : uint8_t {
    kTopLevel,
    kFamilySet,
    kFamilyList,
    kFamily,
    kFont,
    kAxis,
    kAlias,
  };

  struct Attr {
    std::string_view name;
    std::string_view value;
  };
  constexpr size_t kMaxAttrs = 16;

  State state_stack[8];
  int state_top = 0;
  state_stack[0] = State::kTopLevel;
  std::string_view root_tag;
  bool root_seen = false;

  int depth = 0;
  int skip_depth = 0;  // 0 when not skipping; otherwise element depth to resume.

  SkString current_family_list;
  std::unique_ptr<FontFamily> current_family;
  FontFileInfo* current_font = nullptr;
  FontFilenameAccumulator font_filename;

  auto register_family_name = [&](const SkString& name, FontFamily* fam) {
    if (!name_index.find(name)) {
      name_index.set(name, fam);
    }
  };

  auto expected_tag_for_state = [&](State s) -> std::string_view {
    switch (s) {
      case State::kFamilySet:
        return root_tag;
      case State::kFamilyList:
        return "family-list";
      case State::kFamily:
        return "family";
      case State::kFont:
        return "font";
      case State::kAxis:
        return "axis";
      case State::kAlias:
        return "alias";
      case State::kTopLevel:
        return "";
    }
  };

  auto finish_state = [&](State s) {
    switch (s) {
      case State::kFont:
        if (current_font) {
          current_font->fFileName = font_filename.FinalizeTrimmed();
          current_font = nullptr;
        }
        font_filename.Reset();
        break;
      case State::kFamily:
        if (current_family) {
          FontFamily* raw = current_family.get();
          for (const SkString& name : raw->fNames) {
            register_family_name(name, raw);
          }
          families.push_back(std::move(current_family));
        }
        break;
      case State::kFamilyList:
        current_family_list.reset();
        break;
      case State::kTopLevel:
      case State::kFamilySet:
      case State::kAxis:
      case State::kAlias:
        break;
    }
  };

  auto handle_axis = [&](const Attr* attrs, size_t attr_count) {
    if (!current_font) {
      return;
    }
    SkFourByteTag axis_tag = SkSetFourByteTag('\0', '\0', '\0', '\0');
    SkFixed axis_style_value = 0;
    bool tag_valid = false;
    bool value_valid = false;
    for (size_t i = 0; i < attr_count; ++i) {
      if (attrs[i].name == "tag") {
        std::string_view v = attrs[i].value;
        if (v.size() == 4) {
          axis_tag = SkSetFourByteTag(v[0], v[1], v[2], v[3]);
          tag_valid = true;
          for (int j = 0; j < current_font->fVariationDesignPosition.size();
               ++j) {
            if (current_font->fVariationDesignPosition[j].axis == axis_tag) {
              tag_valid = false;
              break;
            }
          }
        }
      } else if (attrs[i].name == "stylevalue") {
        if (ParseFixed16View(attrs[i].value, &axis_style_value)) {
          value_valid = true;
        }
      }
    }
    if (tag_valid && value_valid) {
      if (current_font->fVariationDesignPosition.empty()) {
        current_font->fVariationDesignPosition.reserve(4);
      }
      auto& coord = current_font->fVariationDesignPosition.push_back();
      coord.axis = axis_tag;
      coord.value = SkFixedToScalar(axis_style_value);
    }
  };

  auto handle_font_start = [&](const Attr* attrs, size_t attr_count) {
    FontFileInfo parsed;
    std::string_view fallback_for;
    for (size_t i = 0; i < attr_count; ++i) {
      std::string_view name = attrs[i].name;
      std::string_view val = attrs[i].value;
      if (name == "weight") {
        ParseNonNegativeIntView(val, &parsed.fWeight);
      } else if (name == "style") {
        if (val == "normal") {
          parsed.fStyle = FontFileInfo::Style::kNormal;
        } else if (val == "italic") {
          parsed.fStyle = FontFileInfo::Style::kItalic;
        }
      } else if (name == "index") {
        ParseNonNegativeIntView(val, &parsed.fIndex);
      } else if (name == "fallbackFor") {
        fallback_for = val;
      }
    }
    if (!fallback_for.empty()) {
      SkString key(fallback_for.data(), fallback_for.size());
      std::unique_ptr<FontFamily>* fb =
          current_family->fallbackFamilies.find(key);
      if (!fb) {
        auto new_fb =
            std::make_unique<FontFamily>(current_family->fBasePath, true);
        new_fb->fLanguages = current_family->fLanguages;
        new_fb->fVariant = current_family->fVariant;
        new_fb->fOrder = current_family->fOrder;
        new_fb->fFallbackFor = key;
        fb = current_family->fallbackFamilies.set(key, std::move(new_fb));
      }
      current_font = &(*fb)->fFonts.emplace_back(std::move(parsed));
    } else {
      current_font = &current_family->fFonts.emplace_back(std::move(parsed));
    }
    font_filename.Reset();
  };

  auto handle_family_start = [&](const Attr* attrs, size_t attr_count) {
    current_family = std::make_unique<FontFamily>(base_path, true);
    if (!current_family_list.isEmpty()) {
      current_family->fNames.push_back().set(current_family_list);
      current_family->fIsFallbackFont = false;
    }
    for (size_t i = 0; i < attr_count; ++i) {
      std::string_view name = attrs[i].name;
      std::string_view val = attrs[i].value;
      if (name == "name") {
        current_family->fNames.push_back(AsciiLowerSkString(val));
        current_family->fIsFallbackFont = false;
      } else if (name == "lang") {
        ParseLangListView(val, current_family->fLanguages);
      } else if (name == "variant") {
        if (val == "elegant") {
          current_family->fVariant = kElegant_FontVariant;
        } else if (val == "compact") {
          current_family->fVariant = kCompact_FontVariant;
        }
      }
    }
  };

  auto handle_family_list_start = [&](const Attr* attrs, size_t attr_count) {
    for (size_t i = 0; i < attr_count; ++i) {
      if (attrs[i].name == "name") {
        current_family_list = AsciiLowerSkString(attrs[i].value);
      }
    }
  };

  auto handle_alias_start = [&](const Attr* attrs, size_t attr_count) {
    SkString alias_name;
    SkString to_name;
    int weight = 0;
    for (size_t i = 0; i < attr_count; ++i) {
      std::string_view name = attrs[i].name;
      std::string_view val = attrs[i].value;
      if (name == "name") {
        alias_name = AsciiLowerSkString(val);
      } else if (name == "to") {
        to_name = AsciiLowerSkString(val);
      } else if (name == "weight") {
        ParseNonNegativeIntView(val, &weight);
      }
    }
    FontFamily** target_ptr = name_index.find(to_name);
    if (!target_ptr || !*target_ptr) {
      return;
    }
    FontFamily* target = *target_ptr;
    if (weight != 0) {
      auto fam = std::make_unique<FontFamily>(target->fBasePath, is_fallback);
      fam->fNames.push_back().set(alias_name);
      for (int i = 0; i < target->fFonts.size(); ++i) {
        if (target->fFonts[i].fWeight == weight) {
          fam->fFonts.push_back(target->fFonts[i]);
        }
      }
      FontFamily* raw = fam.get();
      families.push_back(std::move(fam));
      register_family_name(alias_name, raw);
    } else {
      target->fNames.push_back().set(alias_name);
      register_family_name(alias_name, target);
    }
  };

  while (p < end) {
    if (*p != '<') {
      const char* next_lt =
          static_cast<const char*>(std::memchr(p, '<', end - p));
      const char* text_end = next_lt ? next_lt : end;
      const size_t text_len = static_cast<size_t>(text_end - p);
      if (skip_depth == 0) {
        if (state_stack[state_top] == State::kFont) {
          if (std::memchr(p, '&', text_len) != nullptr) {
            return FastFontsXmlResult::kFallback;
          }
          font_filename.Append(p, text_len);
        } else if (depth == 0) {
          for (const char* q = p; q < text_end; ++q) {
            if (!IsXmlWhitespace(*q)) {
              return FastFontsXmlResult::kFallback;
            }
          }
        }
      }
      p = text_end;
      continue;
    }

    // *p == '<'
    if (p + 1 >= end) {
      return FastFontsXmlResult::kFallback;
    }
    const char next = p[1];

    // Comment (`<!-- ... -->`) or declaration (`<!...`).
    if (next == '!') {
      if (end - p >= 4 && p[2] == '-' && p[3] == '-') {
        const char* cur = p + 4;
        const char* close = nullptr;
        while (cur + 2 < end) {
          const char* dash =
              static_cast<const char*>(std::memchr(cur, '-', end - cur));
          if (!dash || dash + 2 >= end) {
            return FastFontsXmlResult::kFallback;
          }
          if (dash[1] == '-' && dash[2] == '>') {
            close = dash + 3;
            break;
          }
          cur = dash + 1;
        }
        if (!close) {
          return FastFontsXmlResult::kFallback;
        }
        p = close;
        continue;
      }
      // <!DOCTYPE, <!ENTITY, <![CDATA[ -> fall back to Expat.
      return FastFontsXmlResult::kFallback;
    }

    // Processing instruction (`<? ... ?>`).
    if (next == '?') {
      const char* body_start = p + 2;
      const char* cur = body_start;
      const char* close = nullptr;
      while (cur + 1 < end) {
        const char* qm =
            static_cast<const char*>(std::memchr(cur, '?', end - cur));
        if (!qm || qm + 1 >= end) {
          return FastFontsXmlResult::kFallback;
        }
        if (qm[1] == '>') {
          if (!CheckXmlDeclarationEncoding(
                  std::string_view(body_start,
                                   static_cast<size_t>(qm - body_start)))) {
            return FastFontsXmlResult::kFallback;
          }
          close = qm + 2;
          break;
        }
        cur = qm + 1;
      }
      if (!close) {
        return FastFontsXmlResult::kFallback;
      }
      p = close;
      continue;
    }

    // End tag (`</name>`).
    if (next == '/') {
      p += 2;
      const char* name_start = p;
      while (p < end && IsValidXmlNameChar(*p)) {
        ++p;
      }
      std::string_view tag_name(name_start,
                                static_cast<size_t>(p - name_start));
      if (tag_name.empty()) {
        return FastFontsXmlResult::kFallback;
      }
      while (p < end && IsXmlWhitespace(*p)) {
        ++p;
      }
      if (p >= end || *p != '>') {
        return FastFontsXmlResult::kFallback;
      }
      ++p;

      if (depth == 0) {
        return FastFontsXmlResult::kFallback;
      }
      --depth;

      if (skip_depth == 0) {
        if (state_top == 0 ||
            tag_name != expected_tag_for_state(state_stack[state_top])) {
          return FastFontsXmlResult::kFallback;
        }
        finish_state(state_stack[state_top]);
        --state_top;
      } else if (skip_depth == depth + 1) {
        skip_depth = 0;
      }
      continue;
    }

    // Start tag (`<name ...>` or `<name .../>`).
    ++p;
    const char* name_start = p;
    while (p < end && IsValidXmlNameChar(*p)) {
      ++p;
    }
    std::string_view tag_name(name_start, static_cast<size_t>(p - name_start));
    if (tag_name.empty()) {
      return FastFontsXmlResult::kFallback;
    }

    Attr attrs[kMaxAttrs];
    size_t attr_count = 0;
    bool self_closing = false;

    while (true) {
      const bool had_ws = (p < end && IsXmlWhitespace(*p));
      while (p < end && IsXmlWhitespace(*p)) {
        ++p;
      }
      if (p >= end) {
        return FastFontsXmlResult::kFallback;
      }
      if (*p == '>') {
        ++p;
        break;
      }
      if (*p == '/') {
        if (p + 1 >= end || p[1] != '>') {
          return FastFontsXmlResult::kFallback;
        }
        self_closing = true;
        p += 2;
        break;
      }
      if (!had_ws) {
        return FastFontsXmlResult::kFallback;
      }
      const char* attr_start = p;
      while (p < end && IsValidXmlNameChar(*p)) {
        ++p;
      }
      std::string_view attr_name(attr_start,
                                 static_cast<size_t>(p - attr_start));
      if (attr_name.empty()) {
        return FastFontsXmlResult::kFallback;
      }
      while (p < end && IsXmlWhitespace(*p)) {
        ++p;
      }
      if (p >= end || *p != '=') {
        return FastFontsXmlResult::kFallback;
      }
      ++p;
      while (p < end && IsXmlWhitespace(*p)) {
        ++p;
      }
      if (p >= end || (*p != '"' && *p != '\'')) {
        return FastFontsXmlResult::kFallback;
      }
      const char quote = *p++;
      const char* val_start = p;
      const bool check_ws = (attr_name != "lang");
      while (p < end) {
        const char c = *p;
        if (c == quote) {
          break;
        }
        if (c == '&' || c == '<') {
          return FastFontsXmlResult::kFallback;
        }
        if (check_ws && (c == '\n' || c == '\r' || c == '\t')) {
          return FastFontsXmlResult::kFallback;
        }
        ++p;
      }
      if (p >= end) {
        return FastFontsXmlResult::kFallback;
      }
      const size_t val_len = static_cast<size_t>(p - val_start);
      if (attr_count >= kMaxAttrs) {
        return FastFontsXmlResult::kFallback;
      }
      for (size_t i = 0; i < attr_count; ++i) {
        if (attrs[i].name == attr_name) {
          return FastFontsXmlResult::kFallback;
        }
      }
      attrs[attr_count++] = Attr{attr_name, std::string_view(val_start, val_len)};
      ++p;
    }

    if (skip_depth == 0) {
      const State parent = state_stack[state_top];
      bool pushed = false;
      State child = State::kTopLevel;

      switch (parent) {
        case State::kTopLevel: {
          if (root_seen) {
            return FastFontsXmlResult::kFallback;
          }
          root_seen = true;
          if (tag_name == "familyset") {
            int version = 0;
            bool has_valid_v21 = false;
            for (size_t i = 0; i < attr_count; ++i) {
              if (attrs[i].name == "version") {
                if (ParseNonNegativeIntView(attrs[i].value, &version) &&
                    version >= 21) {
                  has_valid_v21 = true;
                }
              }
            }
            if (!has_valid_v21) {
              // Pre-v21 (JB) format -> let Skia's Expat parser handle it.
              return FastFontsXmlResult::kFallback;
            }
            root_tag = "familyset";
            child = State::kFamilySet;
            pushed = true;
          } else if (tag_name == "fonts-modification") {
            root_tag = "fonts-modification";
            child = State::kFamilySet;
            pushed = true;
          } else {
            return FastFontsXmlResult::kFallback;
          }
          break;
        }
        case State::kFamilySet:
          if (tag_name == "family") {
            handle_family_start(attrs, attr_count);
            child = State::kFamily;
            pushed = true;
          } else if (tag_name == "family-list") {
            handle_family_list_start(attrs, attr_count);
            child = State::kFamilyList;
            pushed = true;
          } else if (tag_name == "alias") {
            handle_alias_start(attrs, attr_count);
            child = State::kAlias;
            pushed = true;
          }
          break;
        case State::kFamilyList:
          if (tag_name == "family") {
            handle_family_start(attrs, attr_count);
            child = State::kFamily;
            pushed = true;
          }
          break;
        case State::kFamily:
          if (tag_name == "font") {
            handle_font_start(attrs, attr_count);
            child = State::kFont;
            pushed = true;
          }
          break;
        case State::kFont:
          if (tag_name == "axis") {
            handle_axis(attrs, attr_count);
            child = State::kAxis;
            pushed = true;
          }
          break;
        case State::kAxis:
        case State::kAlias:
          break;
      }

      if (pushed) {
        if (self_closing) {
          finish_state(child);
        } else {
          state_stack[++state_top] = child;
          ++depth;
        }
      } else if (!self_closing) {
        ++depth;
        skip_depth = depth;
      }
    } else if (!self_closing) {
      ++depth;
    }
  }

  if (depth != 0 || state_top != 0 || !root_seen) {
    return FastFontsXmlResult::kFallback;
  }
  return FastFontsXmlResult::kOk;
}

inline FastFontsXmlResult ParseAndroidFontsXmlFile(
    const char* path,
    const SkString& base_path,
    bool is_fallback,
    std::vector<std::unique_ptr<FontFamily>>& families,
    skia_private::THashMap<SkString, FontFamily*>& name_index) {
  int fd = -1;
  do {
    fd = open(path, O_RDONLY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    return (errno == ENOENT || errno == EACCES || errno == EPERM ||
            errno == ENOTDIR)
               ? FastFontsXmlResult::kFileNotFound
               : FastFontsXmlResult::kFallback;
  }

  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 4 * 1024 * 1024) {
    close(fd);
    return FastFontsXmlResult::kFallback;
  }

  const size_t file_size = static_cast<size_t>(st.st_size);
  std::unique_ptr<char[]> buffer(new char[file_size + 1]);
  size_t total_read = 0;
  while (total_read <= file_size) {
    ssize_t n =
        read(fd, buffer.get() + total_read, (file_size + 1) - total_read);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      close(fd);
      return FastFontsXmlResult::kFallback;
    }
    if (n == 0) {
      break;
    }
    total_read += static_cast<size_t>(n);
  }
  close(fd);

  if (total_read != file_size) {
    return FastFontsXmlResult::kFallback;
  }

  return ParseAndroidFontsXmlBuffer(
      std::string_view(buffer.get(), total_read), base_path, is_fallback,
      families, name_index);
}

inline bool LoadAndroidSystemFontFamiliesFast(
    std::vector<std::unique_ptr<FontFamily>>& families,
    const char* system_fonts_xml = "/system/etc/fonts.xml",
    const char* product_customization_xml =
        "/product/etc/fonts_customization.xml") {
  const size_t initial_count = families.size();
  const char* android_root = std::getenv("ANDROID_ROOT");
  SkString base_path(android_root ? android_root : "");
  base_path.append("/fonts/");

  if (families.empty()) {
    families.reserve(256);
  }
  skia_private::THashMap<SkString, FontFamily*> name_index;

  FastFontsXmlResult sys_res = ParseAndroidFontsXmlFile(
      system_fonts_xml, base_path, /*is_fallback=*/false, families, name_index);
  if (sys_res != FastFontsXmlResult::kOk || families.size() == initial_count) {
    families.resize(initial_count);
    return false;
  }

  if (product_customization_xml) {
    FastFontsXmlResult cust_res = ParseAndroidFontsXmlFile(
        product_customization_xml, base_path, /*is_fallback=*/false, families,
        name_index);
    if (cust_res == FastFontsXmlResult::kFallback) {
      // Roll back completely (including any alias mutations on earlier
      // families) so Skia's Expat parser can parse both files cleanly.
      families.resize(initial_count);
      return false;
    }
  }
  return true;
}

}  // namespace txt

#endif  // FLUTTER_TXT_SRC_TXT_ANDROID_FONTS_XML_PARSER_H_
