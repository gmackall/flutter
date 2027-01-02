// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/lib/ui/painting/image_decoder_no_gl_unittests.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <vector>

#include "flutter/fml/endianness.h"
#include "impeller/renderer/capabilities.h"

#if IMPELLER_SUPPORTS_RENDERING
#include "impeller/renderer/command_buffer_scheduling_receipt.h"
#include "impeller/renderer/testing/mocks.h"
#endif  // IMPELLER_SUPPORTS_RENDERING

#include "include/core/SkBitmap.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkColorType.h"
#include "third_party/skia/include/codec/SkPngDecoder.h"

namespace flutter {
namespace testing {

// Tests are disabled for fuchsia.
#if defined(OS_FUCHSIA)
#pragma GCC diagnostic ignored "-Wunreachable-code"
#endif

namespace {

bool IsPngWithPLTE(const uint8_t* bytes, size_t size) {
  constexpr std::string_view kPngMagic = "\x89PNG\x0d\x0a\x1a\x0a";
  constexpr std::string_view kPngPlte = "PLTE";
  constexpr uint32_t kLengthBytes = 4;
  constexpr uint32_t kTypeBytes = 4;
  constexpr uint32_t kCrcBytes = 4;

  if (size < kPngMagic.size()) {
    return false;
  }

  if (memcmp(bytes, kPngMagic.data(), kPngMagic.size()) != 0) {
    return false;
  }

  const uint8_t* end = bytes + size;
  const uint8_t* loc = bytes + kPngMagic.size();
  while (loc + kLengthBytes + kTypeBytes <= end) {
    uint32_t chunk_length =
        fml::BigEndianToArch(*reinterpret_cast<const uint32_t*>(loc));

    if (memcmp(loc + kLengthBytes, kPngPlte.data(), kPngPlte.size()) == 0) {
      return true;
    }

    loc += kLengthBytes + kTypeBytes + chunk_length + kCrcBytes;
  }

  return false;
}

}  // namespace

float HalfToFloat(uint16_t half) {
  switch (half) {
    case 0x7c00:
      return std::numeric_limits<float>::infinity();
    case 0xfc00:
      return -std::numeric_limits<float>::infinity();
  }
  bool negative = half >> 15;
  uint16_t exponent = (half >> 10) & 0x1f;
  uint16_t fraction = half & 0x3ff;
  float fExponent = exponent - 15.0f;
  float fFraction = static_cast<float>(fraction) / 1024.f;
  float pow_value = powf(2.0f, fExponent);
  return (negative ? -1.f : 1.f) * pow_value * (1.0f + fFraction);
}

float DecodeBGR10(uint32_t x) {
  const float max = 1.25098f;
  const float min = -0.752941f;
  const float intercept = min;
  const float slope = (max - min) / 1024.0f;
  return (x * slope) + intercept;
}

TEST(ImageDecoderNoGLTest, ImpellerUploadTracksSchedulingReceipt) {
#if !IMPELLER_SUPPORTS_RENDERING
  GTEST_SKIP() << "Test only supported with Impeller rendering.";
#else
  using ::impeller::testing::MockBlitPass;
  using ::impeller::testing::MockCommandBuffer;
  using ::impeller::testing::MockCommandQueue;
  using ::impeller::testing::MockImpellerContext;
  using ::testing::_;
  using ::testing::Return;

  auto context = std::make_shared<MockImpellerContext>();
  auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
  auto command_buffer = std::make_shared<MockCommandBuffer>(context);
  const std::shared_ptr<impeller::CommandBuffer> submitted_command_buffer =
      command_buffer;
  auto blit_pass = std::make_shared<MockBlitPass>();
  auto command_queue = std::make_shared<MockCommandQueue>();
  std::shared_ptr<impeller::CommandBufferSchedulingReceipt> receipt =
      std::make_shared<impeller::CommandBufferSchedulingReceiptState>();

  EXPECT_CALL(*context, GetResourceAllocator).WillOnce(Return(allocator));
  EXPECT_CALL(*context, CreateCommandBuffer).WillOnce(Return(command_buffer));
  EXPECT_CALL(*context, GetCommandQueue).WillOnce(Return(command_queue));
  EXPECT_CALL(*context, TrackPendingImageUpload(receipt));
  EXPECT_CALL(*command_buffer, SetLabel(_));
  EXPECT_CALL(*command_buffer, OnCreateBlitPass).WillOnce(Return(blit_pass));
  EXPECT_CALL(*command_buffer, OnWaitUntilCompleted);
  EXPECT_CALL(*blit_pass, IsValid).WillOnce(Return(true));
  EXPECT_CALL(*blit_pass, OnSetLabel(_)).Times(2);
  EXPECT_CALL(*blit_pass, OnCopyBufferToTextureCommand(_, _, _, _, _, _, _))
      .WillOnce(Return(true));
  EXPECT_CALL(*blit_pass, EncodeCommands).WillOnce(Return(true));
  EXPECT_CALL(*command_queue, SubmitWithReceipt(submitted_command_buffer, _))
      .WillOnce([receipt](const std::shared_ptr<impeller::CommandBuffer>&,
                          const impeller::CommandQueue::CompletionCallback&) {
        return impeller::CommandQueue::SubmitResult{
            .status = absl::OkStatus(),
            .scheduling_receipt = receipt,
        };
      });

  impeller::DeviceBufferDescriptor buffer_descriptor;
  buffer_descriptor.size = 4u;
  auto buffer =
      std::make_shared<impeller::TestImpellerDeviceBuffer>(buffer_descriptor);
  auto gpu_disabled_switch = std::make_shared<fml::SyncSwitch>(false);
  sk_sp<DlImage> image;
  std::string decode_error;
  bool callback_called = false;

  ImageDecoderImpeller::UploadTextureToPrivate(
      [&](const sk_sp<DlImage>& result, const std::string& error) {
        image = result;
        decode_error = error;
        callback_called = true;
      },
      context, buffer,
      {.size = impeller::ISize(1, 1),
       .format = impeller::PixelFormat::kR8G8B8A8UNormInt},
      std::nullopt, gpu_disabled_switch);

  EXPECT_TRUE(callback_called);
  EXPECT_NE(image, nullptr);
  EXPECT_TRUE(decode_error.empty());
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerWideGamutDisplayP3) {
#if defined(OS_FUCHSIA)
  GTEST_SKIP() << "Fuchsia can't load the test fixtures.";
#endif
  SkCodecs::Register(SkPngDecoder::Decoder());
  auto data = flutter::testing::OpenFixtureAsSkData("DisplayP3Logo.png");
  auto image = SkImages::DeferredFromEncodedData(data);
  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  ASSERT_TRUE(image != nullptr);
  ASSERT_EQ(SkISize::Make(100, 100), image->dimensions());

  ImageGeneratorRegistry registry;
  std::shared_ptr<ImageGenerator> generator =
      registry.CreateCompatibleGenerator(data);
  ASSERT_TRUE(generator);

  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(std::move(data),
                                                         std::move(generator));

  ASSERT_FALSE(
      IsPngWithPLTE(descriptor->data()->bytes(), descriptor->data()->size()));

#if IMPELLER_SUPPORTS_RENDERING
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> wide_result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 100, .target_height = 100},
          {100, 100},
          /*supports_wide_gamut=*/true, capabilities, allocator);
  ASSERT_TRUE(wide_result.ok());
  ASSERT_EQ(wide_result->image_info.format,
            impeller::PixelFormat::kR16G16B16A16Float);

