// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/entity/contents/content_context.h"

#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "impeller/base/comparable.h"
#include "impeller/base/promise.h"
#include "impeller/renderer/capabilities.h"
#include "impeller/renderer/pipeline.h"
#include "impeller/renderer/pipeline_descriptor.h"
#include "impeller/renderer/testing/mocks.h"

namespace impeller {
namespace testing {

namespace {

using ::testing::_;
using ::testing::AtLeast;
using ::testing::Contains;
using ::testing::NiceMock;
using ::testing::Return;
using ::testing::ReturnRef;

PipelineFuture<PipelineDescriptor> MakeRealizedPipelineFuture(
    PipelineDescriptor descriptor) {
  return {
      std::move(descriptor),
      RealizedFuture<std::shared_ptr<Pipeline<PipelineDescriptor>>>(nullptr)};
}

/// A context with no GPU behind it. It resolves every shader and hands out a
/// mock pipeline library that records each pipeline requested from it.
class ContentContextTest : public ::testing::Test {
 public:
  void SetUp() override {
    capabilities_ =
        CapabilitiesBuilder()
            .SetDefaultColorFormat(PixelFormat::kR8G8B8A8UNormInt)
            .SetDefaultDepthStencilFormat(PixelFormat::kD24UnormS8Uint)
            .SetDefaultGlyphAtlasFormat(PixelFormat::kA8UNormInt)
            .Build();
    ON_CALL(*context_, IsValid()).WillByDefault(Return(true));
    ON_CALL(*context_, GetBackendType())
        .WillByDefault(Return(Context::BackendType::kVulkan));
    ON_CALL(*context_, GetCapabilities())
        .WillByDefault(ReturnRef(capabilities_));
    ON_CALL(*context_, GetShaderLibrary())
        .WillByDefault(Return(shader_library_));
    ON_CALL(*context_, GetPipelineLibrary())
        .WillByDefault(Return(pipeline_library_));
    // Resolve every entrypoint, as if every shader had been compiled in.
    ON_CALL(*shader_library_, GetFunction(_, _))
        .WillByDefault([](std::string_view name, ShaderStage stage) {
          return std::make_shared<MockShaderFunction>(std::string(name), stage);
        });
    ON_CALL(*pipeline_library_, GetPipeline(_, _, _))
        .WillByDefault([this](const PipelineDescriptor& descriptor,
                              bool /*async*/, bool /*threadsafe*/) {
          requested_.push_back(descriptor);
          return MakeRealizedPipelineFuture(descriptor);
        });
  }

