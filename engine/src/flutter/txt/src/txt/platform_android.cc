// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "txt/platform.h"

#if defined(SK_FONTMGR_ANDROID_AVAILABLE)
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "flutter/fml/trace_event.h"
#include "third_party/icu/source/common/unicode/uchar.h"
#include "third_party/icu/source/common/unicode/uscript.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkFontScanner.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkRefCnt.h"
#include "third_party/skia/include/core/SkSpan.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/ports/SkFontMgr_android.h"
#include "third_party/skia/include/ports/SkFontScanner_FreeType.h"
#include "third_party/skia/include/private/SkMutex.h"
#include "third_party/skia/include/private/SkOnce.h"
#include "third_party/skia/include/private/SkTArray.h"
#include "third_party/skia/src/core/SkFontDescriptor.h"
#include "third_party/skia/src/core/SkTHash.h"
#include "third_party/skia/src/ports/SkFontMgr_android_parser.h"
#include "third_party/skia/src/ports/SkTypeface_proxy.h"
#include "txt/android_fonts_xml_parser.h"
#endif

#if defined(SK_FONTMGR_FREETYPE_EMPTY_AVAILABLE)
#include "third_party/skia/include/ports/SkFontMgr_empty.h"
#endif

namespace txt {

#if defined(SK_FONTMGR_ANDROID_AVAILABLE)
namespace {

using skia_private::STArray;
using skia_private::TArray;
using skia_private::THashMap;
using skia_private::THashSet;

SkString AsciiToLower(const char* str) {
  if (!str) {
    return SkString();
  }
  SkString lower(str);
  for (size_t i = 0; i < lower.size(); ++i) {
    char c = lower[i];
    if (c >= 'A' && c <= 'Z') {
      lower[i] = static_cast<char>(c + ('a' - 'A'));
    }
  }
  return lower;
}

bool ContainsAsciiCaseInsensitive(const SkString& haystack,
                                  const char* needle) {
  if (haystack.isEmpty() || !needle || *needle == '\0') {
    return false;
  }
  SkString lower = AsciiToLower(haystack.c_str());
  return strstr(lower.c_str(), needle) != nullptr;
}

std::unique_ptr<SkStreamAsset> OpenFontStream(const char* path) {
  if (!path) {
    return nullptr;
  }
  if (sk_sp<SkData> data = SkData::MakeFromFileName(path)) {
    return SkMemoryStream::Make(std::move(data));
  }
  return SkStream::MakeFromFile(path);
}

int WidthFromOpenTypeAxis(float wdth) {
  if (wdth <= 56.25f) {
    return SkFontStyle::kUltraCondensed_Width;
  }
  if (wdth <= 68.75f) {
    return SkFontStyle::kExtraCondensed_Width;
  }
  if (wdth <= 81.25f) {
    return SkFontStyle::kCondensed_Width;
  }
  if (wdth <= 93.75f) {
    return SkFontStyle::kSemiCondensed_Width;
  }
  if (wdth <= 106.25f) {
    return SkFontStyle::kNormal_Width;
  }
  if (wdth <= 118.75f) {
    return SkFontStyle::kSemiExpanded_Width;
  }
  if (wdth <= 137.5f) {
    return SkFontStyle::kExpanded_Width;
  }
  if (wdth <= 175.0f) {
    return SkFontStyle::kExtraExpanded_Width;
  }
  return SkFontStyle::kUltraExpanded_Width;
}

bool CanInferStyleFromXml(const SkString* canonical_family_name,
                          const FontFileInfo& font_file,
                          int* out_width) {
  if (font_file.fWeight == 0 ||
      font_file.fStyle == FontFileInfo::Style::kAuto) {
    return false;
  }
  constexpr SkFourByteTag kWdthTag = SkSetFourByteTag('w', 'd', 't', 'h');
  for (const auto& coord : font_file.fVariationDesignPosition) {
    if (coord.axis == kWdthTag) {
      *out_width = WidthFromOpenTypeAxis(coord.value);
      return true;
    }
  }
  auto has_non_normal_width_hint = [](const SkString& s) {
    return ContainsAsciiCaseInsensitive(s, "condensed") ||
           ContainsAsciiCaseInsensitive(s, "narrow") ||
           ContainsAsciiCaseInsensitive(s, "expanded") ||
           ContainsAsciiCaseInsensitive(s, "compressed");
  };
  if (has_non_normal_width_hint(font_file.fFileName) ||
      (canonical_family_name &&
       has_non_normal_width_hint(*canonical_family_name))) {
    return false;
  }
  *out_width = SkFontStyle::kNormal_Width;
  return true;
}

bool IsReadableRegularFontFile(const char* path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 12;
}

class ThreadSafeLazyStreamCache {
 public:
  sk_sp<SkTypeface_proxy::SharedLazyStream> GetOrCreate(
      const SkString& path_name) {
    SkAutoMutexExclusive lock(mutex_);
    sk_sp<SkTypeface_proxy::SharedLazyStream>* existing =
        streams_.find(path_name);
    if (existing) {
      return *existing;
    }
    sk_sp<SkTypeface_proxy::SharedLazyStream> created =
        sk_make_sp<SkTypeface_proxy::SharedLazyStream>(path_name);
    streams_.set(path_name, created);
    return created;
  }