  const uint16_t* half_ptr = reinterpret_cast<const uint16_t*>(
      wide_result->device_buffer->OnGetContents());
  bool found_deep_red = false;
  for (int i = 0; i < wide_result->image_info.size.width *
                          wide_result->image_info.size.height;
       ++i) {
    float red = HalfToFloat(*half_ptr++);
    float green = HalfToFloat(*half_ptr++);
    float blue = HalfToFloat(*half_ptr++);
    half_ptr++;  // alpha
    if (fabsf(red - 1.0931f) < 0.01f && fabsf(green - -0.2268f) < 0.01f &&
        fabsf(blue - -0.1501f) < 0.01f) {
      found_deep_red = true;
      break;
    }
  }

  ASSERT_TRUE(found_deep_red);
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> narrow_result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 100, .target_height = 100},
          {100, 100},
          /*supports_wide_gamut=*/false, capabilities, allocator);

  ASSERT_TRUE(narrow_result.ok());
  ASSERT_EQ(narrow_result->image_info.format,
            impeller::PixelFormat::kR8G8B8A8UNormInt);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerWideGamutIndexedPng) {
#if defined(OS_FUCHSIA)
  GTEST_SKIP() << "Fuchsia can't load the test fixtures.";
#endif
  SkCodecs::Register(SkPngDecoder::Decoder());
  auto data = flutter::testing::OpenFixtureAsSkData("WideGamutIndexed.png");
  auto image = SkImages::DeferredFromEncodedData(data);
  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  ASSERT_TRUE(image != nullptr);
  ASSERT_EQ(SkISize::Make(100, 100), image->dimensions());

  ImageGeneratorRegistry registry;
  std::shared_ptr<ImageGenerator> generator =
      registry.CreateCompatibleGenerator(data);
  ASSERT_TRUE(generator);

  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(std::move(data),
                                                         std::move(generator));

  ASSERT_TRUE(
      IsPngWithPLTE(descriptor->data()->bytes(), descriptor->data()->size()));

#if IMPELLER_SUPPORTS_RENDERING
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> wide_result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 100, .target_height = 100},
          {100, 100},
          /*supports_wide_gamut=*/true, capabilities, allocator);
  ASSERT_TRUE(wide_result.ok());
  ASSERT_EQ(wide_result->image_info.format,
            impeller::PixelFormat::kB10G10R10XR);

  const uint32_t* pixel_ptr = reinterpret_cast<const uint32_t*>(
      wide_result->device_buffer->OnGetContents());
  bool found_deep_red = false;
  for (int i = 0; i < wide_result->image_info.size.width *
                          wide_result->image_info.size.height;
       ++i) {
    uint32_t pixel = *pixel_ptr++;
    float blue = DecodeBGR10((pixel >> 0) & 0x3ff);
    float green = DecodeBGR10((pixel >> 10) & 0x3ff);
    float red = DecodeBGR10((pixel >> 20) & 0x3ff);
    if (fabsf(red - 1.0931f) < 0.01f && fabsf(green - -0.2268f) < 0.01f &&
        fabsf(blue - -0.1501f) < 0.01f) {
      found_deep_red = true;
      break;
    }
  }

  ASSERT_TRUE(found_deep_red);
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> narrow_result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 100, .target_height = 100},
          {100, 100},
          /*supports_wide_gamut=*/false, capabilities, allocator);

  ASSERT_TRUE(narrow_result.ok());
  ASSERT_EQ(narrow_result->image_info.format,
            impeller::PixelFormat::kR8G8B8A8UNormInt);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerRGBA32FDecode) {
#if defined(OS_FUCHSIA)
  GTEST_SKIP() << "Fuchsia can't load the test fixtures.";
#endif

#if IMPELLER_SUPPORTS_RENDERING
  // 1. Create a 1x1 pixel with float RGBA values.
  float pixel_data[] = {1.0f, 0.5f, 0.25f, 1.0f};  // R, G, B, A
  sk_sp<SkData> sk_data = SkData::MakeWithCopy(pixel_data, sizeof(pixel_data));
  auto immutable_buffer =
      fml::MakeRefCounted<ImmutableBuffer>(std::move(sk_data));

  // 2. Create an ImageDescriptor using the private constructor.
  ImageDescriptor::ImageInfo image_info = {
      .width = 1,
      .height = 1,
      .format = ImageDescriptor::PixelFormat::kRGBAFloat32,
      .alpha_type = kUnpremul_SkAlphaType,
  };
  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(
      immutable_buffer->data(), image_info, sizeof(pixel_data));

  // Set up Impeller capabilities and allocator.
  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();

  // 3. Call ImageDecoderImpeller::DecompressTexture with this ImageDescriptor.
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(),
          /*options=*/
          {.target_width = 1,
           .target_height = 1,
           .target_format =
               ImageDecoder::TargetPixelFormat::kR32G32B32A32Float},
          /*max_texture_size=*/{1, 1},
          /*supports_wide_gamut=*/true, capabilities, allocator);

  // 4. Assert that wide_result->image_info.format is
  // impeller::PixelFormat::kR32G32B32A32Float.
  ASSERT_TRUE(result.ok());
  ASSERT_EQ(result->image_info.format,
            impeller::PixelFormat::kR32G32B32A32Float);

  // Optionally, verify the pixel data if needed.
  const float* decompressed_pixel_ptr =
      reinterpret_cast<const float*>(result->device_buffer->OnGetContents());
  ASSERT_NE(decompressed_pixel_ptr, nullptr);
  EXPECT_EQ(decompressed_pixel_ptr[0], 1.0f);   // R
  EXPECT_EQ(decompressed_pixel_ptr[1], 0.5f);   // G
  EXPECT_EQ(decompressed_pixel_ptr[2], 0.25f);  // B
  EXPECT_EQ(decompressed_pixel_ptr[3], 1.0f);   // A