 protected:
  std::shared_ptr<const Capabilities> capabilities_;
  std::shared_ptr<NiceMock<MockShaderLibrary>> shader_library_ =
      std::make_shared<NiceMock<MockShaderLibrary>>();
  std::shared_ptr<NiceMock<MockPipelineLibrary>> pipeline_library_ =
      std::make_shared<NiceMock<MockPipelineLibrary>>();
  std::shared_ptr<NiceMock<MockImpellerContext>> context_ =
      std::make_shared<NiceMock<MockImpellerContext>>();
  /// Every descriptor requested from `pipeline_library_`, in order.
  std::vector<PipelineDescriptor> requested_;
};

}  // namespace

TEST_F(ContentContextTest, WarmDefaultPipelinesRequestsDefaultPipelines) {
  ContentContext::WarmDefaultPipelines(*context_);

  std::vector<std::string> labels;
  labels.reserve(requested_.size());
  for (const PipelineDescriptor& descriptor : requested_) {
    labels.emplace_back(descriptor.GetLabel());
  }
  EXPECT_THAT(labels, Contains("SolidFill Pipeline"));
  EXPECT_THAT(labels, Contains("GlyphAtlas Pipeline"));
  EXPECT_THAT(labels, Contains("TextureFill Pipeline"));
}

TEST_F(ContentContextTest, WarmDefaultPipelinesRequestsPipelinesAsync) {
  // Compiling synchronously would stall the calling thread, and on OpenGL ES
  // would need a context to be current on it.
  EXPECT_CALL(*pipeline_library_, GetPipeline(_, /*async=*/false, _)).Times(0);
  EXPECT_CALL(*pipeline_library_, GetPipeline(_, /*async=*/true, _))
      .Times(AtLeast(1));

  ContentContext::WarmDefaultPipelines(*context_);
}

TEST_F(ContentContextTest, WarmDefaultPipelinesRequestsEachPipelineOnce) {
  ContentContext::WarmDefaultPipelines(*context_);

  ASSERT_FALSE(requested_.empty());
  std::unordered_set<PipelineDescriptor, ComparableHash<PipelineDescriptor>,
                     ComparableEqual<PipelineDescriptor>>
      unique(requested_.begin(), requested_.end());
  EXPECT_EQ(unique.size(), requested_.size());
}

TEST_F(ContentContextTest, WarmDefaultPipelinesDoesNoGpuWork) {
  // Embedders call this before there is a surface, when no rendering context
  // may be current. It must only request pipelines.
  EXPECT_CALL(*context_, GetResourceAllocator()).Times(0);
  EXPECT_CALL(*context_, CreateCommandBuffer()).Times(0);
  EXPECT_CALL(*context_, GetCommandQueue()).Times(0);

  ContentContext::WarmDefaultPipelines(*context_);

  EXPECT_FALSE(requested_.empty());
}

TEST_F(ContentContextTest, WarmDefaultPipelinesIgnoresInvalidContext) {
  ON_CALL(*context_, IsValid()).WillByDefault(Return(false));
  EXPECT_CALL(*pipeline_library_, GetPipeline(_, _, _)).Times(0);

  ContentContext::WarmDefaultPipelines(*context_);
}

TEST(ContentContextOptionsTest, FromKeyRoundTripsAndRejectsInvalidKeys) {
  ContentContextOptions opts;
  opts.sample_count = SampleCount::kCount4;
  opts.blend_mode = BlendMode::kSrcOver;
  opts.depth_compare = CompareFunction::kGreaterEqual;
  opts.stencil_mode = ContentContextOptions::StencilMode::kCoverCompareInverted;
  opts.primitive_type = PrimitiveType::kTriangleStrip;
  opts.color_attachment_pixel_format = PixelFormat::kR8G8B8A8UNormInt;
  opts.has_depth_stencil_attachments = true;
  opts.depth_write_enabled = true;
  opts.is_for_rrect_blur_clear = true;

  std::optional<ContentContextOptions> decoded =
      ContentContextOptions::FromKey(opts.ToKey());
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(decoded->ToKey(), opts.ToKey());

  // Invalid sample count (0) and unknown pixel format must be rejected.
  EXPECT_FALSE(ContentContextOptions::FromKey(0ull).has_value());
  uint64_t bad_blend = opts.ToKey() | (0xFFull << 40);
  EXPECT_FALSE(ContentContextOptions::FromKey(bad_blend).has_value());
}

namespace {
class ManifestRecordingPipelineLibrary : public NiceMock<MockPipelineLibrary> {
 public:
  void PersistCacheToDisk() override { persist_cache_calls++; }
  std::vector<uint8_t> LoadStartupManifest() const override {
    return stored_manifest;
  }
  void PersistStartupManifest(std::vector<uint8_t> data) override {
    persist_manifest_calls++;
    stored_manifest = std::move(data);
  }
  void SetAsyncCompileLowPriority(bool low_priority) override {
    current_low_priority = low_priority;
  }

