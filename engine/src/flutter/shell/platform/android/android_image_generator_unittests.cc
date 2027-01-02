// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_image_generator.h"

#include <android/api-level.h>
#include <android/bitmap.h>
#include <android/data_space.h>
#include <android/imagedecoder.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/message_loop_impl.h"
#include "flutter/fml/task_runner.h"
#include "gtest/gtest.h"

struct AImageDecoder {};
struct AImageDecoderHeaderInfo {};

namespace flutter {
namespace testing {

namespace {

class RecordingTaskRunner final : public fml::TaskRunner {
 public:
  RecordingTaskRunner() : fml::TaskRunner(nullptr) {}

  void PostTask(const fml::closure& task) override {
    posted_tasks_++;
    task();
  }

  void PostTaskForTime(const fml::closure&, fml::TimePoint) override {
    posted_tasks_++;
  }

  void PostDelayedTask(const fml::closure&, fml::TimeDelta) override {
    posted_tasks_++;
  }

  bool RunsTasksOnCurrentThread() override { return false; }

  int posted_tasks() const { return posted_tasks_; }

 private:
  int posted_tasks_ = 0;
};

struct FakeDecoderState {
  int width = 4;
  int height = 2;
  int alpha_flags = ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE;
  int32_t data_space = ADATASPACE_SRGB;
  bool is_animated = false;
  int create_result = ANDROID_IMAGE_DECODER_SUCCESS;
  int decode_result = ANDROID_IMAGE_DECODER_SUCCESS;
  int set_target_size_result = ANDROID_IMAGE_DECODER_SUCCESS;
  size_t extra_min_stride = 0u;

  int create_calls = 0;
  int delete_calls = 0;
  int live_decoders = 0;
  int decode_calls = 0;
  int is_animated_calls = 0;
  int set_format_calls = 0;
  int set_dataspace_calls = 0;
  int set_target_size_calls = 0;
  int compute_sampled_size_calls = 0;
  int last_sample_size = 0;
  int32_t last_format = 0;
  int32_t last_dataspace = 0;
  int32_t target_width = 0;
  int32_t target_height = 0;
  void* last_decode_dst = nullptr;
  size_t last_decode_stride = 0u;
  size_t last_decode_size = 0u;
  bool return_null_header = false;

  AImageDecoderHeaderInfo header;
  std::vector<uint32_t> pattern;
};

FakeDecoderState* g_fake_state = nullptr;

class ScopedFakeNdkApi {
 public:
  explicit ScopedFakeNdkApi(FakeDecoderState* state) { g_fake_state = state; }
  ~ScopedFakeNdkApi() { g_fake_state = nullptr; }