#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerR32FDecode) {
#if defined(OS_FUCHSIA)
  GTEST_SKIP() << "Fuchsia can't load the test fixtures.";
#endif

#if !IMPELLER_SUPPORTS_RENDERING
  GTEST_SKIP() << "test only supported on impeller";
#else
  // 1. Create a 1x1 pixel with float RGBA values.
  float pixel_data[] = {1.0f};
  sk_sp<SkData> sk_data = SkData::MakeWithCopy(pixel_data, sizeof(pixel_data));
  auto immutable_buffer =
      fml::MakeRefCounted<ImmutableBuffer>(std::move(sk_data));

  // 2. Create an ImageDescriptor using the private constructor.
  ImageDescriptor::ImageInfo image_info = {
      .width = 1,
      .height = 1,
      .format = ImageDescriptor::PixelFormat::kR32Float,
      .alpha_type = kUnpremul_SkAlphaType,
  };
  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(
      immutable_buffer->data(), image_info, sizeof(pixel_data));

  // Set up Impeller capabilities and allocator.
  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();

  // 3. Call ImageDecoderImpeller::DecompressTexture with this ImageDescriptor.
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(),
          /*options=*/
          {.target_width = 1,
           .target_height = 1,
           .target_format = ImageDecoder::TargetPixelFormat::kR32Float},
          /*max_texture_size=*/{1, 1},
          /*supports_wide_gamut=*/true, capabilities, allocator);

  // 4. Assert that wide_result->image_info.format is
  // impeller::PixelFormat::kR32G32B32A32Float.
  ASSERT_TRUE(result.ok());
  ASSERT_EQ(result->image_info.format, impeller::PixelFormat::kR32Float);

  // Optionally, verify the pixel data if needed.
  const float* decompressed_pixel_ptr =
      reinterpret_cast<const float*>(result->device_buffer->OnGetContents());
  ASSERT_NE(decompressed_pixel_ptr, nullptr);
  EXPECT_EQ(decompressed_pixel_ptr[0], 1.0f);

#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerUnmultipliedAlphaPng) {
#if defined(OS_FUCHSIA)
  GTEST_SKIP() << "Fuchsia can't load the test fixtures.";
#endif
  SkCodecs::Register(SkPngDecoder::Decoder());
  auto data = flutter::testing::OpenFixtureAsSkData("unmultiplied_alpha.png");
  auto image = SkImages::DeferredFromEncodedData(data);
  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  ASSERT_TRUE(image != nullptr);
  ASSERT_EQ(SkISize::Make(11, 11), image->dimensions());

  ImageGeneratorRegistry registry;
  std::shared_ptr<ImageGenerator> generator =
      registry.CreateCompatibleGenerator(data);
  ASSERT_TRUE(generator);

  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(std::move(data),
                                                         std::move(generator));

#if IMPELLER_SUPPORTS_RENDERING
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();
  absl::StatusOr<ImageDecoderImpeller::DecompressResult> result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 11, .target_height = 11}, {11, 11},
          /*supports_wide_gamut=*/true, capabilities, allocator);
  ASSERT_TRUE(result.ok());
  ASSERT_EQ(result->image_info.format,
            impeller::PixelFormat::kR8G8B8A8UNormInt);

  const uint32_t* pixel_ptr =
      reinterpret_cast<const uint32_t*>(result->device_buffer->OnGetContents());
  // Test the upper left pixel is premultiplied and not solid red.
  ASSERT_EQ(*pixel_ptr, (uint32_t)0x1000001);
  // Test a pixel in the green box is still green.
  ASSERT_EQ(*(pixel_ptr + 11 * 4 + 4), (uint32_t)0xFF00FF00);

#endif  // IMPELLER_SUPPORTS_RENDERING
}

#if IMPELLER_SUPPORTS_RENDERING
void ExpectDecodedFormat(sk_sp<SkColorSpace> color_space,
                         bool supports_wide_gamut,
                         impeller::PixelFormat expected_format) {
  uint8_t pixel_data[] = {255, 255, 255, 255};
  sk_sp<SkData> sk_data = SkData::MakeWithCopy(pixel_data, sizeof(pixel_data));
  auto immutable_buffer =
      fml::MakeRefCounted<ImmutableBuffer>(std::move(sk_data));

  ImageDescriptor::ImageInfo image_info = {
      .width = 1,
      .height = 1,
      .format = ImageDescriptor::PixelFormat::kRGBA8888,
      .alpha_type = kOpaque_SkAlphaType,
      .color_space = std::move(color_space),
  };
  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(
      immutable_buffer->data(), image_info, sizeof(pixel_data));

  std::shared_ptr<impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  std::shared_ptr<impeller::Allocator> allocator =
      std::make_shared<impeller::TestImpellerAllocator>();

  absl::StatusOr<ImageDecoderImpeller::DecompressResult> result =
      ImageDecoderImpeller::DecompressTexture(
          descriptor.get(), {.target_width = 1, .target_height = 1}, {1, 1},
          supports_wide_gamut, capabilities, allocator);

  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->image_info.format, expected_format);
}
#endif  // IMPELLER_SUPPORTS_RENDERING

