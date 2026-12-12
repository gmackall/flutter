// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/text/asset_manager_font_provider.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "flutter/assets/asset_manager.h"
#include "flutter/assets/asset_resolver.h"
#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/mapping.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/lib/ui/text/font_collection.h"
#include "flutter/runtime/test_font_data.h"
#include "gtest/gtest.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkStream.h"

namespace flutter {
namespace testing {

namespace {

std::vector<uint8_t> LoadTestFontBytes() {
  auto typefaces = GetTestFontData();
  FML_CHECK(!typefaces.empty() && typefaces[0] != nullptr);
  int ttc_index = 0;
  std::unique_ptr<SkStreamAsset> stream = typefaces[0]->openStream(&ttc_index);
  FML_CHECK(stream != nullptr && stream->hasLength());
  std::vector<uint8_t> bytes(stream->getLength());
  const size_t read = stream->read(bytes.data(), bytes.size());
  FML_CHECK(read == bytes.size());
  return bytes;
}

class CountingFontAssetResolver final : public AssetResolver {
 public:
  explicit CountingFontAssetResolver(
      std::unordered_map<std::string, std::vector<uint8_t>> assets)
      : assets_(std::move(assets)) {}

  bool IsValid() const override { return true; }

  bool IsValidAfterAssetManagerChange() const override { return true; }

  AssetResolverType GetType() const override {
    return AssetResolverType::kDirectoryAssetBundle;
  }

  std::unique_ptr<fml::Mapping> GetAsMapping(
      const std::string& asset_name) const override {
    {
      std::scoped_lock lock(mutex_);
      load_counts_[asset_name] += 1;
      total_loads_ += 1;
    }
    auto it = assets_.find(asset_name);
    if (it == assets_.end()) {
      return nullptr;
    }
    return std::make_unique<fml::DataMapping>(it->second);
  }

  bool operator==(const AssetResolver& other) const override {
    return this == &other;
  }

  size_t LoadCount(const std::string& asset_name) const {
    std::scoped_lock lock(mutex_);
    auto it = load_counts_.find(asset_name);
    return it == load_counts_.end() ? 0u : it->second;
  }

  size_t TotalLoads() const {
    std::scoped_lock lock(mutex_);
    return total_loads_;
  }

 private:
  std::unordered_map<std::string, std::vector<uint8_t>> assets_;
  mutable std::mutex mutex_;
  mutable std::unordered_map<std::string, size_t> load_counts_;
  mutable size_t total_loads_ = 0;
};

}  // namespace

TEST(AssetManagerFontProviderTest, DeclaredStyleSkipsUnmatchedWeights) {
  const auto font_bytes = LoadTestFontBytes();
  auto resolver = std::make_unique<CountingFontAssetResolver>(
      std::unordered_map<std::string, std::vector<uint8_t>>{
          {"fonts/Lato-Regular.ttf", font_bytes},
          {"fonts/Lato-Medium.ttf", font_bytes},
          {"fonts/Lato-Bold.ttf", font_bytes},
      });
  const CountingFontAssetResolver* resolver_ptr = resolver.get();

  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  AssetManagerFontProvider provider(asset_manager);
  provider.RegisterAsset("Lato", "fonts/Lato-Regular.ttf",
                         SkFontStyle(400, SkFontStyle::kNormal_Width,
                                     SkFontStyle::kUpright_Slant));
  provider.RegisterAsset("Lato", "fonts/Lato-Medium.ttf",
                         SkFontStyle(500, SkFontStyle::kNormal_Width,
                                     SkFontStyle::kUpright_Slant));
  provider.RegisterAsset("Lato", "fonts/Lato-Bold.ttf",
                         SkFontStyle(700, SkFontStyle::kNormal_Width,
                                     SkFontStyle::kUpright_Slant));

  sk_sp<SkFontStyleSet> style_set = provider.MatchFamily("Lato");
  ASSERT_NE(style_set, nullptr);
  sk_sp<SkTypeface> bold = style_set->matchStyle(SkFontStyle::Bold());
  ASSERT_NE(bold, nullptr);

  // Only the matched bold weight should be decoded; unmatched weights are not
  // inflated or parsed synchronously.
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/Lato-Regular.ttf"), 0u);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/Lato-Medium.ttf"), 0u);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/Lato-Bold.ttf"), 1u);
}

