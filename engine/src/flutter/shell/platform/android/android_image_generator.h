// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_IMAGE_GENERATOR_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_IMAGE_GENERATOR_H_

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include "flutter/fml/memory/ref_ptr.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/task_runner.h"
#include "flutter/lib/ui/painting/image_generator.h"

struct AImageDecoder;
struct AImageDecoderHeaderInfo;

namespace flutter {

namespace testing {
FML_TEST_CLASS(AndroidImageGenerator, HeaderDecodeDimensionMismatch);
FML_TEST_CLASS(AndroidImageGenerator, IsHeifDataDetection);
FML_TEST_CLASS(AndroidImageGenerator, NdkLazyHeaderAndDirectDecode);
FML_TEST_CLASS(AndroidImageGenerator, NdkInvalidInputReturnsNull);
FML_TEST_CLASS(AndroidImageGenerator, NdkScaledDimensionsAndReuse);
FML_TEST_CLASS(AndroidImageGenerator, NdkRepeatedGetPixelsRecreatesDecoder);
FML_TEST_CLASS(AndroidImageGenerator, NdkGetPixelsValidation);
FML_TEST_CLASS(AndroidImageGenerator, NdkPre36HeifExifFlip);
FML_TEST_CLASS(AndroidImageGenerator, NdkApi36HeifFallback);
FML_TEST_CLASS(AndroidImageGenerator, NativeHeaderCallbackIgnoresZeroAddress);
FML_TEST_CLASS(AndroidImageGenerator, NdkStagingAndColorSpace);
FML_TEST_CLASS(AndroidImageGenerator, NdkAnimatedAndSequenceRouting);
FML_TEST_CLASS(AndroidImageGenerator, DirectByteBufferSizeLimit);
FML_TEST_CLASS(AndroidImageGenerator, LegacyZeroDimensionsAndStrideCopy);
}  // namespace testing

class AndroidImageGenerator : public ImageGenerator {
 public:
  /// Dynamically resolved API 30+ NDK `AImageDecoder` entry points from
  /// `libjnigraphics.so`. Exposed so unit tests can inject fakes.
  struct NdkDecoderApi {
    int (*create_from_buffer)(const void* buffer,
                              size_t length,
                              AImageDecoder** out_decoder) = nullptr;
    void (*delete_decoder)(AImageDecoder* decoder) = nullptr;
    const AImageDecoderHeaderInfo* (*get_header_info)(
        const AImageDecoder* decoder) = nullptr;
    int32_t (*header_get_width)(const AImageDecoderHeaderInfo* info) = nullptr;
    int32_t (*header_get_height)(const AImageDecoderHeaderInfo* info) = nullptr;
    int (*header_get_alpha_flags)(const AImageDecoderHeaderInfo* info) =
        nullptr;
    int32_t (*header_get_data_space)(const AImageDecoderHeaderInfo* info) =
        nullptr;
    int (*set_android_bitmap_format)(AImageDecoder* decoder,
                                     int32_t format) = nullptr;
    int (*set_data_space)(AImageDecoder* decoder, int32_t dataspace) = nullptr;
    int (*set_target_size)(AImageDecoder* decoder,
                           int32_t width,
                           int32_t height) = nullptr;
    int (*compute_sampled_size)(const AImageDecoder* decoder,
                                int sample_size,
                                int32_t* width,
                                int32_t* height) = nullptr;
    size_t (*get_minimum_stride)(AImageDecoder* decoder) = nullptr;
    int (*decode_image)(AImageDecoder* decoder,
                        void* pixels,
                        size_t stride,
                        size_t size) = nullptr;
    // Optional API 31+ entry point; resolved separately and not required by
    // IsValid().
    bool (*is_animated)(AImageDecoder* decoder) = nullptr;

    bool IsValid() const;
  };

  struct DecodedBitmap {
    sk_sp<SkData> data;
    int width = 0;
    int height = 0;
    size_t stride = 0;
  };

  using ExifOrientationFn = std::function<int(const sk_sp<SkData>&)>;
  using JniDecodeFallbackFn =
      std::function<DecodedBitmap(const sk_sp<SkData>&)>;
  using StagingAllocFn = std::function<std::unique_ptr<uint8_t[]>(size_t)>;

 private:
  explicit AndroidImageGenerator(sk_sp<SkData> buffer,
                                 bool abort_on_jni_exception = true);
  AndroidImageGenerator(sk_sp<SkData> buffer,
                        const SkImageInfo& image_info,
                        AImageDecoder* decoder,
                        const NdkDecoderApi& ndk_api,
                        int api_level,
                        bool is_heif,
                        bool needs_color_xform,
                        ExifOrientationFn exif_orientation_fn,
                        JniDecodeFallbackFn jni_fallback_fn,
                        StagingAllocFn staging_alloc_fn);

 public:
  ~AndroidImageGenerator() override;

  // |ImageGenerator|
  const SkImageInfo& GetInfo() override;

  // |ImageGenerator|
  unsigned int GetFrameCount() const override;

  // |ImageGenerator|
  unsigned int GetPlayCount() const override;