TEST(ImageDecoderNoGLTest, ImpellerHdrPqImageDecodesToF16) {
#if IMPELLER_SUPPORTS_RENDERING
  ExpectDecodedFormat(
      SkColorSpace::MakeRGB(SkNamedTransferFn::kPQ, SkNamedGamut::kRec2020),
      /*supports_wide_gamut=*/true, impeller::PixelFormat::kR16G16B16A16Float);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerHdrHlgImageDecodesToF16) {
#if IMPELLER_SUPPORTS_RENDERING
  ExpectDecodedFormat(
      SkColorSpace::MakeRGB(SkNamedTransferFn::kHLG, SkNamedGamut::kRec2020),
      /*supports_wide_gamut=*/true, impeller::PixelFormat::kR16G16B16A16Float);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerOpaqueSdrWideGamutDecodesToB10XR) {
#if IMPELLER_SUPPORTS_RENDERING
  ExpectDecodedFormat(
      SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB, SkNamedGamut::kDisplayP3),
      /*supports_wide_gamut=*/true, impeller::PixelFormat::kB10G10R10XR);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest, ImpellerHdrImageWithoutWideGamutDecodesToF16) {
#if IMPELLER_SUPPORTS_RENDERING
  ExpectDecodedFormat(
      SkColorSpace::MakeRGB(SkNamedTransferFn::kPQ, SkNamedGamut::kSRGB),
      /*supports_wide_gamut=*/true, impeller::PixelFormat::kR16G16B16A16Float);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest,
     ImpellerHdrImageWithoutWideGamutSupportDecodesToRGBA8888) {
#if IMPELLER_SUPPORTS_RENDERING
  ExpectDecodedFormat(
      SkColorSpace::MakeRGB(SkNamedTransferFn::kPQ, SkNamedGamut::kRec2020),
      /*supports_wide_gamut=*/false, impeller::PixelFormat::kR8G8B8A8UNormInt);
#endif  // IMPELLER_SUPPORTS_RENDERING
}