 private:
  SkMutex mutex_;
  THashMap<SkString, sk_sp<SkTypeface_proxy::SharedLazyStream>> streams_;
};

class LazyTypefaceAndroidSystem : public SkTypeface_proxy {
 public:
  static sk_sp<LazyTypefaceAndroidSystem> Make(
      sk_sp<SkTypeface> real_typeface,
      const SkFontStyle& style,
      bool is_fixed_pitch,
      const SkString& family_name,
      const SkString& resource_name,
      SkSpan<const SkALanguage> lang,
      FontVariant variant_style) {
    SkASSERT(real_typeface);
    return sk_sp<LazyTypefaceAndroidSystem>(new LazyTypefaceAndroidSystem(
        std::move(real_typeface), style, is_fixed_pitch, family_name,
        resource_name, lang, variant_style));
  }

  static sk_sp<LazyTypefaceAndroidSystem> MakeLazy(
      SkTypeface_proxy::LazyDescriptor lazy,
      const SkFontStyle& style,
      bool is_fixed_pitch,
      bool has_fixed_pitch,
      const SkString& family_name,
      const SkString& resource_name,
      SkSpan<const SkALanguage> lang,
      FontVariant variant_style) {
    return sk_sp<LazyTypefaceAndroidSystem>(new LazyTypefaceAndroidSystem(
        std::move(lazy), style, is_fixed_pitch, has_fixed_pitch, family_name,
        resource_name, lang, variant_style));
  }

  const SkString fFamilyName;
  const SkString fResourceName;
  const STArray<4, SkALanguage, true> fLang;
  const FontVariant fVariantStyle;
  const bool fHasFixedPitch;

 protected:
  LazyTypefaceAndroidSystem(sk_sp<SkTypeface> real_typeface,
                            const SkFontStyle& style,
                            bool is_fixed_pitch,
                            const SkString& family_name,
                            const SkString& resource_name,
                            SkSpan<const SkALanguage> lang,
                            FontVariant variant_style)
      : SkTypeface_proxy(std::move(real_typeface), style, is_fixed_pitch),
        fFamilyName(family_name),
        fResourceName(resource_name),
        fLang(lang),
        fVariantStyle(variant_style),
        fHasFixedPitch(true) {}

  LazyTypefaceAndroidSystem(SkTypeface_proxy::LazyDescriptor lazy,
                            const SkFontStyle& style,
                            bool is_fixed_pitch,
                            bool has_fixed_pitch,
                            const SkString& family_name,
                            const SkString& resource_name,
                            SkSpan<const SkALanguage> lang,
                            FontVariant variant_style)
      : SkTypeface_proxy(std::move(lazy), style, is_fixed_pitch),
        fFamilyName(family_name),
        fResourceName(resource_name),
        fLang(lang),
        fVariantStyle(variant_style),
        fHasFixedPitch(has_fixed_pitch) {}

  void onGetFamilyName(SkString* family_name) const override {
    if (!fFamilyName.isEmpty()) {
      *family_name = fFamilyName;
    } else {
      SkTypeface_proxy::onGetFamilyName(family_name);
    }
  }

  int onGetResourceName(SkString* resource_name) const override {
    if (resource_name) {
      *resource_name = fResourceName;
    }
    return fResourceName.isEmpty() ? 0 : 1;
  }