  // |ImageGenerator|
  const ImageGenerator::FrameInfo GetFrameInfo(
      unsigned int frame_index) override;

  // |ImageGenerator|
  SkISize GetScaledDimensions(float desired_scale) override;

  // |ImageGenerator|
  bool GetPixels(const SkImageInfo& info,
                 void* pixels,
                 size_t row_bytes,
                 unsigned int frame_index,
                 std::optional<unsigned int> prior_frame) override;

  void DecodeImage();

  static bool Register(JNIEnv* env);

  static std::shared_ptr<ImageGenerator> MakeFromData(
      sk_sp<SkData> data,
      const fml::RefPtr<fml::TaskRunner>& task_runner);

  static void NativeImageHeaderCallback(JNIEnv* env,
                                        jclass jcaller,
                                        jlong generator_pointer,
                                        int width,
                                        int height);

  /// Returns true if the ISO BMFF `ftyp` header identifies a HEIF image
  /// (excluding AVIF containers that also list `mif1`/`msf1` compatibility).
  static bool IsHeifData(const uint8_t* bytes, size_t size);

 private:
  FML_FRIEND_TEST(testing::AndroidImageGenerator,
                  HeaderDecodeDimensionMismatch);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkLazyHeaderAndDirectDecode);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkInvalidInputReturnsNull);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkScaledDimensionsAndReuse);
  FML_FRIEND_TEST(testing::AndroidImageGenerator,
                  NdkRepeatedGetPixelsRecreatesDecoder);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkGetPixelsValidation);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkPre36HeifExifFlip);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkApi36HeifFallback);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, NdkStagingAndColorSpace);
  FML_FRIEND_TEST(testing::AndroidImageGenerator,
                  NdkAnimatedAndSequenceRouting);
  FML_FRIEND_TEST(testing::AndroidImageGenerator, DirectByteBufferSizeLimit);
  FML_FRIEND_TEST(testing::AndroidImageGenerator,
                  LegacyZeroDimensionsAndStrideCopy);

  // Must outlive `decoder_`, since `AImageDecoder_createFromBuffer` borrows
  // `data_` without copying it.
  sk_sp<SkData> data_;
  sk_sp<SkData> software_decoded_data_;
  int software_decoded_width_ = 0;
  int software_decoded_height_ = 0;
  size_t software_decoded_stride_ = 0u;
  bool abort_on_jni_exception_ = true;

  SkImageInfo image_info_;

  // NDK AImageDecoder state (API 30+).
  bool use_ndk_decoder_ = false;
  int api_level_ = 0;
  bool is_heif_ = false;
  bool needs_color_xform_ = false;
  NdkDecoderApi ndk_api_;
  ExifOrientationFn exif_orientation_fn_;
  JniDecodeFallbackFn jni_fallback_fn_;
  StagingAllocFn staging_alloc_fn_;
  std::mutex decoder_mutex_;
  AImageDecoder* decoder_ = nullptr;

  /// Blocks until the header of the image has been decoded and the image
  /// dimensions have been determined (JNI path only).
  fml::ManualResetWaitableEvent header_decoded_latch_;

  /// Blocks until the image has been fully decoded (JNI path only).
  fml::ManualResetWaitableEvent fully_decoded_latch_;

  static std::shared_ptr<AndroidImageGenerator> MakeForTesting(
      const SkImageInfo& header_info,
      sk_sp<SkData> decoded_data);

  struct NdkCreateResult {
    std::shared_ptr<ImageGenerator> generator;
    bool fallback_to_jni = false;
  };

  static bool CanWrapInDirectByteBufferSize(size_t size);

  static std::shared_ptr<ImageGenerator> MakeFromDataForTesting(
      sk_sp<SkData> data,
      const fml::RefPtr<fml::TaskRunner>& task_runner,
      const NdkDecoderApi& ndk_api,
      int api_level,
      ExifOrientationFn exif_orientation_fn,
      JniDecodeFallbackFn jni_fallback_fn,
      StagingAllocFn staging_alloc_fn = nullptr);

  static NdkCreateResult MakeFromDataWithNdk(
      sk_sp<SkData> data,
      const NdkDecoderApi& ndk_api,
      int api_level,
      bool is_heif,
      bool is_sequence,
      ExifOrientationFn exif_orientation_fn,
      JniDecodeFallbackFn jni_fallback_fn,
      StagingAllocFn staging_alloc_fn);

  static DecodedBitmap DecodeImageViaJni(const sk_sp<SkData>& data,
                                         jlong generator_address,
                                         bool abort_on_exception);

  static int GetHeifExifOrientationViaJni(const sk_sp<SkData>& data);

  bool GetPixelsWithNdk(const SkImageInfo& info,
                        void* pixels,
                        size_t row_bytes);

  bool DecodeWithApi36HeifFallback(const SkImageInfo& info,
                                   void* pixels,
                                   size_t row_bytes) const;

  void DoDecodeImage();

  bool IsValidImageData();

  FML_DISALLOW_COPY_ASSIGN_AND_MOVE(AndroidImageGenerator);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_IMAGE_GENERATOR_H_