TEST(ImageDecoderNoGLTest,
     ImpellerGpuResizeOnlyGeneratesMipmapsForResizedTexture) {
#if !IMPELLER_SUPPORTS_RENDERING
  GTEST_SKIP() << "Test only supported with Impeller rendering.";
#else
  using ::impeller::testing::MockBlitPass;
  using ::impeller::testing::MockCommandBuffer;
  using ::impeller::testing::MockCommandQueue;
  using ::impeller::testing::MockImpellerContext;
  using ::testing::_;
  using ::testing::Return;

  auto context = std::make_shared<MockImpellerContext>();
  auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
  auto command_buffer = std::make_shared<MockCommandBuffer>(context);
  auto blit_pass = std::make_shared<MockBlitPass>();
  auto command_queue = std::make_shared<MockCommandQueue>();

  EXPECT_CALL(*context, GetBackendType)
      .WillRepeatedly(Return(impeller::Context::BackendType::kVulkan));
  EXPECT_CALL(*context, GetResourceAllocator).WillRepeatedly(Return(allocator));
  EXPECT_CALL(*context, CreateCommandBuffer).WillOnce(Return(command_buffer));
  EXPECT_CALL(*context, GetCommandQueue).WillOnce(Return(command_queue));
  EXPECT_CALL(*command_buffer, SetLabel(_));
  EXPECT_CALL(*command_buffer, OnCreateBlitPass).WillOnce(Return(blit_pass));
  EXPECT_CALL(*command_buffer, OnWaitUntilCompleted);
  EXPECT_CALL(*blit_pass, IsValid).WillOnce(Return(true));
  EXPECT_CALL(*blit_pass, OnSetLabel(_)).Times(2);
  EXPECT_CALL(*blit_pass, OnCopyBufferToTextureCommand(_, _, _, _, _, _, _))
      .WillOnce(Return(true));
  EXPECT_CALL(*blit_pass, ResizeTexture(_, _)).WillOnce(Return(true));
  // Only the resized texture gets mipmaps.
  EXPECT_CALL(*blit_pass, OnGenerateMipmapCommand(_, _)).WillOnce(Return(true));
  EXPECT_CALL(*blit_pass, EncodeCommands).WillOnce(Return(true));
  EXPECT_CALL(*command_queue, SubmitWithReceipt(_, _))
      .WillOnce([](const std::shared_ptr<impeller::CommandBuffer>&,
                   const impeller::CommandQueue::CompletionCallback&) {
        return impeller::CommandQueue::SubmitResult{
            .status = absl::OkStatus(),
        };
      });

  impeller::DeviceBufferDescriptor buffer_descriptor;
  buffer_descriptor.size = 256u * 256u * 4u;
  auto buffer =
      std::make_shared<impeller::TestImpellerDeviceBuffer>(buffer_descriptor);
  auto gpu_disabled_switch = std::make_shared<fml::SyncSwitch>(false);
  sk_sp<DlImage> image;
  std::string decode_error;

  ImageDecoderImpeller::UploadTextureToPrivate(
      [&](const sk_sp<DlImage>& result, const std::string& error) {
        image = result;
        decode_error = error;
      },
      context, buffer,
      {.size = impeller::ISize(256, 256),
       .format = impeller::PixelFormat::kR8G8B8A8UNormInt},
      SkImageInfo::Make(30, 30, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
      gpu_disabled_switch);

  EXPECT_NE(image, nullptr);
  EXPECT_TRUE(decode_error.empty());
  // The full size texture is only read by the resize blit, so it has no
  // mipmaps.
  ASSERT_EQ(allocator->created_textures().size(), 2u);
  EXPECT_EQ(allocator->created_textures().front()->GetSize(),
            impeller::ISize(256, 256));
  EXPECT_EQ(
      allocator->created_textures().front()->GetTextureDescriptor().mip_count,
      1u);
  EXPECT_EQ(allocator->last_created_texture()->GetTextureDescriptor().mip_count,
            impeller::ISize(30, 30).MipCount());
#endif  // IMPELLER_SUPPORTS_RENDERING
}

#if IMPELLER_SUPPORTS_RENDERING
namespace {

using Rgba8 = std::array<uint8_t, 4>;

class FakeImageGenerator final : public ImageGenerator {
 public:
  FakeImageGenerator(int width,
                     int height,
                     SkAlphaType alpha_type,
                     std::array<Rgba8, 4> quadrants,
                     std::optional<SkISize> scaled_size = std::nullopt,
                     bool succeed = true)
      : info_(SkImageInfo::Make(width,
                                height,
                                kRGBA_8888_SkColorType,
                                alpha_type,
                                SkColorSpace::MakeSRGB())),
        quadrants_(quadrants),
        scaled_size_(scaled_size.value_or(SkISize::Make(width, height))),
        succeed_(succeed) {}

  const SkImageInfo& GetInfo() override { return info_; }
  unsigned int GetFrameCount() const override { return 1u; }
  unsigned int GetPlayCount() const override { return 1u; }
  const FrameInfo GetFrameInfo(unsigned int frame_index) override {
    return {.required_frame = std::nullopt,
            .duration = 0,
            .disposal_method = SkCodecAnimation::DisposalMethod::kKeep};
  }
  SkISize GetScaledDimensions(float desired_scale) override {
    return scaled_size_;
  }
  bool GetPixels(const SkImageInfo& info,
                 void* pixels,
                 size_t row_bytes,
                 unsigned int frame_index,
                 std::optional<unsigned int> prior_frame) override {
    last_pixels_dst_ = pixels;
    if (!succeed_ || info.alphaType() != info_.alphaType() ||
        info.colorType() != kRGBA_8888_SkColorType) {
      return false;
    }
    auto* dst = static_cast<uint8_t*>(pixels);
    const int half_w = std::max(1, info.width() / 2);
    const int half_h = std::max(1, info.height() / 2);
    for (int y = 0; y < info.height(); ++y) {
      uint8_t* row = dst + y * row_bytes;
      for (int x = 0; x < info.width(); ++x) {
        const size_t q = (y >= half_h ? 2u : 0u) + (x >= half_w ? 1u : 0u);
        memcpy(row + x * 4, quadrants_[q].data(), 4);
      }
    }
    return true;
  }

  const void* last_pixels_dst() const { return last_pixels_dst_; }

 private:
  SkImageInfo info_;
  std::array<Rgba8, 4> quadrants_;
  SkISize scaled_size_;
  bool succeed_;
  const void* last_pixels_dst_ = nullptr;
};

void ExpectQuadrantRgba8(const uint8_t* pixels,
                         int width,
                         int height,
                         const std::array<Rgba8, 4>& expected,
                         int tolerance = 0) {
  const int half_w = std::max(1, width / 2);
  const int half_h = std::max(1, height / 2);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t q = (y >= half_h ? 2u : 0u) + (x >= half_w ? 1u : 0u);
      const uint8_t* px = pixels + (y * width + x) * 4;
      for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(px[c], expected[q][c], tolerance)
            << "at (" << x << "," << y << ") channel " << c;
      }
    }
  }
}

}  // namespace