  sk_sp<SkTypeface> onMakeClone(const SkFontArguments& args) const override {
    auto proxy = SkTypeface_proxy::onMakeClone(args);
    if (proxy == nullptr) {
      return nullptr;
    }
    return LazyTypefaceAndroidSystem::Make(
        std::move(proxy), this->fontStyle(), this->isFixedPitch(), fFamilyName,
        fResourceName, fLang, fVariantStyle);
  }

  void onGetFontDescriptor(SkFontDescriptor* desc,
                           bool* serialize) const override {
    SkTypeface_proxy::onGetFontDescriptor(desc, serialize);
    SkASSERT(desc);
    SkASSERT(serialize);
    if (!fFamilyName.isEmpty()) {
      desc->setFamilyName(fFamilyName.c_str());
    }
    desc->setStyle(this->fontStyle());
    *serialize = false;
  }

  SkFontStyle onGetFontStyle() const override {
    return SkTypeface::onGetFontStyle();
  }

  bool onGetFixedPitch() const override {
    return fHasFixedPitch ? SkTypeface::onGetFixedPitch()
                          : SkTypeface_proxy::onGetFixedPitch();
  }
};

template <typename D, typename S>
sk_sp<D> sk_sp_static_cast(sk_sp<S>&& s) {
  return sk_sp<D>(static_cast<D*>(s.release()));
}

class LazyFontStyleSetAndroid : public SkFontStyleSet {
 public:
  LazyFontStyleSetAndroid(
      std::unique_ptr<FontFamily> family,
      std::shared_ptr<const SkFontScanner> scanner,
      std::shared_ptr<ThreadSafeLazyStreamCache> lazy_streams)
      : scanner_(std::move(scanner)),
        lazy_streams_(std::move(lazy_streams)),
        fallback_for_(family->fFallbackFor),
        variant_style_(family->fVariant == kDefault_FontVariant
                           ? (kCompact_FontVariant | kElegant_FontVariant)
                           : family->fVariant),
        pending_family_(std::move(family)) {
    for (const SkLanguage& tag : pending_family_->fLanguages) {
      lang_.emplace_back(tag.getTag().c_str());
    }
  }

  const SkString& fallback_for() const { return fallback_for_; }
  FontVariant variant_style() const { return variant_style_; }
  bool has_no_lang() const { return lang_.empty(); }

  bool matches_lang(const SkALanguage& lang_tag,
                    SkALanguage::Match match) const {
    return std::any_of(lang_.begin(), lang_.end(), [&](const SkALanguage& l) {
      return l.matches(lang_tag, match);
    });
  }

  int count() override {
    EnsureInitialized();
    return styles_.size();
  }

  void getStyle(int index, SkFontStyle* style, SkString* name) override {
    EnsureInitialized();
    if (index < 0 || styles_.size() <= index) {
      return;
    }
    if (style) {
      *style = styles_[index]->fontStyle();
    }
    if (name) {
      name->reset();
    }
  }

  sk_sp<SkTypeface> createTypeface(int index) override {
    EnsureInitialized();
    if (index < 0 || styles_.size() <= index) {
      return nullptr;
    }
    return styles_[index];
  }

  sk_sp<LazyTypefaceAndroidSystem> matchAStyle(const SkFontStyle& pattern) {
    EnsureInitialized();
    if (styles_.empty()) {
      return nullptr;
    }
    return sk_sp_static_cast<LazyTypefaceAndroidSystem>(
        this->matchStyleCSS3(pattern));
  }

  sk_sp<SkTypeface> matchStyle(const SkFontStyle& pattern) override {
    return this->matchAStyle(pattern);
  }

 private:
  void EnsureInitialized() {
    init_once_([this]() { InitializeUnlocked(); });
  }

