// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/text/asset_manager_font_provider.h"

#include <utility>

#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "txt/platform.h"

#if defined(SK_FONTMGR_ANDROID_AVAILABLE)
#include "third_party/skia/include/ports/SkFontScanner_FreeType.h"
#endif

namespace flutter {

namespace {

// Upper bound on bundled font assets eagerly pre-materialized off-thread at
// startup, preventing unbounded memory use on apps shipping dozens of unused
// font weights while covering typical app font families completely.
constexpr size_t kMaxPrewarmFontAssets = 8u;

void MappingReleaseProc(const void* ptr, void* context) {
  delete reinterpret_cast<fml::Mapping*>(context);
}

}  // anonymous namespace

sk_sp<SkTypeface> MakeTypefaceFromAssetStream(
    std::unique_ptr<SkStreamAsset> stream) {
  if (!stream) {
    return nullptr;
  }
#if defined(SK_FONTMGR_ANDROID_AVAILABLE)
  // On Android, SkFontMgr_Android::onMakeFromStreamArgs simply forwards to
  // SkFontScanner_FreeType::MakeFromStream without reading system fonts.xml.
  // Caching one immortal FreeType scanner avoids both per-call FT_New_Library
  // overhead (and __cxa_atexit) and blocking bundled asset font loading behind
  // txt::GetDefaultFontManager()'s static SkFontMgr_New_Android initialization.
  static SkFontScanner* const kScanner =
      SkFontScanner_Make_FreeType().release();
  return kScanner->MakeFromStream(std::move(stream), SkFontArguments());
#else
  sk_sp<SkFontMgr> font_mgr = txt::GetDefaultFontManager();
  return font_mgr->makeFromStream(std::move(stream));
#endif
}

AssetManagerFontProvider::AssetManagerFontProvider(
    std::shared_ptr<AssetManager> asset_manager)
    : asset_manager_(std::move(asset_manager)) {}

AssetManagerFontProvider::~AssetManagerFontProvider() = default;

// |FontAssetProvider|
size_t AssetManagerFontProvider::GetFamilyCount() const {
  return family_names_.size();
}

// |FontAssetProvider|
std::string AssetManagerFontProvider::GetFamilyName(int index) const {
  FML_DCHECK(index >= 0 && static_cast<size_t>(index) < family_names_.size());
  return family_names_[index];
}

// |FontAssetProvider|
sk_sp<SkFontStyleSet> AssetManagerFontProvider::MatchFamily(
    const std::string& family_name) {
  auto found = registered_families_.find(CanonicalFamilyName(family_name));
  if (found == registered_families_.end()) {
    return nullptr;
  }
  return found->second;
}

void AssetManagerFontProvider::RegisterAsset(
    const std::string& family_name,
    const std::string& asset,
    std::optional<SkFontStyle> declared_style) {
  std::string canonical_name = CanonicalFamilyName(family_name);
  auto family_it = registered_families_.find(canonical_name);

  if (family_it == registered_families_.end()) {
    family_names_.push_back(family_name);
    auto value = std::make_pair(
        canonical_name,
        sk_make_sp<AssetManagerFontStyleSet>(asset_manager_, family_name));
    family_it = registered_families_.emplace(value).first;
  }

  family_it->second->registerAsset(asset, declared_style);
}

void AssetManagerFontProvider::PrewarmAssets(
    const std::shared_ptr<fml::ConcurrentTaskRunner>& task_runner) {
  if (!task_runner) {
    return;
  }
  size_t remaining_budget = kMaxPrewarmFontAssets;
  for (const std::string& family_name : family_names_) {
    if (remaining_budget == 0) {
      break;
    }
    auto it = registered_families_.find(CanonicalFamilyName(family_name));
    if (it != registered_families_.end()) {
      it->second->PrewarmAssets(task_runner, remaining_budget);
    }
  }
}

AssetManagerFontStyleSet::AssetManagerFontStyleSet(
    std::shared_ptr<AssetManager> asset_manager,
    std::string family_name)
    : asset_manager_(std::move(asset_manager)),
      family_name_(std::move(family_name)) {}

AssetManagerFontStyleSet::~AssetManagerFontStyleSet() = default;

void AssetManagerFontStyleSet::registerAsset(
    const std::string& asset,
    std::optional<SkFontStyle> declared_style) {
  assets_.push_back(std::make_shared<TypefaceAsset>(asset, declared_style));
}

void AssetManagerFontStyleSet::PrewarmAssets(
    const std::shared_ptr<fml::ConcurrentTaskRunner>& task_runner,
    size_t& remaining_budget) {
  if (!task_runner || !asset_manager_) {
    return;
  }
  for (const auto& entry : assets_) {
    if (remaining_budget == 0) {
      break;
    }
    if (entry->loaded.load(std::memory_order_acquire)) {
      continue;
    }
    --remaining_budget;
    // Capture |asset_manager| before |entry| so reverse-order closure teardown
    // releases |entry->typeface| (and its APKAssetMapping) before
    // |asset_manager|.
    task_runner->PostTask([asset_manager = asset_manager_, entry,
                           family_name = family_name_]() {
      EnsureLoaded(asset_manager, entry, family_name);
    });
  }
}

int AssetManagerFontStyleSet::count() {
  return assets_.size();
}

void AssetManagerFontStyleSet::getStyle(int index,
                                        SkFontStyle* style,
                                        SkString* name) {
  FML_DCHECK(index < static_cast<int>(assets_.size()));
  if (style) {
    const auto& entry = assets_[index];
    if (entry->loaded.load(std::memory_order_acquire)) {
      if (entry->typeface) {
        *style = entry->typeface->fontStyle();
      }
    } else if (entry->declared_style.has_value()) {
      *style = *entry->declared_style;
    } else {
      sk_sp<SkTypeface> typeface(createTypeface(index));
      if (typeface) {
        *style = typeface->fontStyle();
      }
    }
  }
  if (name) {
    *name = family_name_.c_str();
  }
}

void AssetManagerFontStyleSet::EnsureLoaded(
    const std::shared_ptr<AssetManager>& asset_manager,
    const std::shared_ptr<TypefaceAsset>& entry,
    const std::string& family_name) {
  std::call_once(entry->load_once, [&]() {
    TRACE_EVENT1("flutter", "AssetManagerFontStyleSet::LoadTypeface", "asset",
                 entry->asset.c_str());
    std::unique_ptr<fml::Mapping> asset_mapping =
        asset_manager->GetAsMapping(entry->asset);
    if (asset_mapping == nullptr) {
      entry->loaded.store(true, std::memory_order_release);
      return;
    }

    // Eagerly materialize the mapping bytes (triggers lock-free zlib inflation
    // for compressed APK assets) before acquiring FreeType's global mutex
    // inside MakeTypefaceFromAssetStream().
    const void* mapping_bytes = asset_mapping->GetMapping();
    const size_t mapping_size = asset_mapping->GetSize();
    if (mapping_bytes == nullptr || mapping_size == 0) {
      entry->loaded.store(true, std::memory_order_release);
      return;
    }

    fml::Mapping* asset_mapping_ptr = asset_mapping.release();
    sk_sp<SkData> asset_data = SkData::MakeWithProc(
        mapping_bytes, mapping_size, MappingReleaseProc, asset_mapping_ptr);
    std::unique_ptr<SkMemoryStream> stream = SkMemoryStream::Make(asset_data);

    // Ownership of the stream is transferred.
    entry->typeface = MakeTypefaceFromAssetStream(std::move(stream));
    if (!entry->typeface) {
      FML_DLOG(ERROR) << "Unable to load font asset for family: "
                      << family_name;
    }
    entry->loaded.store(true, std::memory_order_release);
  });
}

auto AssetManagerFontStyleSet::createTypeface(int i) -> CreateTypefaceRet {
  size_t index = i;
  if (index >= assets_.size()) {
    return nullptr;
  }

  const auto& entry = assets_[index];
  if (!entry->loaded.load(std::memory_order_acquire)) {
    EnsureLoaded(asset_manager_, entry, family_name_);
  }
  if (!entry->typeface) {
    return nullptr;
  }

  return CreateTypefaceRet(SkRef(entry->typeface.get()));
}

auto AssetManagerFontStyleSet::matchStyle(const SkFontStyle& pattern)
    -> MatchStyleRet {
  return matchStyleCSS3(pattern);
}

AssetManagerFontStyleSet::TypefaceAsset::TypefaceAsset(
    std::string a,
    std::optional<SkFontStyle> style)
    : asset(std::move(a)), declared_style(style) {}

AssetManagerFontStyleSet::TypefaceAsset::~TypefaceAsset() = default;

}  // namespace flutter
