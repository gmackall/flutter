// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/text/asset_manager_font_provider.h"

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "flutter/assets/asset_manager.h"
#include "flutter/assets/asset_resolver.h"
#include "flutter/assets/directory_asset_bundle.h"
#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/file.h"
#include "flutter/fml/synchronization/count_down_latch.h"
#include "flutter/testing/testing.h"
#include "gtest/gtest.h"

namespace flutter {
namespace testing {
namespace {

class CountingFontAssetResolver : public AssetResolver {
 public:
  explicit CountingFontAssetResolver(std::shared_ptr<fml::Mapping> font_bytes)
      : font_bytes_(std::move(font_bytes)) {}

  bool IsValid() const override { return true; }
  bool IsValidAfterAssetManagerChange() const override { return true; }
  AssetResolver::AssetResolverType GetType() const override {
    return AssetResolver::AssetResolverType::kAssetManager;
  }

  std::unique_ptr<fml::Mapping> GetAsMapping(
      const std::string& asset_name) const override {
    {
      std::scoped_lock lock(mutex_);
      requested_assets_.push_back(asset_name);
    }
    if (!font_bytes_) {
      return nullptr;
    }
    return std::make_unique<fml::NonOwnedMapping>(font_bytes_->GetMapping(),
                                                  font_bytes_->GetSize());
  }

  std::vector<std::unique_ptr<fml::Mapping>> GetAsMappings(
      const std::string& asset_pattern,
      const std::optional<std::string>& subdir) const override {
    return {};
  }

  bool operator==(const AssetResolver& other) const override {
    return this == &other;
  }

  std::vector<std::string> RequestedAssets() const {
    std::scoped_lock lock(mutex_);
    return requested_assets_;
  }

 private:
  std::shared_ptr<fml::Mapping> font_bytes_;
  mutable std::mutex mutex_;
  mutable std::vector<std::string> requested_assets_;
};

std::shared_ptr<fml::Mapping> LoadTestFontBytes() {
  auto fixtures_dir = fml::OpenDirectory(GetFixturesPath(), false,
                                         fml::FilePermission::kRead);
  std::unique_ptr<AssetResolver> bundle =
      std::make_unique<DirectoryAssetBundle>(std::move(fixtures_dir), false);
  auto mapping = bundle->GetAsMapping("Roboto-Medium.ttf");
  if (!mapping) {
    return nullptr;
  }
  return std::shared_ptr<fml::Mapping>(std::move(mapping));
}

}  // namespace

TEST(AssetManagerFontProviderTest,
     DeclaredStyleAvoidsDecodingUnmatchedWeightsOnGetStyle) {
  auto font_bytes = LoadTestFontBytes();
  ASSERT_NE(font_bytes, nullptr);

  auto resolver = std::make_unique<CountingFontAssetResolver>(font_bytes);
  auto* resolver_ptr = resolver.get();
  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  AssetManagerFontProvider provider(asset_manager);
  provider.RegisterAsset("BrandFont", "fonts/Brand-Regular.ttf",
                         SkFontStyle::Normal());
  provider.RegisterAsset("BrandFont", "fonts/Brand-Bold.ttf",
                         SkFontStyle::Bold());
  provider.RegisterAsset("BrandFont", "fonts/Brand-Italic.ttf",
                         SkFontStyle::Italic());

  auto style_set = provider.MatchFamily("BrandFont");
  ASSERT_NE(style_set, nullptr);
  ASSERT_EQ(style_set->count(), 3);

  SkFontStyle style0;
  SkFontStyle style1;
  SkFontStyle style2;
  style_set->getStyle(0, &style0, nullptr);
  style_set->getStyle(1, &style1, nullptr);
  style_set->getStyle(2, &style2, nullptr);

  EXPECT_EQ(style0, SkFontStyle::Normal());
  EXPECT_EQ(style1, SkFontStyle::Bold());
  EXPECT_EQ(style2, SkFontStyle::Italic());
  // Declaring style metadata in FontManifest.json lets getStyle() return
  // without decoding any font bytes.
  EXPECT_TRUE(resolver_ptr->RequestedAssets().empty());

  // Requesting only Bold must decode only the Bold asset.
  auto bold_tf = style_set->matchStyle(SkFontStyle::Bold());
  ASSERT_NE(bold_tf, nullptr);
  auto requested = resolver_ptr->RequestedAssets();
  ASSERT_EQ(requested.size(), 1u);
  EXPECT_EQ(requested[0], "fonts/Brand-Bold.ttf");
}

TEST(AssetManagerFontProviderTest,
     ParallelPrewarmRacesSafelyWithConcurrentLookup) {
  auto font_bytes = LoadTestFontBytes();
  ASSERT_NE(font_bytes, nullptr);

  auto resolver = std::make_unique<CountingFontAssetResolver>(font_bytes);
  auto* resolver_ptr = resolver.get();
  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  AssetManagerFontProvider provider(asset_manager);
  provider.RegisterAsset("Lato", "fonts/Lato-Regular.ttf",
                         SkFontStyle::Normal());
  provider.RegisterAsset("Lato", "fonts/Lato-Bold.ttf", SkFontStyle::Bold());
  provider.RegisterAsset("Quicksand", "fonts/Quicksand-Medium.ttf",
                         SkFontStyle(500, SkFontStyle::kNormal_Width,
                                     SkFontStyle::kUpright_Slant));

  auto loop = fml::ConcurrentMessageLoop::Create(4);
  provider.PrewarmAssets(loop->GetTaskRunner());

  auto lato_set = provider.MatchFamily("Lato");
  auto quick_set = provider.MatchFamily("Quicksand");
  ASSERT_NE(lato_set, nullptr);
  ASSERT_NE(quick_set, nullptr);

  // Immediately race foreground lookups against background prewarm workers.
  auto regular_a = lato_set->createTypeface(0);
  auto bold_a = lato_set->createTypeface(1);
  auto quick_a = quick_set->createTypeface(0);
  ASSERT_NE(regular_a, nullptr);
  ASSERT_NE(bold_a, nullptr);
  ASSERT_NE(quick_a, nullptr);

  // Subsequent lookups must return the exact same cached SkTypeface instances.
  EXPECT_EQ(lato_set->createTypeface(0).get(), regular_a.get());
  EXPECT_EQ(lato_set->createTypeface(1).get(), bold_a.get());
  EXPECT_EQ(quick_set->createTypeface(0).get(), quick_a.get());

  loop->Terminate();
  // Each unique registered font asset must have been decoded at most once.
  EXPECT_EQ(resolver_ptr->RequestedAssets().size(), 3u);
}

}  // namespace testing
}  // namespace flutter