  void InitializeUnlocked() {
    if (!pending_family_) {
      return;
    }
    const FontFamily& family = *pending_family_;
    const SkString* canonical_family_name = nullptr;
    if (!family.fNames.empty()) {
      canonical_family_name = &family.fNames[0];
    }

    THashMap<SkString, bool> path_exists;
    THashMap<SkString, std::unique_ptr<SkStreamAsset>> stream_for_path;
    for (int i = 0; i < family.fFonts.size(); ++i) {
      const FontFileInfo& font_file = family.fFonts[i];

      SkString path_name(family.fBasePath);
      path_name.append(font_file.fFileName);

      int inferred_width = SkFontStyle::kNormal_Width;
      if (CanInferStyleFromXml(canonical_family_name, font_file,
                               &inferred_width)) {
        bool* exists_ptr = path_exists.find(path_name);
        if (!exists_ptr) {
          exists_ptr = path_exists.set(
              path_name, IsReadableRegularFontFile(path_name.c_str()));
        }
        if (!*exists_ptr) {
          continue;
        }

        SkFontStyle::Slant slant =
            font_file.fStyle == FontFileInfo::Style::kItalic
                ? SkFontStyle::kItalic_Slant
                : SkFontStyle::kUpright_Slant;
        SkFontStyle font_style(font_file.fWeight, inferred_width, slant);
        SkString family_name =
            canonical_family_name ? *canonical_family_name : SkString();
        SkTypeface_proxy::LazyDescriptor lazy{
            lazy_streams_->GetOrCreate(path_name),
            font_file.fIndex,
            {font_file.fVariationDesignPosition.begin(),
             font_file.fVariationDesignPosition.size()},
            scanner_,
        };
        styles_.push_back(LazyTypefaceAndroidSystem::MakeLazy(
            std::move(lazy), font_style, /*is_fixed_pitch=*/false,
            /*has_fixed_pitch=*/false, family_name, path_name, lang_,
            variant_style_));
        continue;
      }

      std::unique_ptr<SkStreamAsset>* stream_ptr =
          stream_for_path.find(path_name);
      if (!stream_ptr) {
        stream_ptr = stream_for_path.set(
            path_name, OpenFontStream(path_name.c_str()));
      }
      if (!*stream_ptr) {
        continue;
      }
      std::unique_ptr<SkStreamAsset> stream = (*stream_ptr)->duplicate();
      if (!stream) {
        continue;
      }

      SkFontArguments::VariationPosition position = {
          font_file.fVariationDesignPosition.begin(),
          font_file.fVariationDesignPosition.size(),
      };
      auto proxy = scanner_->MakeFromStream(
          std::move(stream), SkFontArguments()
                                 .setCollectionIndex(font_file.fIndex)
                                 .setVariationDesignPosition(position));
      if (!proxy) {
        continue;
      }

      SkString family_name;
      if (canonical_family_name != nullptr) {
        family_name = *canonical_family_name;
      } else {
        proxy->getFamilyName(&family_name);
      }

      SkFontStyle font_style = proxy->fontStyle();
      int weight =
          font_file.fWeight != 0 ? font_file.fWeight : font_style.weight();
      SkFontStyle::Slant slant = font_style.slant();
      switch (font_file.fStyle) {
        case FontFileInfo::Style::kAuto:
          slant = font_style.slant();
          break;
        case FontFileInfo::Style::kNormal:
          slant = SkFontStyle::kUpright_Slant;
          break;
        case FontFileInfo::Style::kItalic:
          slant = SkFontStyle::kItalic_Slant;
          break;
      }
      font_style = SkFontStyle(weight, font_style.width(), slant);
      const bool is_fixed_pitch = proxy->isFixedPitch();

      // Drop the scanned typeface (and its mmap/font data) until actually used.
      proxy.reset();
      SkTypeface_proxy::LazyDescriptor lazy{
          lazy_streams_->GetOrCreate(path_name),
          font_file.fIndex,
          {font_file.fVariationDesignPosition.begin(),
           font_file.fVariationDesignPosition.size()},
          scanner_,
      };
      styles_.push_back(LazyTypefaceAndroidSystem::MakeLazy(
          std::move(lazy), font_style, is_fixed_pitch, /*has_fixed_pitch=*/true,
          family_name, path_name, lang_, variant_style_));
    }

    pending_family_.reset();
  }