  std::vector<uint8_t> stored_manifest;
  int persist_cache_calls = 0;
  int persist_manifest_calls = 0;
  bool current_low_priority = false;
  std::vector<std::pair<PipelineDescriptor, bool>> requests_with_priority;
};
}  // namespace

TEST_F(ContentContextTest,
       VulkanStartupManifestPrioritizesFirstFrameAndEagerlyWarmsAllDefaults) {
  auto allocator = std::make_shared<NiceMock<MockAllocator>>();
  ON_CALL(*allocator, OnCreateBuffer(_))
      .WillByDefault([](const DeviceBufferDescriptor& desc) {
        return std::make_shared<NiceMock<MockDeviceBuffer>>(desc);
      });
  auto manifest_lib = std::make_shared<ManifestRecordingPipelineLibrary>();
  ON_CALL(*context_, GetResourceAllocator()).WillByDefault(Return(allocator));
  ON_CALL(*context_, GetPipelineLibrary()).WillByDefault(Return(manifest_lib));
  auto* raw_manifest_lib = manifest_lib.get();
  ON_CALL(*manifest_lib, GetPipeline(_, _, _))
      .WillByDefault([this, raw_manifest_lib](const PipelineDescriptor& descriptor,
                                              bool /*async*/,
                                              bool /*threadsafe*/) {
        requested_.push_back(descriptor);
        raw_manifest_lib->requests_with_priority.emplace_back(
            descriptor, raw_manifest_lib->current_low_priority);
        return MakeRealizedPipelineFuture(descriptor);
      });

  // Launch #1 (cold manifest): Wave 1 (high priority) warms Tier-0 first-frame
  // pipelines first, and Wave 2 (low priority) eagerly warms all remaining
  // default pipelines right behind them (zero deferred defaults).
  {
    ContentContext ctx(context_, nullptr);
    ASSERT_TRUE(ctx.IsValid());
    size_t high_count = 0u;
    size_t low_count = 0u;
    bool seen_low = false;
    for (const auto& [desc, is_low] : manifest_lib->requests_with_priority) {
      if (is_low) {
        seen_low = true;
        low_count++;
      } else {
        EXPECT_FALSE(seen_low) << "All Wave-1 jobs must precede Wave-2 jobs";
        high_count++;
      }
    }
    EXPECT_GT(high_count, 0u);
    EXPECT_LT(high_count, 15u);
    EXPECT_GT(low_count, 20u);
    EXPECT_FALSE(manifest_lib->current_low_priority);

    // Cold-manifest Wave 1 must start longest-first (RRectBlur, FastGradient)
    // and include the core Frame-1 Clip/SolidFill pipelines, while Texture
    // stays at the head of Wave 2.
    ASSERT_GE(manifest_lib->requests_with_priority.size(), 2u);
    EXPECT_THAT(manifest_lib->requests_with_priority[0].first.GetLabel(),
                ::testing::StartsWith("RrectBlur"));
    EXPECT_THAT(manifest_lib->requests_with_priority[1].first.GetLabel(),
                ::testing::StartsWith("FastGradient"));
    std::vector<std::string> wave1_labels;
    std::vector<std::string> wave2_labels;
    for (const auto& [desc, is_low] : manifest_lib->requests_with_priority) {
      if (is_low) {
        wave2_labels.emplace_back(desc.GetLabel());
      } else {
        wave1_labels.emplace_back(desc.GetLabel());
      }
    }
    EXPECT_THAT(wave1_labels, Contains(::testing::StartsWith("Clip Pipeline")));
    EXPECT_THAT(wave1_labels,
                Contains(::testing::StartsWith("SolidFill Pipeline")));
    ASSERT_FALSE(wave2_labels.empty());
    EXPECT_THAT(wave2_labels[0],
                ::testing::StartsWith("TextureFill Pipeline"));

    // Frame 1 uses LinearGradientFill and a non-default SolidFill variant.
    ContentContextOptions opts;
    opts.sample_count = SampleCount::kCount1;
    opts.blend_mode = BlendMode::kSrcOver;
    opts.depth_compare = CompareFunction::kGreaterEqual;
    opts.primitive_type = PrimitiveType::kTriangleStrip;
    opts.color_attachment_pixel_format = PixelFormat::kR8G8B8A8UNormInt;
    ctx.GetSolidFillPipeline(opts);
    ctx.GetLinearGradientFillPipeline(opts);

    ctx.OnFirstFramePresented();
    EXPECT_EQ(manifest_lib->persist_cache_calls, 1);
    EXPECT_EQ(manifest_lib->persist_manifest_calls, 1);
    EXPECT_FALSE(manifest_lib->stored_manifest.empty());
  }

  // Launch #2 (warm manifest): Wave 1 prioritizes the exact 2 manifest
  // pipelines at the head of the queue, while Wave 2 still eagerly compiles
  // all remaining default pipelines right behind them.
  requested_.clear();
  manifest_lib->requests_with_priority.clear();
  {
    ContentContext ctx(context_, nullptr);
    ASSERT_TRUE(ctx.IsValid());
    std::vector<std::string> high_labels;
    size_t low_count = 0u;
    bool seen_low = false;
    for (const auto& [desc, is_low] : manifest_lib->requests_with_priority) {
      if (is_low) {
        seen_low = true;
        low_count++;
      } else {
        EXPECT_FALSE(seen_low);
        high_labels.emplace_back(desc.GetLabel());
      }
    }
    EXPECT_EQ(high_labels.size(), 2u);
    EXPECT_THAT(high_labels,
                Contains(::testing::StartsWith("SolidFill Pipeline")));
    EXPECT_THAT(high_labels,
                Contains(::testing::StartsWith("LinearGradientFill")));
    EXPECT_GT(low_count, 20u);
  }
}

TEST(ContentContextOptionsTest,
     UsesInputAttachmentsRoundTripsAndAppliesToPipelineDescriptor) {
  ContentContextOptions opts;
  opts.sample_count = SampleCount::kCount4;
  opts.blend_mode = BlendMode::kSrcOver;
  opts.color_attachment_pixel_format = PixelFormat::kR8G8B8A8UNormInt;
  opts.has_depth_stencil_attachments = false;
  opts.uses_input_attachments = false;

  const uint64_t key_without = opts.ToKey();
  auto decoded_without = ContentContextOptions::FromKey(key_without);
  ASSERT_TRUE(decoded_without.has_value());
  EXPECT_FALSE(decoded_without->uses_input_attachments);

  PipelineDescriptor desc_without;
  desc_without.SetColorAttachmentDescriptor(0u, {});
  opts.ApplyToPipelineDescriptor(desc_without);
  EXPECT_FALSE(desc_without.UsesInputAttachments());

  opts.uses_input_attachments = true;
  const uint64_t key_with = opts.ToKey();
  EXPECT_NE(key_with, key_without);
  auto decoded_with = ContentContextOptions::FromKey(key_with);
  ASSERT_TRUE(decoded_with.has_value());
  EXPECT_TRUE(decoded_with->uses_input_attachments);

  PipelineDescriptor desc_with;
  desc_with.SetColorAttachmentDescriptor(0u, {});
  opts.ApplyToPipelineDescriptor(desc_with);
  EXPECT_TRUE(desc_with.UsesInputAttachments());
  EXPECT_FALSE(desc_with.IsEqual(desc_without));
}

TEST_F(ContentContextTest,
       OpenGLESStartupManifestPrioritizesFirstFrameAndReleasesWave2) {
  ON_CALL(*context_, GetBackendType())
      .WillByDefault(Return(Context::BackendType::kOpenGLES));
  auto allocator = std::make_shared<NiceMock<MockAllocator>>();
  ON_CALL(*allocator, OnCreateBuffer(_))
      .WillByDefault([](const DeviceBufferDescriptor& desc) {
        return std::make_shared<NiceMock<MockDeviceBuffer>>(desc);
      });
  auto manifest_lib = std::make_shared<ManifestRecordingPipelineLibrary>();
  ON_CALL(*context_, GetResourceAllocator()).WillByDefault(Return(allocator));
  ON_CALL(*context_, GetPipelineLibrary()).WillByDefault(Return(manifest_lib));
  auto* raw_manifest_lib = manifest_lib.get();
  ON_CALL(*manifest_lib, GetPipeline(_, _, _))
      .WillByDefault([this, raw_manifest_lib](const PipelineDescriptor& descriptor,
                                              bool /*async*/,
                                              bool /*threadsafe*/) {
        requested_.push_back(descriptor);
        raw_manifest_lib->requests_with_priority.emplace_back(
            descriptor, raw_manifest_lib->current_low_priority);
        return MakeRealizedPipelineFuture(descriptor);
      });

  // Launch #1 (cold manifest): Wave 1 warms Tier-0 first, Wave 2 warms all
  // remaining default pipelines at low priority, and OnFirstFramePresented
  // persists the manifest for Launch #2.
  {
    ContentContext ctx(context_, nullptr);
    ASSERT_TRUE(ctx.IsValid());
    ContentContextOptions opts;
    opts.sample_count = SampleCount::kCount1;
    opts.blend_mode = BlendMode::kSrcOver;
    opts.depth_compare = CompareFunction::kGreaterEqual;
    opts.primitive_type = PrimitiveType::kTriangleStrip;
    opts.color_attachment_pixel_format = PixelFormat::kR8G8B8A8UNormInt;
    ctx.GetSolidFillPipeline(opts);

    ctx.OnFirstFramePresented();
    EXPECT_EQ(manifest_lib->persist_manifest_calls, 1);
    EXPECT_FALSE(manifest_lib->stored_manifest.empty());
  }

  // Launch #2 (warm manifest): Wave 1 warms only the recorded Frame-1 pipeline,
  // while Wave 2 eagerly enqueues all remaining default pipelines at low
  // priority.
  requested_.clear();
  manifest_lib->requests_with_priority.clear();
  {
    ContentContext ctx(context_, nullptr);
    ASSERT_TRUE(ctx.IsValid());
    std::vector<std::string> high_labels;
    size_t low_count = 0u;
    for (const auto& [desc, is_low] : manifest_lib->requests_with_priority) {
      if (is_low) {
        low_count++;
      } else {
        high_labels.emplace_back(desc.GetLabel());
      }
    }
    EXPECT_EQ(high_labels.size(), 1u);
    EXPECT_THAT(high_labels,
                Contains(::testing::StartsWith("SolidFill Pipeline")));
    EXPECT_GT(low_count, 20u);
  }
}

}  // namespace testing
}  // namespace impeller