TEST(ImageDecoderNoGLTest, ImpellerRawUnpremulRGBA32FPremultipliesInOneBuffer) {
  // Choose R=0.12, A=0.87 so 1-pass F32->F16 premul differs from 2-pass
  // F32->F16(unpremul)->F16(premul) double rounding.
  const float pixel_data[] = {0.12f, 0.5f, 0.25f, 0.87f};
  sk_sp<SkData> sk_data = SkData::MakeWithCopy(pixel_data, sizeof(pixel_data));
  ImageDescriptor::ImageInfo image_info = {
      .width = 1,
      .height = 1,
      .format = ImageDescriptor::PixelFormat::kRGBAFloat32,
      .alpha_type = kUnpremul_SkAlphaType,
      .color_space = SkColorSpace::MakeSRGB(),
  };
  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(sk_data, image_info,
                                                         sizeof(pixel_data));
  std::shared_ptr<const impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();

  // Default target format converts F32 unpremul -> F16 premul in one pass.
  {
    SkBitmap src_bmp;
    ASSERT_TRUE(src_bmp.tryAllocPixels(
        SkImageInfo::Make(1, 1, kRGBA_F32_SkColorType, kUnpremul_SkAlphaType,
                          SkColorSpace::MakeSRGB())));
    memcpy(src_bmp.getPixels(), pixel_data, sizeof(pixel_data));
    SkBitmap expected_one_pass;
    ASSERT_TRUE(expected_one_pass.tryAllocPixels(
        SkImageInfo::Make(1, 1, kRGBA_F16_SkColorType, kPremul_SkAlphaType,
                          SkColorSpace::MakeSRGB())));
    ASSERT_TRUE(src_bmp.readPixels(expected_one_pass.pixmap()));
    SkBitmap two_pass_mid;
    ASSERT_TRUE(two_pass_mid.tryAllocPixels(
        SkImageInfo::Make(1, 1, kRGBA_F16_SkColorType, kUnpremul_SkAlphaType,
                          SkColorSpace::MakeSRGB())));
    ASSERT_TRUE(src_bmp.readPixels(two_pass_mid.pixmap()));
    SkBitmap two_pass_out;
    ASSERT_TRUE(two_pass_out.tryAllocPixels(expected_one_pass.info()));
    ASSERT_TRUE(two_pass_mid.readPixels(two_pass_out.pixmap()));
    const auto* exp_bits =
        static_cast<const uint16_t*>(expected_one_pass.getPixels());
    const auto* two_bits =
        static_cast<const uint16_t*>(two_pass_out.getPixels());
    ASSERT_NE(exp_bits[0], two_bits[0]);

    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 1, .target_height = 1}, {16, 16},
        /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(result->image_info.format,
              impeller::PixelFormat::kR16G16B16A16Float);
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 8u);
    const auto* rgba = reinterpret_cast<const uint16_t*>(
        result->device_buffer->OnGetContents());
    for (int c = 0; c < 4; ++c) {
      EXPECT_EQ(rgba[c], exp_bits[c]) << "channel " << c;
    }
  }

  // Explicit F32 target format premultiplies in one pass.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(),
        {.target_width = 1,
         .target_height = 1,
         .target_format = ImageDecoder::TargetPixelFormat::kR32G32B32A32Float},
        {16, 16}, /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(result->image_info.format,
              impeller::PixelFormat::kR32G32B32A32Float);
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 16u);
    const auto* rgba =
        reinterpret_cast<const float*>(result->device_buffer->OnGetContents());
    EXPECT_NEAR(rgba[0], 0.12f * 0.87f, 1e-5f);
    EXPECT_NEAR(rgba[1], 0.5f * 0.87f, 1e-5f);
    EXPECT_NEAR(rgba[2], 0.25f * 0.87f, 1e-5f);
    EXPECT_NEAR(rgba[3], 0.87f, 1e-5f);
  }

  // Valid padded row_bytes (1x2, stride 32, 48 bytes total).
  {
    std::vector<uint8_t> padded(48, 0xCC);
    const float row0[] = {1.0f, 0.5f, 0.25f, 0.5f};
    const float row1[] = {0.5f, 1.0f, 0.0f, 0.5f};
    memcpy(padded.data(), row0, sizeof(row0));
    memcpy(padded.data() + 32, row1, sizeof(row1));
    ImageDescriptor::ImageInfo padded_info = {
        .width = 1,
        .height = 2,
        .format = ImageDescriptor::PixelFormat::kRGBAFloat32,
        .alpha_type = kUnpremul_SkAlphaType,
        .color_space = SkColorSpace::MakeSRGB(),
    };
    auto padded_desc = fml::MakeRefCounted<ImageDescriptor>(
        SkData::MakeWithCopy(padded.data(), padded.size()), padded_info, 32u);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        padded_desc.get(),
        {.target_width = 1,
         .target_height = 2,
         .target_format = ImageDecoder::TargetPixelFormat::kR32G32B32A32Float},
        {16, 16}, /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(result->image_info.format,
              impeller::PixelFormat::kR32G32B32A32Float);
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 32u);
    const auto* rgba =
        reinterpret_cast<const float*>(result->device_buffer->OnGetContents());
    EXPECT_NEAR(rgba[0], 0.5f, 1e-5f);
    EXPECT_NEAR(rgba[1], 0.25f, 1e-5f);
    EXPECT_NEAR(rgba[2], 0.125f, 1e-5f);
    EXPECT_NEAR(rgba[3], 0.5f, 1e-5f);
    EXPECT_NEAR(rgba[4], 0.25f, 1e-5f);
    EXPECT_NEAR(rgba[5], 0.5f, 1e-5f);
    EXPECT_NEAR(rgba[6], 0.0f, 1e-5f);
    EXPECT_NEAR(rgba[7], 0.5f, 1e-5f);
  }

  // Raw unpremul F32 + CPU resize (4x4 -> 2x2): exercises both 1-pass fold and
  // heap intermediate before writing the single resized DeviceBuffer.
  {
    const std::array<std::array<float, 4>, 4> quads = {{
        {1.0f, 0.0f, 0.0f, 0.5f},
        {0.0f, 1.0f, 0.0f, 0.5f},
        {0.0f, 0.0f, 1.0f, 0.5f},
        {1.0f, 0.5f, 0.25f, 0.5f},
    }};
    std::vector<float> src(4 * 4 * 4);
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        const size_t q = (y >= 2 ? 2u : 0u) + (x >= 2 ? 1u : 0u);
        memcpy(src.data() + (y * 4 + x) * 4, quads[q].data(),
               sizeof(float) * 4);
      }
    }
    ImageDescriptor::ImageInfo resize_src_info = {
        .width = 4,
        .height = 4,
        .format = ImageDescriptor::PixelFormat::kRGBAFloat32,
        .alpha_type = kUnpremul_SkAlphaType,
        .color_space = SkColorSpace::MakeSRGB(),
    };
    auto resize_desc = fml::MakeRefCounted<ImageDescriptor>(
        SkData::MakeWithCopy(src.data(), src.size() * sizeof(float)),
        resize_src_info, 4u * 16u);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        resize_desc.get(), {.target_width = 2, .target_height = 2}, {2, 2},
        /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(result->image_info.format,
              impeller::PixelFormat::kR16G16B16A16Float);
    EXPECT_EQ(result->image_info.size, impeller::ISize(2, 2));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 2u * 2u * 8u);
    const auto* rgba = reinterpret_cast<const uint16_t*>(
        result->device_buffer->OnGetContents());
    for (size_t q = 0; q < 4; ++q) {
      EXPECT_NEAR(HalfToFloat(rgba[q * 4 + 0]), quads[q][0] * 0.5f, 0.01f);
      EXPECT_NEAR(HalfToFloat(rgba[q * 4 + 1]), quads[q][1] * 0.5f, 0.01f);
      EXPECT_NEAR(HalfToFloat(rgba[q * 4 + 2]), quads[q][2] * 0.5f, 0.01f);
      EXPECT_NEAR(HalfToFloat(rgba[q * 4 + 3]), 0.5f, 0.01f);
    }
  }
}