  std::shared_ptr<const SkFontScanner> scanner_;
  std::shared_ptr<ThreadSafeLazyStreamCache> lazy_streams_;
  SkString fallback_for_;
  STArray<4, SkALanguage, true> lang_;
  FontVariant variant_style_;
  std::unique_ptr<FontFamily> pending_family_;
  SkOnce init_once_;
  TArray<sk_sp<LazyTypefaceAndroidSystem>> styles_;
};

struct LazyNameToFamily {
  SkString name;
  LazyFontStyleSetAndroid* style_set;
};

// A drop-in replacement for SkFontMgr_New_Android that parses Android's
// fonts.xml once up front via a single-read streaming XML parser and defers
// per-family file opening and FreeType header scanning until a family is
// actually queried.
class LazySkFontMgrAndroid : public SkFontMgr {
 public:
  explicit LazySkFontMgrAndroid(std::unique_ptr<SkFontScanner> scanner)
      : scanner_(std::move(scanner)),
        lazy_streams_(std::make_shared<ThreadSafeLazyStreamCache>()) {
    TRACE_EVENT0("flutter", "LazySkFontMgrAndroid::Create");
    std::vector<std::unique_ptr<FontFamily>> families;
    {
      TRACE_EVENT0("flutter", "ParseAndroidSystemFontsXml");
      if (!LoadAndroidSystemFontFamiliesFast(families)) {
        SkFontMgr_Android_Parser::GetSystemFontFamilies(families);
      }
    }
    BuildNameToFamilyMap(families);
    FindDefaultStyleSet();
  }

 protected:
  int onCountFamilies() const override { return name_to_family_map_.size(); }

  void onGetFamilyName(int index, SkString* family_name) const override {
    if (index < 0 || name_to_family_map_.size() <= index) {
      family_name->reset();
      return;
    }
    family_name->set(name_to_family_map_[index].name);
  }

  sk_sp<SkFontStyleSet> onCreateStyleSet(int index) const override {
    if (index < 0 || name_to_family_map_.size() <= index) {
      return nullptr;
    }
    return sk_ref_sp(name_to_family_map_[index].style_set);
  }

  sk_sp<SkFontStyleSet> onMatchFamily(const char family_name[]) const override {
    if (!family_name) {
      return nullptr;
    }
    SkString lower = AsciiToLower(family_name);
    for (int i = 0; i < name_to_family_map_.size(); ++i) {
      if (name_to_family_map_[i].name.equals(lower)) {
        LazyFontStyleSetAndroid* set = name_to_family_map_[i].style_set;
        return set->count() > 0 ? sk_ref_sp(set) : nullptr;
      }
    }
    for (int i = 0; i < fallback_name_to_family_map_.size(); ++i) {
      if (fallback_name_to_family_map_[i].name.equals(lower)) {
        LazyFontStyleSetAndroid* set =
            fallback_name_to_family_map_[i].style_set;
        return set->count() > 0 ? sk_ref_sp(set) : nullptr;
      }
    }
    return nullptr;
  }

  sk_sp<SkTypeface> onMatchFamilyStyle(
      const char family_name[],
      const SkFontStyle& style) const override {
    sk_sp<SkFontStyleSet> sset(this->matchFamily(family_name));
    return sset ? sset->matchStyle(style) : nullptr;
  }

  struct CharacterProbeContext {
    THashSet<const SkTypeface*> visited;
    SkTypeface_proxy::TransientStreamCache stream_cache;
  };

  using Matcher = bool (*)(const SkString& family_name,
                           const LazyNameToFamily&);