  static AndroidImageGenerator::NdkDecoderApi Api() {
    AndroidImageGenerator::NdkDecoderApi api;
    api.create_from_buffer = [](const void*, size_t,
                                AImageDecoder** out_decoder) -> int {
      g_fake_state->create_calls++;
      if (g_fake_state->create_result != ANDROID_IMAGE_DECODER_SUCCESS) {
        return g_fake_state->create_result;
      }
      g_fake_state->live_decoders++;
      g_fake_state->target_width = g_fake_state->width;
      g_fake_state->target_height = g_fake_state->height;
      *out_decoder = new AImageDecoder();
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    api.delete_decoder = [](AImageDecoder* decoder) {
      g_fake_state->delete_calls++;
      g_fake_state->live_decoders--;
      delete decoder;
    };
    api.get_header_info =
        [](const AImageDecoder*) -> const AImageDecoderHeaderInfo* {
      return g_fake_state->return_null_header ? nullptr : &g_fake_state->header;
    };
    api.header_get_width = [](const AImageDecoderHeaderInfo*) -> int32_t {
      return g_fake_state->width;
    };
    api.header_get_height = [](const AImageDecoderHeaderInfo*) -> int32_t {
      return g_fake_state->height;
    };
    api.header_get_alpha_flags = [](const AImageDecoderHeaderInfo*) -> int {
      return g_fake_state->alpha_flags;
    };
    api.header_get_data_space = [](const AImageDecoderHeaderInfo*) -> int32_t {
      return g_fake_state->data_space;
    };
    api.is_animated = [](AImageDecoder*) -> bool {
      g_fake_state->is_animated_calls++;
      return g_fake_state->is_animated;
    };
    api.set_android_bitmap_format = [](AImageDecoder*, int32_t format) -> int {
      g_fake_state->set_format_calls++;
      g_fake_state->last_format = format;
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    api.set_data_space = [](AImageDecoder*, int32_t dataspace) -> int {
      g_fake_state->set_dataspace_calls++;
      g_fake_state->last_dataspace = dataspace;
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    api.set_target_size = [](AImageDecoder*, int32_t w, int32_t h) -> int {
      g_fake_state->set_target_size_calls++;
      if (g_fake_state->set_target_size_result !=
          ANDROID_IMAGE_DECODER_SUCCESS) {
        return g_fake_state->set_target_size_result;
      }
      g_fake_state->target_width = w;
      g_fake_state->target_height = h;
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    api.compute_sampled_size = [](const AImageDecoder*, int sample_size,
                                  int32_t* w, int32_t* h) -> int {
      g_fake_state->compute_sampled_size_calls++;
      g_fake_state->last_sample_size = sample_size;
      *w = std::max(1, g_fake_state->width / sample_size);
      *h = std::max(1, g_fake_state->height / sample_size);
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    api.get_minimum_stride = [](AImageDecoder*) -> size_t {
      return static_cast<size_t>(g_fake_state->target_width) * 4u +
             g_fake_state->extra_min_stride;
    };
    api.decode_image = [](AImageDecoder*, void* pixels, size_t stride,
                          size_t size) -> int {
      g_fake_state->decode_calls++;
      g_fake_state->last_decode_dst = pixels;
      g_fake_state->last_decode_stride = stride;
      g_fake_state->last_decode_size = size;
      const size_t min_stride =
          static_cast<size_t>(g_fake_state->target_width) * 4u +
          g_fake_state->extra_min_stride;
      const size_t height = static_cast<size_t>(g_fake_state->target_height);
      if (!pixels || stride < min_stride || height == 0u ||
          size < (height - 1u) * stride + min_stride) {
        ADD_FAILURE() << "decode_image precondition violated: stride=" << stride
                      << " min_stride=" << min_stride << " size=" << size
                      << " height=" << height;
        return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
      }
      if (g_fake_state->decode_result != ANDROID_IMAGE_DECODER_SUCCESS) {
        return g_fake_state->decode_result;
      }
      auto* out = static_cast<uint8_t*>(pixels);
      // Fill padding with a sentinel to catch accidental padding writes.
      std::memset(out, 0xCC, size);
      for (int y = 0; y < g_fake_state->target_height; ++y) {
        for (int x = 0; x < g_fake_state->target_width; ++x) {
          const size_t idx =
              static_cast<size_t>(y * g_fake_state->target_width + x);
          const uint32_t px =
              idx < g_fake_state->pattern.size()
                  ? g_fake_state->pattern[idx]
                  : static_cast<uint32_t>(0xFF000000u | (y << 8) | x);
          std::memcpy(out + static_cast<size_t>(y) * stride +
                          static_cast<size_t>(x) * 4u,
                      &px, sizeof(px));
        }
      }
      return ANDROID_IMAGE_DECODER_SUCCESS;
    };
    return api;
  }
};

std::vector<uint8_t> MakeFtypBox(std::string_view major,
                                 std::initializer_list<std::string_view> compat,
                                 bool size_zero = false,
                                 bool size_64 = false) {
  std::vector<uint8_t> bytes;
  const size_t header_len = size_64 ? 16u : 8u;
  const size_t total_len = header_len + 8u + compat.size() * 4u;
  auto push_be32 = [&](uint32_t v) {
    bytes.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    bytes.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    bytes.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    bytes.push_back(static_cast<uint8_t>(v & 0xFF));
  };
  if (size_zero) {
    push_be32(0u);
  } else if (size_64) {
    push_be32(1u);
  } else {
    push_be32(static_cast<uint32_t>(total_len));
  }
  bytes.insert(bytes.end(), {'f', 't', 'y', 'p'});
  if (size_64) {
    push_be32(0u);
    push_be32(static_cast<uint32_t>(total_len));
  }
  bytes.insert(bytes.end(), major.begin(), major.end());
  push_be32(0u);  // minor version
  for (auto brand : compat) {
    bytes.insert(bytes.end(), brand.begin(), brand.end());
  }
  return bytes;
}

sk_sp<SkData> ToSkData(const std::vector<uint8_t>& bytes) {
  return SkData::MakeWithCopy(bytes.data(), bytes.size());
}

}  // namespace

TEST(AndroidImageGenerator, HeaderDecodeDimensionMismatch) {
  constexpr int kHeaderW = 2;
  constexpr int kHeaderH = 2;
  SkImageInfo header_info = SkImageInfo::Make(
      kHeaderW, kHeaderH, kRGBA_8888_SkColorType, kPremul_SkAlphaType);

  constexpr int kDecodedW = 64;
  constexpr int kDecodedH = 64;
  sk_sp<SkData> decoded =
      SkData::MakeZeroInitialized(kDecodedW * kDecodedH * sizeof(uint32_t));

  // Create an AndroidImageGenerator where the dimensions in the header
  // ImageInfo do not match the dimensions of the decoded data.
  auto gen =
      AndroidImageGenerator::MakeForTesting(header_info, std::move(decoded));

  ASSERT_EQ(gen->GetInfo().dimensions(), SkISize(kHeaderW, kHeaderH));

  // AndroidImageGenerator should detect that the buffer size derived from the
  // SkImageInfo is insufficent for the decoded data.
  sk_sp<SkImage> image = gen->GetImage();
  EXPECT_EQ(image, nullptr);
}

TEST(AndroidImageGenerator, IsHeifDataDetection) {
  EXPECT_FALSE(AndroidImageGenerator::IsHeifData(nullptr, 16u));
  const auto short_heic = MakeFtypBox("heic", {});
  EXPECT_FALSE(AndroidImageGenerator::IsHeifData(short_heic.data(), 15u));

  for (std::string_view brand :
       {"heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs"}) {
    const auto box = MakeFtypBox(brand, {});
    EXPECT_TRUE(AndroidImageGenerator::IsHeifData(box.data(), box.size()))
        << brand;
  }

  const auto mif_only = MakeFtypBox("mif1", {"miaf"});
  EXPECT_TRUE(
      AndroidImageGenerator::IsHeifData(mif_only.data(), mif_only.size()));

  const auto avif_with_mif = MakeFtypBox("avif", {"avif", "mif1", "miaf"});
  EXPECT_FALSE(AndroidImageGenerator::IsHeifData(avif_with_mif.data(),
                                                 avif_with_mif.size()));

  const auto mif_with_avis = MakeFtypBox("msf1", {"avis", "iso8"});
  EXPECT_FALSE(AndroidImageGenerator::IsHeifData(mif_with_avis.data(),
                                                 mif_with_avis.size()));

  const auto mif_with_heic_and_avif = MakeFtypBox("mif1", {"avif", "heic"});
  EXPECT_TRUE(AndroidImageGenerator::IsHeifData(mif_with_heic_and_avif.data(),
                                                mif_with_heic_and_avif.size()));

  const auto box_zero = MakeFtypBox("heic", {}, /*size_zero=*/true);
  EXPECT_TRUE(
      AndroidImageGenerator::IsHeifData(box_zero.data(), box_zero.size()));

  const auto box_64 = MakeFtypBox("heix", {}, /*size_zero=*/false,
                                  /*size_64=*/true);
  EXPECT_TRUE(AndroidImageGenerator::IsHeifData(box_64.data(), box_64.size()));

  // Declared box size exceeds buffer.
  auto truncated = MakeFtypBox("heic", {"mif1"});
  truncated.pop_back();
  EXPECT_FALSE(
      AndroidImageGenerator::IsHeifData(truncated.data(), truncated.size()));

  // Non-ftyp bytes (PNG signature).
  const std::array<uint8_t, 16> png = {
      0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 0, 0, 0, 0, 0};
  EXPECT_FALSE(AndroidImageGenerator::IsHeifData(png.data(), png.size()));
}

TEST(AndroidImageGenerator, NdkLazyHeaderAndDirectDecode) {
  FakeDecoderState state;
  state.width = 3;
  state.height = 2;
  state.alpha_flags = ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE;
  ScopedFakeNdkApi scope(&state);

  auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
  auto data = ToSkData(MakeFtypBox("avif", {"mif1"}));
  int exif_calls = 0;
  int fallback_calls = 0;

  auto gen = AndroidImageGenerator::MakeFromDataForTesting(
      data, runner, ScopedFakeNdkApi::Api(), /*api_level=*/35,
      [&](const sk_sp<SkData>&) {
        exif_calls++;
        return 0;
      },
      [&](const sk_sp<SkData>&) {
        fallback_calls++;
        return AndroidImageGenerator::DecodedBitmap{};
      });
  ASSERT_NE(gen, nullptr);
  EXPECT_EQ(runner->posted_tasks(), 0);
  EXPECT_EQ(state.create_calls, 1);
  EXPECT_EQ(state.decode_calls, 0);
  EXPECT_EQ(state.live_decoders, 1);
  EXPECT_EQ(gen->GetInfo().dimensions(), SkISize::Make(3, 2));
  EXPECT_EQ(gen->GetInfo().alphaType(), kOpaque_SkAlphaType);

  constexpr size_t kRowBytes = 16u;  // padded from 12 bytes
  std::vector<uint8_t> dst(kRowBytes * 2u, 0u);
  const SkImageInfo req =
      SkImageInfo::Make(3, 2, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  EXPECT_TRUE(gen->GetPixels(req, dst.data(), kRowBytes, 0u, std::nullopt));
  EXPECT_EQ(state.decode_calls, 1);
  EXPECT_EQ(state.last_decode_dst, dst.data());
  EXPECT_EQ(state.last_decode_stride, kRowBytes);
  EXPECT_EQ(state.last_format, ANDROID_BITMAP_FORMAT_RGBA_8888);
  EXPECT_EQ(state.last_dataspace, ADATASPACE_SRGB);
  EXPECT_EQ(state.set_target_size_calls, 0);
  EXPECT_EQ(state.live_decoders, 0);
  EXPECT_EQ(exif_calls, 0);
  EXPECT_EQ(fallback_calls, 0);

  uint32_t px = 0u;
  std::memcpy(&px, dst.data() + kRowBytes + 8u, sizeof(px));
  EXPECT_EQ(px, 0xFF000102u);
}

TEST(AndroidImageGenerator, NdkInvalidInputReturnsNull) {
  FakeDecoderState state;
  ScopedFakeNdkApi scope(&state);
  auto runner = fml::MakeRefCounted<RecordingTaskRunner>();

  // Empty data.
  EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                SkData::MakeEmpty(), runner, ScopedFakeNdkApi::Api(), 35,
                nullptr, nullptr),
            nullptr);

  // Create failure on non-API-36 returns null without posting to task_runner.
  state.create_result = ANDROID_IMAGE_DECODER_INVALID_INPUT;
  EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                ToSkData(MakeFtypBox("heic", {})), runner,
                ScopedFakeNdkApi::Api(), 35, nullptr, nullptr),
            nullptr);
  EXPECT_EQ(runner->posted_tasks(), 0);
  EXPECT_EQ(state.live_decoders, 0);

  // Null header deletes decoder and returns null.
  state.create_result = ANDROID_IMAGE_DECODER_SUCCESS;
  state.return_null_header = true;
  EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                ToSkData(MakeFtypBox("avif", {})), runner,
                ScopedFakeNdkApi::Api(), 35, nullptr, nullptr),
            nullptr);
  EXPECT_EQ(state.live_decoders, 0);