TEST(ImageDecoderNoGLTest,
     ImpellerRawUnpremulRGBA8888DisplayP3ClampsBeforePremul) {
  const uint8_t pixels[] = {255, 0, 0, 128, 255, 80, 180, 241};
  ImageDescriptor::ImageInfo image_info = {
      .width = 2,
      .height = 1,
      .format = ImageDescriptor::PixelFormat::kRGBA8888,
      .alpha_type = kUnpremul_SkAlphaType,
      .color_space = SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB,
                                           SkNamedGamut::kDisplayP3),
  };
  auto descriptor = fml::MakeRefCounted<ImageDescriptor>(
      SkData::MakeWithCopy(pixels, sizeof(pixels)), image_info, 2u * 4u);
  std::shared_ptr<const impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
  auto result = ImageDecoderImpeller::DecompressTexture(
      descriptor.get(), {.target_width = 2, .target_height = 1}, {16, 16},
      /*supports_wide_gamut=*/false, capabilities, allocator);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->image_info.format,
            impeller::PixelFormat::kR8G8B8A8UNormInt);
  ASSERT_EQ(allocator->created_buffers().size(), 1u);
  EXPECT_EQ(allocator->created_buffers()[0].size, 2u * 4u);
  const uint8_t* out = result->device_buffer->OnGetContents();
  for (int i = 0; i < 2; ++i) {
    const uint8_t* px = out + i * 4;
    EXPECT_LE(px[0], px[3]) << "pixel " << i;
    EXPECT_LE(px[1], px[3]) << "pixel " << i;
    EXPECT_LE(px[2], px[3]) << "pixel " << i;
  }
}

TEST(ImageDecoderNoGLTest,
     ImpellerCompressedUnpremulAndCpuResizeAllocateSingleDeviceBuffer) {
  const std::array<Rgba8, 4> unpremul_quads = {{
      {255, 0, 0, 128},
      {0, 255, 0, 128},
      {0, 0, 255, 128},
      {255, 255, 0, 128},
  }};
  const std::array<Rgba8, 4> premul_quads = {{
      {128, 0, 0, 128},
      {0, 128, 0, 128},
      {0, 0, 128, 128},
      {128, 128, 0, 128},
  }};
  auto generator = std::make_shared<FakeImageGenerator>(
      4, 4, kUnpremul_SkAlphaType, unpremul_quads);
  auto descriptor =
      fml::MakeRefCounted<ImageDescriptor>(SkData::MakeEmpty(), generator);
  std::shared_ptr<const impeller::Capabilities> capabilities =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();

  // Compressed unpremul without resize: decode stays in heap RAM; only the
  // premultiplied output allocates a DeviceBuffer.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 4, .target_height = 4}, {16, 16},
        /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 4u * 4u * 4u);
    EXPECT_NE(generator->last_pixels_dst(),
              result->device_buffer->OnGetContents());
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 4, 4,
                        premul_quads, /*tolerance=*/1);
  }

  // Compressed unpremul + CPU resize: both decode and premul intermediates stay
  // in heap RAM; only the resized output allocates a DeviceBuffer.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 2, .target_height = 2}, {2, 2},
        /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->image_info.size, impeller::ISize(2, 2));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 2u * 2u * 4u);
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 2, 2,
                        premul_quads, /*tolerance=*/1);
  }

  // Compressed unpremul + GPU resize: resize_info reflects post-premul info.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 2, .target_height = 2}, {16, 16},
        /*supports_wide_gamut=*/false, capabilities, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 4u * 4u * 4u);
    ASSERT_TRUE(result->resize_info.has_value());
    EXPECT_EQ(result->resize_info->dimensions(), SkISize::Make(2, 2));
    EXPECT_EQ(result->resize_info->alphaType(), kPremul_SkAlphaType);
  }
}

TEST(ImageDecoderNoGLTest, ImpellerCpuResizeAllocatesOnlyFinalDeviceBuffer) {
  const std::array<Rgba8, 4> opaque_quads = {{
      {200, 40, 20, 255},
      {40, 200, 60, 255},
      {20, 60, 200, 255},
      {180, 180, 40, 255},
  }};
  std::vector<uint8_t> pixels(4 * 4 * 4);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      const size_t q = (y >= 2 ? 2u : 0u) + (x >= 2 ? 1u : 0u);
      memcpy(pixels.data() + (y * 4 + x) * 4, opaque_quads[q].data(), 4);
    }
  }
  sk_sp<SkData> sk_data = SkData::MakeWithCopy(pixels.data(), pixels.size());
  ImageDescriptor::ImageInfo image_info = {
      .width = 4,
      .height = 4,
      .format = ImageDescriptor::PixelFormat::kRGBA8888,
      .alpha_type = kOpaque_SkAlphaType,
      .color_space = SkColorSpace::MakeSRGB(),
  };
  auto descriptor =
      fml::MakeRefCounted<ImageDescriptor>(sk_data, image_info, 4 * 4);
  std::shared_ptr<const impeller::Capabilities> caps_blit =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  std::shared_ptr<const impeller::Capabilities> caps_no_blit =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(false)
          .Build();

  // Source exceeds max_texture_size: only the final resized buffer is created.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 2, .target_height = 2}, {2, 2},
        /*supports_wide_gamut=*/false, caps_blit, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->image_info.size, impeller::ISize(2, 2));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 2u * 2u * 4u);
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 2, 2,
                        opaque_quads);
  }

  // No texture blit support, downscale needed: only resized buffer is created.
  {
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        descriptor.get(), {.target_width = 2, .target_height = 2}, {16, 16},
        /*supports_wide_gamut=*/false, caps_no_blit, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->image_info.size, impeller::ISize(2, 2));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 2u * 2u * 4u);
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 2, 2,
                        opaque_quads);
  }

  // No texture blit support, target matches decode size: decodes directly into
  // the returned DeviceBuffer without a ResizeOnCpu copy.
  {
    auto gen = std::make_shared<FakeImageGenerator>(4, 4, kOpaque_SkAlphaType,
                                                    opaque_quads);
    auto gen_desc =
        fml::MakeRefCounted<ImageDescriptor>(SkData::MakeEmpty(), gen);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        gen_desc.get(), {.target_width = 4, .target_height = 4}, {16, 16},
        /*supports_wide_gamut=*/false, caps_no_blit, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->image_info.size, impeller::ISize(4, 4));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 4u * 4u * 4u);
    EXPECT_EQ(gen->last_pixels_dst(), result->device_buffer->OnGetContents());
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 4, 4,
                        opaque_quads);
  }

  // Subsampled codec where source exceeds max_texture_size but decode_size
  // already equals target_size: decodes directly into the DeviceBuffer.
  {
    auto gen = std::make_shared<FakeImageGenerator>(
        8, 8, kOpaque_SkAlphaType, opaque_quads, SkISize::Make(4, 4));
    auto gen_desc =
        fml::MakeRefCounted<ImageDescriptor>(SkData::MakeEmpty(), gen);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        gen_desc.get(), {.target_width = 4, .target_height = 4}, {4, 4},
        /*supports_wide_gamut=*/false, caps_blit, allocator);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->image_info.size, impeller::ISize(4, 4));
    EXPECT_FALSE(result->resize_info.has_value());
    ASSERT_EQ(allocator->created_buffers().size(), 1u);
    EXPECT_EQ(allocator->created_buffers()[0].size, 4u * 4u * 4u);
    EXPECT_EQ(gen->last_pixels_dst(), result->device_buffer->OnGetContents());
    ExpectQuadrantRgba8(result->device_buffer->OnGetContents(), 4, 4,
                        opaque_quads);
  }
}