TEST(AssetManagerFontProviderTest, OmittedDeclaredStyleFallsBackToLazyLoad) {
  const auto font_bytes = LoadTestFontBytes();
  auto resolver = std::make_unique<CountingFontAssetResolver>(
      std::unordered_map<std::string, std::vector<uint8_t>>{
          {"fonts/Custom.ttf", font_bytes},
      });
  const CountingFontAssetResolver* resolver_ptr = resolver.get();

  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  AssetManagerFontProvider provider(asset_manager);
  provider.RegisterAsset("Custom", "fonts/Custom.ttf");

  sk_sp<SkFontStyleSet> style_set = provider.MatchFamily("Custom");
  ASSERT_NE(style_set, nullptr);
  SkFontStyle style;
  style_set->getStyle(0, &style, nullptr);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/Custom.ttf"), 1u);

  sk_sp<SkTypeface> tf = style_set->createTypeface(0);
  ASSERT_NE(tf, nullptr);
  // Cached after first load.
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/Custom.ttf"), 1u);
}

TEST(AssetManagerFontProviderTest, PrewarmAssetsLoadsOffThreadAndCapsBudget) {
  const auto font_bytes = LoadTestFontBytes();
  std::unordered_map<std::string, std::vector<uint8_t>> assets;
  for (int i = 0; i < 10; ++i) {
    assets["fonts/Font" + std::to_string(i) + ".ttf"] = font_bytes;
  }
  auto resolver = std::make_unique<CountingFontAssetResolver>(std::move(assets));
  const CountingFontAssetResolver* resolver_ptr = resolver.get();

  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  AssetManagerFontProvider provider(asset_manager);
  for (int i = 0; i < 10; ++i) {
    provider.RegisterAsset("Family", "fonts/Font" + std::to_string(i) + ".ttf",
                           SkFontStyle(100 * (i + 1),
                                       SkFontStyle::kNormal_Width,
                                       SkFontStyle::kUpright_Slant));
  }

  auto loop = fml::ConcurrentMessageLoop::Create(1);
  auto task_runner = loop->GetTaskRunner();
  provider.PrewarmAssets(task_runner);
  fml::AutoResetWaitableEvent done;
  task_runner->PostTask([&done]() { done.Signal(); });
  done.Wait();
  task_runner.reset();
  loop.reset();

  // Capped at kMaxPrewarmFontAssets == 8.
  EXPECT_EQ(resolver_ptr->TotalLoads(), 8u);

  sk_sp<SkFontStyleSet> style_set = provider.MatchFamily("Family");
  ASSERT_NE(style_set, nullptr);
  // Prewarmed asset hits cache with zero additional loads.
  ASSERT_NE(style_set->createTypeface(0), nullptr);
  EXPECT_EQ(resolver_ptr->TotalLoads(), 8u);
  // Unprewarmed asset beyond cap loads lazily on demand.
  ASSERT_NE(style_set->createTypeface(9), nullptr);
  EXPECT_EQ(resolver_ptr->TotalLoads(), 9u);
}

TEST(AssetManagerFontProviderTest, FontCollectionParsesWeightAndStyleManifest) {
  const auto font_bytes = LoadTestFontBytes();
  const std::string manifest = R"JSON([
    {
      "family": "AppSans",
      "fonts": [
        {"asset": "fonts/AppSans-Regular.ttf", "weight": 400},
        {"asset": "fonts/AppSans-Italic.ttf", "weight": 400, "style": "italic"},
        {"asset": "fonts/AppSans-Bold.ttf", "weight": 700}
      ]
    }
  ])JSON";
  auto resolver = std::make_unique<CountingFontAssetResolver>(
      std::unordered_map<std::string, std::vector<uint8_t>>{
          {"FontManifest.json",
           std::vector<uint8_t>(manifest.begin(), manifest.end())},
          {"fonts/AppSans-Regular.ttf", font_bytes},
          {"fonts/AppSans-Italic.ttf", font_bytes},
          {"fonts/AppSans-Bold.ttf", font_bytes},
      });
  const CountingFontAssetResolver* resolver_ptr = resolver.get();

  auto asset_manager = std::make_shared<AssetManager>();
  asset_manager->PushBack(std::move(resolver));

  FontCollection collection;
  collection.RegisterFonts(asset_manager);
  auto skt_collection = collection.GetFontCollection()->CreateSktFontCollection();
  ASSERT_NE(skt_collection, nullptr);
  auto typefaces = skt_collection->findTypefaces(
      {SkString("AppSans")}, SkFontStyle::Italic());
  ASSERT_EQ(typefaces.size(), 1u);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/AppSans-Italic.ttf"), 1u);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/AppSans-Regular.ttf"), 0u);
  EXPECT_EQ(resolver_ptr->LoadCount("fonts/AppSans-Bold.ttf"), 0u);
}

}  // namespace testing
}  // namespace flutter