  // Zero dimensions delete decoder and returns null.
  state.return_null_header = false;
  state.width = 0;
  EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                ToSkData(MakeFtypBox("avif", {})), runner,
                ScopedFakeNdkApi::Api(), 35, nullptr, nullptr),
            nullptr);
  EXPECT_EQ(state.live_decoders, 0);
}

TEST(AndroidImageGenerator, NdkScaledDimensionsAndReuse) {
  FakeDecoderState state;
  state.width = 400;
  state.height = 200;
  state.alpha_flags = ANDROID_BITMAP_FLAGS_ALPHA_PREMUL;
  ScopedFakeNdkApi scope(&state);

  // API 30-35 returns full dimensions to avoid nearest-neighbor subsampling.
  auto gen_35 = AndroidImageGenerator::MakeFromDataForTesting(
      ToSkData(MakeFtypBox("avif", {})), nullptr, ScopedFakeNdkApi::Api(), 35,
      nullptr, nullptr);
  ASSERT_NE(gen_35, nullptr);
  EXPECT_EQ(gen_35->GetInfo().alphaType(), kPremul_SkAlphaType);
  EXPECT_EQ(gen_35->GetScaledDimensions(0.25f), SkISize::Make(400, 200));
  EXPECT_EQ(gen_35->GetScaledDimensions(1.0f / 3.0f), SkISize::Make(400, 200));
  EXPECT_EQ(state.compute_sampled_size_calls, 0);
  gen_35.reset();
  EXPECT_EQ(state.live_decoders, 0);

  // API 36+ uses compute_sampled_size and rounds 1/3 to sample_size=3.
  state.create_calls = 0;
  auto gen = AndroidImageGenerator::MakeFromDataForTesting(
      ToSkData(MakeFtypBox("avif", {})), nullptr, ScopedFakeNdkApi::Api(), 36,
      nullptr, nullptr);
  ASSERT_NE(gen, nullptr);
  EXPECT_EQ(gen->GetScaledDimensions(1.0f), SkISize::Make(400, 200));
  EXPECT_EQ(gen->GetScaledDimensions(0.0f), SkISize::Make(400, 200));
  EXPECT_EQ(gen->GetScaledDimensions(-0.5f), SkISize::Make(400, 200));
  EXPECT_EQ(state.compute_sampled_size_calls, 0);

  EXPECT_EQ(gen->GetScaledDimensions(1.0f / 3.0f), SkISize::Make(133, 66));
  EXPECT_EQ(state.last_sample_size, 3);
  EXPECT_EQ(gen->GetScaledDimensions(0.25f), SkISize::Make(100, 50));
  EXPECT_EQ(state.last_sample_size, 4);
  EXPECT_EQ(state.create_calls, 1);

  std::vector<uint8_t> dst(100u * 50u * 4u);
  const SkImageInfo req =
      SkImageInfo::Make(100, 50, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  EXPECT_TRUE(gen->GetPixels(req, dst.data(), 400u, 0u, std::nullopt));
  EXPECT_EQ(state.create_calls, 1);
  EXPECT_EQ(state.set_target_size_calls, 1);
  EXPECT_EQ(state.target_width, 100);
  EXPECT_EQ(state.target_height, 50);
  EXPECT_EQ(state.live_decoders, 0);
}

TEST(AndroidImageGenerator, NdkRepeatedGetPixelsRecreatesDecoder) {
  FakeDecoderState state;
  state.width = 2;
  state.height = 2;
  ScopedFakeNdkApi scope(&state);

  auto gen = AndroidImageGenerator::MakeFromDataForTesting(
      ToSkData(MakeFtypBox("avif", {})), nullptr, ScopedFakeNdkApi::Api(), 35,
      nullptr, nullptr);
  ASSERT_NE(gen, nullptr);

  std::vector<uint8_t> dst(16u);
  const SkImageInfo req =
      SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
  EXPECT_TRUE(gen->GetPixels(req, dst.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(state.create_calls, 1);
  EXPECT_EQ(state.live_decoders, 0);

  EXPECT_TRUE(gen->GetPixels(req, dst.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(state.create_calls, 2);
  EXPECT_EQ(state.decode_calls, 2);
  EXPECT_EQ(state.live_decoders, 0);
}

TEST(AndroidImageGenerator, NdkGetPixelsValidation) {
  FakeDecoderState state;
  state.width = 2;
  state.height = 2;
  state.alpha_flags = ANDROID_BITMAP_FLAGS_ALPHA_PREMUL;
  ScopedFakeNdkApi scope(&state);

  auto gen = AndroidImageGenerator::MakeFromDataForTesting(
      ToSkData(MakeFtypBox("avif", {})), nullptr, ScopedFakeNdkApi::Api(), 35,
      nullptr, nullptr);
  ASSERT_NE(gen, nullptr);

  std::vector<uint8_t> dst(32u);
  const SkImageInfo valid =
      SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  EXPECT_FALSE(gen->GetPixels(valid, nullptr, 8u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(valid, dst.data(), 8u, 1u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(
      SkImageInfo::Make(2, 2, kBGRA_8888_SkColorType, kPremul_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(
      SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(valid, dst.data(), 4u, 0u, std::nullopt));
  // Unaligned row_bytes and non-positive dimensions must keep decoder_ intact.
  EXPECT_FALSE(gen->GetPixels(valid, dst.data(), 9u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(
      SkImageInfo::Make(0, 2, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(
      SkImageInfo::Make(2, 0, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(state.decode_calls, 0);
  EXPECT_EQ(state.live_decoders, 1);

  // Subsequent valid GetPixels reuses the original decoder without recreating.
  EXPECT_TRUE(gen->GetPixels(valid, dst.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(state.create_calls, 1);
  EXPECT_EQ(state.decode_calls, 1);
  EXPECT_EQ(state.live_decoders, 0);
}

TEST(AndroidImageGenerator, NdkPre36HeifExifFlip) {
  const auto heic = ToSkData(MakeFtypBox("heic", {"mif1"}));

  // Normal orientation with tight min_stride decodes directly without staging.
  {
    FakeDecoderState state;
    state.width = 3;
    state.height = 2;
    ScopedFakeNdkApi scope(&state);
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/35,
        [](const sk_sp<SkData>&) { return 1; }, nullptr);
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(24u, 0u);
    EXPECT_TRUE(gen->GetPixels(
        SkImageInfo::Make(3, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 12u, 0u, std::nullopt));
    EXPECT_EQ(state.last_decode_dst, dst.data());
  }

  // Non-square 3x2 image: [10, 20, 30] / [40, 50, 60].
  const std::vector<uint32_t> pattern = {10u, 20u, 30u, 40u, 50u, 60u};
  struct Case {
    int orientation;
    std::array<uint32_t, 6> expected;
  };
  const std::array<Case, 5> cases = {{
      {1, {10u, 20u, 30u, 40u, 50u, 60u}},  // NORMAL
      {2, {30u, 20u, 10u, 60u, 50u, 40u}},  // FLIP_HORIZONTAL
      {4, {40u, 50u, 60u, 10u, 20u, 30u}},  // FLIP_VERTICAL
      {5, {40u, 50u, 60u, 10u, 20u, 30u}},  // TRANSPOSE (flip Y after rot)
      {7, {30u, 20u, 10u, 60u, 50u, 40u}},  // TRANSVERSE (flip X after rot)
  }};

  for (const auto& tc : cases) {
    FakeDecoderState state;
    state.width = 3;
    state.height = 2;
    state.extra_min_stride = 4u;  // 16-byte min_stride > 12-byte tight_stride
    state.pattern = pattern;
    ScopedFakeNdkApi scope(&state);

    int exif_calls = 0;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/35,
        [&](const sk_sp<SkData>&) {
          exif_calls++;
          return tc.orientation;
        },
        nullptr);
    ASSERT_NE(gen, nullptr);

    constexpr size_t kDstRowBytes = 20u;
    std::vector<uint8_t> dst(kDstRowBytes * 2u, 0x5Au);
    const SkImageInfo req =
        SkImageInfo::Make(3, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
    EXPECT_TRUE(
        gen->GetPixels(req, dst.data(), kDstRowBytes, 0u, std::nullopt));
    EXPECT_EQ(exif_calls, 1);
    EXPECT_NE(state.last_decode_dst, dst.data());
    // Padding bytes after tight_stride (12 bytes) must remain untouched.
    EXPECT_EQ(dst[12], 0x5Au);
    EXPECT_EQ(dst[kDstRowBytes + 12], 0x5Au);
    std::array<uint32_t, 6> actual{};
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 3; ++x) {
        std::memcpy(&actual[static_cast<size_t>(y * 3 + x)],
                    dst.data() + static_cast<size_t>(y) * kDstRowBytes +
                        static_cast<size_t>(x) * 4u,
                    4u);
      }
    }
    EXPECT_EQ(actual, tc.expected) << "orientation=" << tc.orientation;
    EXPECT_EQ(state.live_decoders, 0);
  }

  // API 36+ HEIF skips the EXIF callback.
  FakeDecoderState state;
  state.width = 2;
  state.height = 2;
  ScopedFakeNdkApi scope(&state);
  int exif_calls = 0;
  auto gen = AndroidImageGenerator::MakeFromDataForTesting(
      heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/36,
      [&](const sk_sp<SkData>&) {
        exif_calls++;
        return 2;
      },
      nullptr);
  ASSERT_NE(gen, nullptr);
  std::vector<uint8_t> dst(16u);
  EXPECT_TRUE(gen->GetPixels(
      SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(exif_calls, 0);
}

TEST(AndroidImageGenerator, NdkApi36HeifFallback) {
  const auto heic = ToSkData(MakeFtypBox("heic", {}));
  // 2x2 source bitmap stored with 12-byte stride (4 bytes padding).
  std::vector<uint8_t> fb_bytes(24u, 0xEEu);
  const std::array<uint32_t, 4> fb_px = {0xFF112233u, 0xFF445566u, 0xFF778899u,
                                         0xFFAABBCCu};
  std::memcpy(fb_bytes.data() + 0, &fb_px[0], 4);
  std::memcpy(fb_bytes.data() + 4, &fb_px[1], 4);
  std::memcpy(fb_bytes.data() + 12, &fb_px[2], 4);
  std::memcpy(fb_bytes.data() + 16, &fb_px[3], 4);

  auto make_fallback = [&]() {
    return AndroidImageGenerator::DecodedBitmap{
        .data = ToSkData(fb_bytes),
        .width = 2,
        .height = 2,
        .stride = 12u,
    };
  };

  // Same-size decode failure falls back on API 36.
  {
    FakeDecoderState state;
    state.width = 2;
    state.height = 2;
    state.decode_result = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    ScopedFakeNdkApi scope(&state);

    int fallback_calls = 0;
    int live_during_fallback = -1;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/36, nullptr,
        [&](const sk_sp<SkData>&) {
          fallback_calls++;
          live_during_fallback = state.live_decoders;
          return make_fallback();
        });
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(32u, 0x5Au);
    EXPECT_TRUE(gen->GetPixels(
        SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 16u, 0u, std::nullopt));
    EXPECT_EQ(fallback_calls, 1);
    EXPECT_EQ(live_during_fallback, 0);
    uint32_t got0 = 0, got3 = 0;
    std::memcpy(&got0, dst.data(), 4);
    std::memcpy(&got3, dst.data() + 16 + 4, 4);
    EXPECT_EQ(got0, fb_px[0]);
    EXPECT_EQ(got3, fb_px[3]);
    EXPECT_EQ(dst[8], 0x5Au);
  }

  // Scaled decode failure uses SkPixmap::scalePixels on API 36.
  {
    FakeDecoderState state;
    state.width = 2;
    state.height = 2;
    state.decode_result = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    ScopedFakeNdkApi scope(&state);

    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/36, nullptr,
        [&](const sk_sp<SkData>&) { return make_fallback(); });
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(4u, 0u);
    EXPECT_TRUE(gen->GetPixels(
        SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 4u, 0u, std::nullopt));
  }

  // API 36 HEIF header failure falls through to legacy task_runner path
  // non-fatally (abort_on_jni_exception = false).
  {
    FakeDecoderState state;
    state.create_result = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    ScopedFakeNdkApi scope(&state);
    auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
    EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                  heic, runner, ScopedFakeNdkApi::Api(), /*api_level=*/36,
                  nullptr, nullptr),
              nullptr);
    EXPECT_EQ(runner->posted_tasks(), 1);
  }

  // API 36 HEIF does NOT fall back on BAD_PARAMETER or INVALID_SCALE.
  for (int status : {ANDROID_IMAGE_DECODER_BAD_PARAMETER,
                     ANDROID_IMAGE_DECODER_INVALID_SCALE}) {
    FakeDecoderState state;
    state.create_result = status;
    ScopedFakeNdkApi scope(&state);
    auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
    EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                  heic, runner, ScopedFakeNdkApi::Api(), /*api_level=*/36,
                  nullptr, nullptr),
              nullptr);
    EXPECT_EQ(runner->posted_tasks(), 0) << "status=" << status;

    state.create_result = ANDROID_IMAGE_DECODER_SUCCESS;
    state.width = 2;
    state.height = 2;
    state.decode_result = status;
    int fallback_calls = 0;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/36, nullptr,
        [&](const sk_sp<SkData>&) {
          fallback_calls++;
          return make_fallback();
        });
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(16u);
    EXPECT_FALSE(gen->GetPixels(
        SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 8u, 0u, std::nullopt));
    EXPECT_EQ(fallback_calls, 0) << "status=" << status;
  }

  // INVALID_SCALE from set_target_size does NOT trigger API 36 fallback.
  {
    FakeDecoderState state;
    state.width = 4;
    state.height = 4;
    state.set_target_size_result = ANDROID_IMAGE_DECODER_INVALID_SCALE;
    ScopedFakeNdkApi scope(&state);
    int fallback_calls = 0;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/36, nullptr,
        [&](const sk_sp<SkData>&) {
          fallback_calls++;
          return make_fallback();
        });
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(4u);
    EXPECT_FALSE(gen->GetPixels(
        SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 4u, 0u, std::nullopt));
    EXPECT_EQ(fallback_calls, 0);
  }

  // API 37 HEIF does NOT invoke the API 36 fallback.
  {
    FakeDecoderState state;
    state.width = 2;
    state.height = 2;
    state.decode_result = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    ScopedFakeNdkApi scope(&state);

    int fallback_calls = 0;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), /*api_level=*/37, nullptr,
        [&](const sk_sp<SkData>&) {
          fallback_calls++;
          return make_fallback();
        });
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(16u);
    EXPECT_FALSE(gen->GetPixels(
        SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType),
        dst.data(), 8u, 0u, std::nullopt));
    EXPECT_EQ(fallback_calls, 0);
  }
}

TEST(AndroidImageGenerator, NdkStagingAndColorSpace) {
  auto api = ScopedFakeNdkApi::Api();
  EXPECT_TRUE(api.IsValid());
  api.is_animated = nullptr;
  EXPECT_TRUE(api.IsValid());
  api.header_get_data_space = nullptr;
  EXPECT_FALSE(api.IsValid());

  const auto heic = ToSkData(MakeFtypBox("heic", {}));
  const SkImageInfo req =
      SkImageInfo::Make(3, 2, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);

  // min_stride > tight_stride succeeds even when dst row_bytes == tight_stride.
  {
    FakeDecoderState state;
    state.width = 3;
    state.height = 2;
    state.extra_min_stride = 8u;  // 20-byte min_stride vs 12-byte tight_stride
    state.pattern = {1u, 2u, 3u, 4u, 5u, 6u};
    ScopedFakeNdkApi scope(&state);
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), 36, nullptr, nullptr);
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(24u, 0u);
    EXPECT_TRUE(gen->GetPixels(req, dst.data(), 12u, 0u, std::nullopt));
    EXPECT_NE(state.last_decode_dst, dst.data());
    EXPECT_EQ(state.last_decode_stride, 20u);
    uint32_t last_px = 0u;
    std::memcpy(&last_px, dst.data() + 20u, sizeof(last_px));
    EXPECT_EQ(last_px, 6u);
  }

  // Non-sRGB data spaces stage to avoid in-place readbacks from GPU memory.
  for (int32_t ds : {static_cast<int32_t>(ADATASPACE_DISPLAY_P3),
                     static_cast<int32_t>(ADATASPACE_UNKNOWN)}) {
    FakeDecoderState state;
    state.width = 3;
    state.height = 2;
    state.data_space = ds;
    ScopedFakeNdkApi scope(&state);
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), 36, nullptr, nullptr);
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(24u, 0u);
    EXPECT_TRUE(gen->GetPixels(req, dst.data(), 12u, 0u, std::nullopt));
    EXPECT_NE(state.last_decode_dst, dst.data()) << "data_space=" << ds;
  }

  // Fallible staging allocation failure returns false without decoding or
  // invoking API 36 fallback.
  auto fail_alloc = [](size_t) -> std::unique_ptr<uint8_t[]> {
    return nullptr;
  };
  for (int mode = 0; mode < 3; ++mode) {
    FakeDecoderState state;
    state.width = 3;
    state.height = 2;
    int api_level = 36;
    AndroidImageGenerator::ExifOrientationFn exif_fn = nullptr;
    if (mode == 0) {
      api_level = 35;
      exif_fn = [](const sk_sp<SkData>&) { return 2; };  // EXIF flip
    } else if (mode == 1) {
      state.extra_min_stride = 4u;  // min_stride > tight_stride
    } else {
      state.data_space = ADATASPACE_DISPLAY_P3;  // non-sRGB color xform
    }
    ScopedFakeNdkApi scope(&state);
    int fallback_calls = 0;
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        heic, nullptr, ScopedFakeNdkApi::Api(), api_level, exif_fn,
        [&](const sk_sp<SkData>&) {
          fallback_calls++;
          return AndroidImageGenerator::DecodedBitmap{};
        },
        fail_alloc);
    ASSERT_NE(gen, nullptr);
    std::vector<uint8_t> dst(32u, 0u);
    EXPECT_FALSE(gen->GetPixels(req, dst.data(), 12u, 0u, std::nullopt))
        << "mode=" << mode;
    EXPECT_EQ(state.decode_calls, 0) << "mode=" << mode;
    EXPECT_EQ(fallback_calls, 0) << "mode=" << mode;
    EXPECT_EQ(state.live_decoders, 0) << "mode=" << mode;
  }
}

TEST(AndroidImageGenerator, NdkAnimatedAndSequenceRouting) {
  // API 31+ with is_animated=true routes to legacy JNI and releases decoder.
  {
    FakeDecoderState state;
    state.is_animated = true;
    ScopedFakeNdkApi scope(&state);
    auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
    EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                  ToSkData(MakeFtypBox("heic", {"mif1"})), runner,
                  ScopedFakeNdkApi::Api(), /*api_level=*/31, nullptr, nullptr),
              nullptr);
    EXPECT_EQ(state.is_animated_calls, 1);
    EXPECT_EQ(state.live_decoders, 0);
    EXPECT_EQ(runner->posted_tasks(), 1);
  }

  // API 31+ with is_animated=false keeps the container on NDK even if ftyp
  // lists a sequence brand.
  {
    FakeDecoderState state;
    state.is_animated = false;
    ScopedFakeNdkApi scope(&state);
    auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
    auto gen = AndroidImageGenerator::MakeFromDataForTesting(
        ToSkData(MakeFtypBox("msf1", {"hevc"})), runner,
        ScopedFakeNdkApi::Api(), /*api_level=*/31, nullptr, nullptr);
    ASSERT_NE(gen, nullptr);
    EXPECT_EQ(state.is_animated_calls, 1);
    EXPECT_EQ(runner->posted_tasks(), 0);
  }

  // API 30 (and API 35 when is_animated is unavailable) routes sequence brands
  // to legacy JNI while keeping still heic/avif on NDK.
  for (int api_level : {30, 35}) {
    auto api = ScopedFakeNdkApi::Api();
    if (api_level == 35) {
      api.is_animated = nullptr;
    }
    for (std::string_view brand : {"msf1", "hevc", "hevx", "avis"}) {
      FakeDecoderState state;
      ScopedFakeNdkApi scope(&state);
      auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
      EXPECT_EQ(AndroidImageGenerator::MakeFromDataForTesting(
                    ToSkData(MakeFtypBox("mif1", {brand})), runner, api,
                    api_level, nullptr, nullptr),
                nullptr)
          << "api=" << api_level << " brand=" << brand;
      EXPECT_EQ(state.create_calls, 0)
          << "api=" << api_level << " brand=" << brand;
      EXPECT_EQ(runner->posted_tasks(), 1)
          << "api=" << api_level << " brand=" << brand;
    }
    for (std::string_view brand : {"heic", "avif"}) {
      FakeDecoderState state;
      ScopedFakeNdkApi scope(&state);
      auto runner = fml::MakeRefCounted<RecordingTaskRunner>();
      auto gen = AndroidImageGenerator::MakeFromDataForTesting(
          ToSkData(MakeFtypBox(brand, {})), runner, api, api_level, nullptr,
          nullptr);
      ASSERT_NE(gen, nullptr) << "api=" << api_level << " brand=" << brand;
      EXPECT_EQ(runner->posted_tasks(), 0)
          << "api=" << api_level << " brand=" << brand;
    }
  }
}