TEST(ImageDecoderNoGLTest, ImpellerDecodeErrorAndAllocationFailurePaths) {
  const std::array<Rgba8, 4> quads = {{
      {255, 0, 0, 128},
      {0, 255, 0, 128},
      {0, 0, 255, 128},
      {255, 255, 0, 128},
  }};
  std::shared_ptr<const impeller::Capabilities> caps_blit =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(true)
          .Build();
  std::shared_ptr<const impeller::Capabilities> caps_no_blit =
      impeller::CapabilitiesBuilder()
          .SetSupportsTextureToTextureBlits(false)
          .Build();

  // Short raw source (1x2, stride 32, only 16 bytes) fails without allocating.
  {
    const float short_data[] = {1.0f, 0.5f, 0.25f, 0.5f};
    ImageDescriptor::ImageInfo info = {
        .width = 1,
        .height = 2,
        .format = ImageDescriptor::PixelFormat::kRGBAFloat32,
        .alpha_type = kUnpremul_SkAlphaType,
        .color_space = SkColorSpace::MakeSRGB(),
    };
    auto desc = fml::MakeRefCounted<ImageDescriptor>(
        SkData::MakeWithCopy(short_data, sizeof(short_data)), info, 32u);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        desc.get(), {.target_width = 1, .target_height = 2}, {16, 16},
        /*supports_wide_gamut=*/false, caps_no_blit, allocator);
    EXPECT_FALSE(result.ok());
    EXPECT_TRUE(allocator->created_buffers().empty());
  }

  // Compressed decode failure on heap-intermediate paths wastes 0 buffers.
  for (bool resize : {false, true}) {
    auto gen = std::make_shared<FakeImageGenerator>(
        4, 4, resize ? kOpaque_SkAlphaType : kUnpremul_SkAlphaType, quads,
        std::nullopt, /*succeed=*/false);
    auto desc = fml::MakeRefCounted<ImageDescriptor>(SkData::MakeEmpty(), gen);
    auto allocator = std::make_shared<impeller::TestImpellerAllocator>();
    auto result = ImageDecoderImpeller::DecompressTexture(
        desc.get(),
        {.target_width = resize ? 2u : 4u, .target_height = resize ? 2u : 4u},
        resize ? impeller::ISize{2, 2} : impeller::ISize{16, 16},
        /*supports_wide_gamut=*/false, caps_blit, allocator);
    EXPECT_FALSE(result.ok());
    EXPECT_TRUE(allocator->created_buffers().empty());
  }

  // DeviceBuffer allocation failures propagate cleanly across all final paths.
  auto failing_allocator = std::make_shared<impeller::TestImpellerAllocator>();
  failing_allocator->set_fail_create_buffer(true);
  {
    std::vector<uint8_t> raw(4 * 4 * 4, 255);
    ImageDescriptor::ImageInfo raw_info = {
        .width = 4,
        .height = 4,
        .format = ImageDescriptor::PixelFormat::kRGBA8888,
        .alpha_type = kOpaque_SkAlphaType,
        .color_space = SkColorSpace::MakeSRGB(),
    };
    auto raw_desc = fml::MakeRefCounted<ImageDescriptor>(
        SkData::MakeWithCopy(raw.data(), raw.size()), raw_info, 4u * 4u);
    EXPECT_FALSE(ImageDecoderImpeller::DecompressTexture(
                     raw_desc.get(), {.target_width = 4, .target_height = 4},
                     {16, 16}, /*supports_wide_gamut=*/false, caps_blit,
                     failing_allocator)
                     .ok());
    EXPECT_FALSE(ImageDecoderImpeller::DecompressTexture(
                     raw_desc.get(), {.target_width = 2, .target_height = 2},
                     {2, 2}, /*supports_wide_gamut=*/false, caps_blit,
                     failing_allocator)
                     .ok());
  }
  {
    auto gen = std::make_shared<FakeImageGenerator>(4, 4, kUnpremul_SkAlphaType,
                                                    quads);
    auto desc = fml::MakeRefCounted<ImageDescriptor>(SkData::MakeEmpty(), gen);
    EXPECT_FALSE(ImageDecoderImpeller::DecompressTexture(
                     desc.get(), {.target_width = 4, .target_height = 4},
                     {16, 16}, /*supports_wide_gamut=*/false, caps_blit,
                     failing_allocator)
                     .ok());
  }
}
#endif  // IMPELLER_SUPPORTS_RENDERING

}  // namespace testing
}  // namespace flutter