  static sk_sp<LazyTypefaceAndroidSystem> FindFamilyStyleCharacter(
      const SkString& family_name,
      const TArray<LazyNameToFamily, true>& name_to_family_map,
      const SkFontStyle& style,
      bool elegant,
      const SkALanguage& lang_tag,
      SkUnichar character,
      Matcher matcher,
      CharacterProbeContext& probe_ctx) {
    sk_sp<LazyTypefaceAndroidSystem> prefix_face;
    for (const auto& name_to_family : name_to_family_map) {
      if (!matcher(family_name, name_to_family)) {
        continue;
      }
      LazyFontStyleSetAndroid* style_set = name_to_family.style_set;

      // Check language and variant metadata parsed from fonts.xml before
      // triggering lazy file scanning on this family.
      bool exact =
          lang_tag.isEmpty() ||
          style_set->matches_lang(lang_tag, SkALanguage::Match::kExact);
      if (!exact &&
          (prefix_face ||
           !style_set->matches_lang(lang_tag, SkALanguage::Match::kPrefix))) {
        continue;
      }
      if (SkToBool(style_set->variant_style() & kElegant_FontVariant) !=
          elegant) {
        continue;
      }

      sk_sp<LazyTypefaceAndroidSystem> face(style_set->matchAStyle(style));
      if (!face) {
        continue;
      }
      if (probe_ctx.visited.contains(face.get())) {
        continue;
      }
      if (face->hasCharacter(character, &probe_ctx.stream_cache)) {
        if (exact) {
          return face;
        }
        prefix_face = std::move(face);
      } else {
        probe_ctx.visited.add(face.get());
      }
    }
    return prefix_face;
  }

  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(
      const char family_name[],
      const SkFontStyle& style,
      const char* bcp47[],
      int bcp47_count,
      SkUnichar character) const override {
    TRACE_EVENT0("flutter", "LazySkFontMgrAndroid::MatchCharacter");
    CharacterProbeContext probe_ctx;
    auto find = [this, &style, &character, &probe_ctx](
                    const SkString& target_family, const SkALanguage& lang,
                    bool elegant) -> sk_sp<LazyTypefaceAndroidSystem> {
      sk_sp<LazyTypefaceAndroidSystem> matching_typeface;
      if (!target_family.isEmpty()) {
        matching_typeface = FindFamilyStyleCharacter(
            target_family, name_to_family_map_, style, elegant, lang, character,
            [](const SkString& name, const LazyNameToFamily& entry) {
              return name == entry.name;
            },
            probe_ctx);
        if (matching_typeface) {
          return matching_typeface;
        }
        matching_typeface = FindFamilyStyleCharacter(
            target_family, fallback_name_to_family_map_, style, elegant, lang,
            character,
            [](const SkString& name, const LazyNameToFamily& entry) {
              return name == entry.style_set->fallback_for();
            },
            probe_ctx);
        if (matching_typeface) {
          return matching_typeface;
        }
      }
      matching_typeface = FindFamilyStyleCharacter(
          SkString(), fallback_name_to_family_map_, style, elegant, lang,
          character,
          [](const SkString&, const LazyNameToFamily& entry) {
            return entry.style_set->fallback_for().isEmpty();
          },
          probe_ctx);
      if (matching_typeface) {
        return matching_typeface;
      }
      matching_typeface = FindFamilyStyleCharacter(
          target_family, name_to_family_map_, style, elegant, lang, character,
          [](const SkString& name, const LazyNameToFamily& entry) {
            return name != entry.name;
          },
          probe_ctx);
      if (matching_typeface) {
        return matching_typeface;
      }
      matching_typeface = FindFamilyStyleCharacter(
          target_family, fallback_name_to_family_map_, style, elegant, lang,
          character,
          [](const SkString& name, const LazyNameToFamily& entry) {
            return name != entry.style_set->fallback_for() &&
                   !entry.style_set->fallback_for().isEmpty();
          },
          probe_ctx);
      if (matching_typeface) {
        return matching_typeface;
      }
      return nullptr;
    };

    sk_sp<LazyTypefaceAndroidSystem> matching_typeface;
    SkString family_names[2] = {SkString(family_name), SkString()};
    size_t family_names_count = family_names[0].isEmpty() ? 1 : 2;
    for (const SkString& current_family :
         SkSpan(family_names, family_names_count)) {
      for (bool elegant : {true, false}) {
        for (int bcp47_index = bcp47_count; bcp47_index-- > 0;) {
          for (SkALanguage lang(bcp47[bcp47_index]); !lang.isEmpty();
               lang = lang.lessSpecific()) {
            matching_typeface = find(current_family, lang, elegant);
            if (matching_typeface) {
              return matching_typeface;
            }
          }
        }
        // Before doing an unguided wildcard sweep over all 150+ fallback
        // families, probe the requested named family (already realized, ~1us)
        // and route non-Latin/emoji/symbol characters directly to matching
        // fonts.xml lang= tags via ICU script/emoji properties so worst-case
        // cold fallback lands on try #1 (<0.5ms) without scanning unrelated
        // scripts.
        if (!current_family.isEmpty()) {
          matching_typeface = FindFamilyStyleCharacter(
              current_family, name_to_family_map_, style, elegant,
              SkALanguage(), character,
              [](const SkString& name, const LazyNameToFamily& entry) {
                return name == entry.name;
              },
              probe_ctx);
          if (matching_typeface) {
            return matching_typeface;
          }
        }
        matching_typeface = FindByIcuScriptHint(current_family, style, elegant,
                                                character, find, probe_ctx);
        if (matching_typeface) {
          return matching_typeface;
        }
        matching_typeface = find(current_family, SkALanguage(), elegant);
        if (matching_typeface) {
          return matching_typeface;
        }
      }
    }
    return nullptr;
  }