TEST(AndroidImageGenerator, DirectByteBufferSizeLimit) {
  EXPECT_FALSE(AndroidImageGenerator::CanWrapInDirectByteBufferSize(0u));
  EXPECT_TRUE(AndroidImageGenerator::CanWrapInDirectByteBufferSize(1u));
  constexpr size_t kMaxJint =
      static_cast<size_t>(std::numeric_limits<jint>::max());
  EXPECT_TRUE(AndroidImageGenerator::CanWrapInDirectByteBufferSize(kMaxJint));
  if constexpr (sizeof(size_t) > sizeof(jint)) {
    EXPECT_FALSE(
        AndroidImageGenerator::CanWrapInDirectByteBufferSize(kMaxJint + 1u));
    EXPECT_FALSE(AndroidImageGenerator::CanWrapInDirectByteBufferSize(
        std::numeric_limits<size_t>::max()));
  }
}

TEST(AndroidImageGenerator, LegacyZeroDimensionsAndStrideCopy) {
  // Non-positive dimensions leave IsValidImageData() false and signal latch.
  for (std::pair<int, int> dims :
       std::array<std::pair<int, int>, 3>{{{0, 0}, {0, 4}, {4, -1}}}) {
    std::shared_ptr<AndroidImageGenerator> gen(
        new AndroidImageGenerator(SkData::MakeEmpty()));
    AndroidImageGenerator::NativeImageHeaderCallback(
        nullptr, nullptr, reinterpret_cast<jlong>(gen.get()), dims.first,
        dims.second);
    EXPECT_FALSE(gen->IsValidImageData()) << dims.first << "x" << dims.second;
  }

  // Legacy path copies row-by-row when software_decoded_stride_ > 0.
  std::vector<uint8_t> src(24u, 0xEEu);  // 2x2 with 12-byte stride
  const std::array<uint32_t, 4> px = {0xFF010203u, 0xFF040506u, 0xFF070809u,
                                      0xFF0A0B0Cu};
  std::memcpy(src.data() + 0, &px[0], 4u);
  std::memcpy(src.data() + 4, &px[1], 4u);
  std::memcpy(src.data() + 12, &px[2], 4u);
  std::memcpy(src.data() + 16, &px[3], 4u);

  const SkImageInfo info =
      SkImageInfo::Make(2, 2, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  auto gen = AndroidImageGenerator::MakeForTesting(info, ToSkData(src));
  gen->software_decoded_width_ = 2;
  gen->software_decoded_height_ = 2;
  gen->software_decoded_stride_ = 12u;

  // Reject dimension mismatch and unaligned row_bytes.
  std::vector<uint8_t> dst(32u, 0x5Au);
  EXPECT_FALSE(gen->GetPixels(
      SkImageInfo::Make(2, 1, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
      dst.data(), 8u, 0u, std::nullopt));
  EXPECT_FALSE(gen->GetPixels(info, dst.data(), 9u, 0u, std::nullopt));

  // Copy into tightly packed destination (row_bytes=8 < source stride=12).
  std::vector<uint8_t> tight(16u, 0x5Au);
  EXPECT_TRUE(gen->GetPixels(info, tight.data(), 8u, 0u, std::nullopt));
  std::array<uint32_t, 4> got{};
  std::memcpy(got.data(), tight.data(), 16u);
  EXPECT_EQ(got, px);

  // Copy into padded destination (row_bytes=16), preserving trailing padding.
  EXPECT_TRUE(gen->GetPixels(info, dst.data(), 16u, 0u, std::nullopt));
  std::memcpy(&got[0], dst.data() + 0, 4u);
  std::memcpy(&got[1], dst.data() + 4, 4u);
  std::memcpy(&got[2], dst.data() + 16, 4u);
  std::memcpy(&got[3], dst.data() + 20, 4u);
  EXPECT_EQ(got, px);
  EXPECT_EQ(dst[8], 0x5Au);
  EXPECT_EQ(dst[24], 0x5Au);
}

TEST(AndroidImageGenerator, NativeHeaderCallbackIgnoresZeroAddress) {
  AndroidImageGenerator::NativeImageHeaderCallback(nullptr, nullptr, 0, 100,
                                                   200);
}

TEST(AndroidImageGenerator, RealNdkDecodesValidPngWithoutTaskRunner) {
  if (android_get_device_api_level() < 30) {
    GTEST_SKIP() << "Requires Android API 30+";
  }
  // 2x1 8-bit RGBA PNG: px0=(0x12, 0x34, 0x56, 0xFF),
  // px1=(0xAB, 0xCD, 0xEF, 0x80).
  const std::array<uint8_t, 74> kPng = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00,
      0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
      0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0xF4, 0x22, 0x7F, 0x8A,
      0x00, 0x00, 0x00, 0x11, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63,
      0x10, 0x32, 0x09, 0xFB, 0xBF, 0xFA, 0xEC, 0xFB, 0x06, 0x00, 0x10,
      0x75, 0x04, 0x83, 0x81, 0xF3, 0x00, 0xAD, 0x00, 0x00, 0x00, 0x00,
      0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
  auto gen = AndroidImageGenerator::MakeFromData(
      SkData::MakeWithCopy(kPng.data(), kPng.size()), nullptr);
  ASSERT_NE(gen, nullptr);
  EXPECT_EQ(gen->GetInfo().dimensions(), SkISize::Make(2, 1));
  EXPECT_EQ(gen->GetInfo().alphaType(), kPremul_SkAlphaType);

  std::array<uint8_t, 8> pixels{};
  const SkImageInfo req =
      SkImageInfo::Make(2, 1, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  ASSERT_TRUE(gen->GetPixels(req, pixels.data(), 8u, 0u, std::nullopt));
  EXPECT_EQ(pixels[0], 0x12);
  EXPECT_EQ(pixels[1], 0x34);
  EXPECT_EQ(pixels[2], 0x56);
  EXPECT_EQ(pixels[3], 0xFF);
  EXPECT_NEAR(pixels[4], 0x56, 1);
  EXPECT_NEAR(pixels[5], 0x67, 1);
  EXPECT_NEAR(pixels[6], 0x78, 1);
  EXPECT_EQ(pixels[7], 0x80);
}

TEST(AndroidImageGenerator, RealNdkRejectsGarbageWithoutTaskRunner) {
  if (android_get_device_api_level() < 30) {
    GTEST_SKIP() << "Requires Android API 30+";
  }
  const std::array<uint8_t, 16> garbage = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3, 4,
                                           5,    6,    7,    8,    9, 0, 1, 2};
  EXPECT_EQ(AndroidImageGenerator::MakeFromData(
                SkData::MakeWithCopy(garbage.data(), garbage.size()), nullptr),
            nullptr);
}

}  // namespace testing
}  // namespace flutter