  template <typename FindFn>
  sk_sp<LazyTypefaceAndroidSystem> FindByIcuScriptHint(
      const SkString& current_family,
      const SkFontStyle& style,
      bool elegant,
      SkUnichar character,
      const FindFn& find,
      CharacterProbeContext& probe_ctx) const {
    if (character < 0) {
      return nullptr;
    }
    const UChar32 cp = static_cast<UChar32>(character);
    // Emoji presentation glyphs and regional indicator flags live directly in
    // Android's lang="und-Zsye" families (NotoColorEmoji / Flags).
    if (u_hasBinaryProperty(cp, UCHAR_EMOJI_PRESENTATION) ||
        (cp >= 0x1F1E6 && cp <= 0x1F1FF)) {
      if (auto face = find(current_family, SkALanguage("und-Zsye"), elegant)) {
        return face;
      }
    }
    UErrorCode err = U_ZERO_ERROR;
    const UScriptCode script = uscript_getScript(cp, &err);
    if (U_FAILURE(err)) {
      return nullptr;
    }
    switch (script) {
      case USCRIPT_HAN: {
        // Match Android fonts.xml default CJK fallback precedence when no
        // explicit BCP-47 locale matched above.
        for (const char* cjk_tag : {"zh-Hans", "zh-Hant", "ja", "ko"}) {
          if (auto face = find(current_family, SkALanguage(cjk_tag), elegant)) {
            return face;
          }
        }
        return nullptr;
      }
      case USCRIPT_BOPOMOFO:
        return find(current_family, SkALanguage("zh-Bopo"), elegant);
      case USCRIPT_HIRAGANA:
      case USCRIPT_KATAKANA:
        return find(current_family, SkALanguage("ja"), elegant);
      case USCRIPT_HANGUL:
        return find(current_family, SkALanguage("ko"), elegant);
      case USCRIPT_COMMON:
      case USCRIPT_INHERITED: {
        // Probe Android's unnamed symbol fallback (NotoSansSymbols-Subsetted)
        // and und-Zsym (NotoSansSymbols-Subsetted2) in exact fonts.xml order.
        if (auto face = FindFamilyStyleCharacter(
                SkString(), fallback_name_to_family_map_, style, elegant,
                SkALanguage(), character,
                [](const SkString&, const LazyNameToFamily& entry) {
                  return entry.style_set->fallback_for().isEmpty() &&
                         entry.style_set->has_no_lang();
                },
                probe_ctx)) {
          return face;
        }
        if (auto face = find(current_family, SkALanguage("und-Zsym"), elegant)) {
          return face;
        }
        if (u_hasBinaryProperty(cp, UCHAR_EMOJI)) {
          return find(current_family, SkALanguage("und-Zsye"), elegant);
        }
        return nullptr;
      }
      case USCRIPT_LATIN:
      case USCRIPT_INVALID_CODE:
      case USCRIPT_UNKNOWN:
        return nullptr;
      default: {
        const char* short_name = uscript_getShortName(script);
        if (!short_name || *short_name == '\0') {
          return nullptr;
        }
        SkString tag("und-");
        tag.append(short_name);
        return find(current_family, SkALanguage(tag.c_str()), elegant);
      }
    }
  }

  sk_sp<SkTypeface> onMakeFromData(sk_sp<SkData> data,
                                   int ttc_index) const override {
    return this->makeFromStream(
        std::unique_ptr<SkStreamAsset>(new SkMemoryStream(std::move(data))),
        ttc_index);
  }

  sk_sp<SkTypeface> onMakeFromFile(const char path[],
                                   int ttc_index) const override {
    std::unique_ptr<SkStreamAsset> stream = OpenFontStream(path);
    return stream ? this->makeFromStream(std::move(stream), ttc_index)
                  : nullptr;
  }

  sk_sp<SkTypeface> onMakeFromStreamIndex(std::unique_ptr<SkStreamAsset> stream,
                                          int ttc_index) const override {
    return this->makeFromStream(std::move(stream),
                                SkFontArguments().setCollectionIndex(ttc_index));
  }

  sk_sp<SkTypeface> onMakeFromStreamArgs(
      std::unique_ptr<SkStreamAsset> stream,
      const SkFontArguments& args) const override {
    return scanner_->MakeFromStream(std::move(stream), args);
  }

  sk_sp<SkTypeface> onLegacyMakeTypeface(const char family_name[],
                                         SkFontStyle style) const override {
    if (family_name) {
      return sk_sp<SkTypeface>(this->onMatchFamilyStyle(family_name, style));
    }
    if (default_style_set_) {
      return sk_sp<SkTypeface>(default_style_set_->matchStyle(style));
    }
    return SkTypeface::MakeEmpty();
  }

 private:
  void AddFamily(std::unique_ptr<FontFamily> family, int family_index) {
    if (!family || family->fFonts.empty()) {
      return;
    }
    TArray<LazyNameToFamily, true>* name_to_family = &name_to_family_map_;
    if (family->fIsFallbackFont) {
      name_to_family = &fallback_name_to_family_map_;
      if (family->fNames.empty()) {
        SkString& fallback_name = family->fNames.push_back();
        fallback_name.printf("%.2x##fallback",
                             static_cast<uint32_t>(family_index));
      }
    }

    // Read names directly from the moved-in pending_family_ (not initialized
    // until first query) to avoid copying the TArray<SkString>.
    const FontFamily* raw_family = family.get();
    sk_sp<LazyFontStyleSetAndroid> new_set =
        sk_make_sp<LazyFontStyleSetAndroid>(std::move(family), scanner_,
                                            lazy_streams_);
    for (const SkString& name : raw_family->fNames) {
      name_to_family->emplace_back(LazyNameToFamily{name, new_set.get()});
    }
    style_sets_.emplace_back(std::move(new_set));
  }

  void BuildNameToFamilyMap(
      std::vector<std::unique_ptr<FontFamily>>& families) {
    const int family_count = static_cast<int>(families.size());
    style_sets_.reserve(family_count + 64);
    name_to_family_map_.reserve(128);
    fallback_name_to_family_map_.reserve(family_count + 64);
    int family_index = 0;
    for (std::unique_ptr<FontFamily>& family : families) {
      if (!family) {
        continue;
      }
      THashMap<SkString, std::unique_ptr<FontFamily>> fallbacks =
          std::move(family->fallbackFamilies);
      AddFamily(std::move(family), family_index++);
      fallbacks.foreach([this, &family_index](
                            const SkString& /*unused*/,
                            std::unique_ptr<FontFamily>* fallback_family) {
        if (fallback_family && *fallback_family) {
          AddFamily(std::move(*fallback_family), family_index++);
        }
      });
    }
  }

  void FindDefaultStyleSet() {
    default_style_set_ = this->onMatchFamily("sans-serif");
    if (!default_style_set_) {
      for (const auto& set : style_sets_) {
        if (set->count() > 0) {
          default_style_set_ = set;
          break;
        }
      }
    }
  }

  std::shared_ptr<const SkFontScanner> scanner_;
  std::shared_ptr<ThreadSafeLazyStreamCache> lazy_streams_;
  TArray<sk_sp<LazyFontStyleSetAndroid>> style_sets_;
  sk_sp<SkFontStyleSet> default_style_set_;
  TArray<LazyNameToFamily, true> name_to_family_map_;
  TArray<LazyNameToFamily, true> fallback_name_to_family_map_;
};

}  // namespace
#endif  // defined(SK_FONTMGR_ANDROID_AVAILABLE)

std::vector<std::string> GetDefaultFontFamilies() {
  return {"sans-serif"};
}

sk_sp<SkFontMgr> GetDefaultFontManager(uint32_t font_initialization_data) {
#if defined(SK_FONTMGR_ANDROID_AVAILABLE)
  static sk_sp<SkFontMgr> mgr =
      sk_make_sp<LazySkFontMgrAndroid>(SkFontScanner_Make_FreeType());
#elif defined(SK_FONTMGR_FREETYPE_EMPTY_AVAILABLE)
  static sk_sp<SkFontMgr> mgr = SkFontMgr_New_Custom_Empty();
#else
  static sk_sp<SkFontMgr> mgr = SkFontMgr::RefEmpty();
#endif
  return mgr;
}

}  // namespace txt
