// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_image_generator.h"

#include <android/api-level.h>
#include <android/bitmap.h>
#include <android/data_space.h>
#include <android/imagedecoder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>
#include <utility>

#include "flutter/fml/logging.h"
#include "flutter/fml/native_library.h"
#include "flutter/fml/platform/android/jni_util.h"
#include "third_party/skia/include/codec/SkCodecAnimation.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkSamplingOptions.h"

namespace flutter {

namespace {

constexpr int kMinNdkImageDecoderApiLevel = 30;
constexpr int kMinNdkIsAnimatedApiLevel = 31;
constexpr int kMinNdkFilteredSamplingApiLevel = 36;
constexpr int kHeifFlipFixedApiLevel = 36;
constexpr int kHeifGainMapFallbackApiLevel = 36;
constexpr size_t kMaxFtypScanBytes = 4096u;
constexpr size_t kBytesPerPixelRgba8888 = 4u;
constexpr double kSampleSizeRoundEpsilon = 1e-6;

// Matches androidx.exifinterface.media.ExifInterface constants and
// io.flutter.embedding.engine.image.ImageUtils.applyFlipIfNeeded.
constexpr int kExifOrientationFlipHorizontal = 2;
constexpr int kExifOrientationFlipVertical = 4;
constexpr int kExifOrientationTranspose = 5;
constexpr int kExifOrientationTransverse = 7;

#if defined(__ANDROID_API_R__) && __ANDROID_API__ >= __ANDROID_API_R__
static_assert(
    std::is_same_v<
        decltype(AndroidImageGenerator::NdkDecoderApi::create_from_buffer),
        decltype(&AImageDecoder_createFromBuffer)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::delete_decoder),
              decltype(&AImageDecoder_delete)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::get_header_info),
              decltype(&AImageDecoder_getHeaderInfo)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::header_get_width),
              decltype(&AImageDecoderHeaderInfo_getWidth)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::header_get_height),
              decltype(&AImageDecoderHeaderInfo_getHeight)>);
static_assert(
    std::is_same_v<
        decltype(AndroidImageGenerator::NdkDecoderApi::header_get_alpha_flags),
        decltype(&AImageDecoderHeaderInfo_getAlphaFlags)>);
static_assert(
    std::is_same_v<
        decltype(AndroidImageGenerator::NdkDecoderApi::header_get_data_space),
        decltype(&AImageDecoderHeaderInfo_getDataSpace)>);
static_assert(std::is_same_v<decltype(AndroidImageGenerator::NdkDecoderApi::
                                          set_android_bitmap_format),
                             decltype(&AImageDecoder_setAndroidBitmapFormat)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::set_data_space),
              decltype(&AImageDecoder_setDataSpace)>);
static_assert(std::is_same_v<
              decltype(AndroidImageGenerator::NdkDecoderApi::set_target_size),
              decltype(&AImageDecoder_setTargetSize)>);
static_assert(
    std::is_same_v<
        decltype(AndroidImageGenerator::NdkDecoderApi::compute_sampled_size),
        decltype(&AImageDecoder_computeSampledSize)>);
static_assert(
    std::is_same_v<
        decltype(AndroidImageGenerator::NdkDecoderApi::get_minimum_stride),
        decltype(&AImageDecoder_getMinimumStride)>);
static_assert(
    std::is_same_v<decltype(AndroidImageGenerator::NdkDecoderApi::decode_image),
                   decltype(&AImageDecoder_decodeImage)>);
#endif
#if defined(__ANDROID_API_S__) && __ANDROID_API__ >= __ANDROID_API_S__
static_assert(
    std::is_same_v<decltype(AndroidImageGenerator::NdkDecoderApi::is_animated),
                   decltype(&AImageDecoder_isAnimated)>);
#endif

struct NdkDecoderHolder {
  fml::RefPtr<fml::NativeLibrary> library;
  AndroidImageGenerator::NdkDecoderApi api;

  NdkDecoderHolder() {
    const int api_level = android_get_device_api_level();
    if (api_level < kMinNdkImageDecoderApiLevel) {
      return;
    }
    library = fml::NativeLibrary::Create("libjnigraphics.so");
    if (!library) {
      return;
    }
    auto resolve = [this](const char* name, auto& fn) {
      using FnType = std::remove_reference_t<decltype(fn)>;
      fn = library->ResolveFunction<FnType>(name).value_or(nullptr);
    };
    resolve("AImageDecoder_createFromBuffer", api.create_from_buffer);
    resolve("AImageDecoder_delete", api.delete_decoder);
    resolve("AImageDecoder_getHeaderInfo", api.get_header_info);
    resolve("AImageDecoderHeaderInfo_getWidth", api.header_get_width);
    resolve("AImageDecoderHeaderInfo_getHeight", api.header_get_height);
    resolve("AImageDecoderHeaderInfo_getAlphaFlags",
            api.header_get_alpha_flags);
    resolve("AImageDecoderHeaderInfo_getDataSpace", api.header_get_data_space);
    resolve("AImageDecoder_setAndroidBitmapFormat",
            api.set_android_bitmap_format);
    resolve("AImageDecoder_setDataSpace", api.set_data_space);
    resolve("AImageDecoder_setTargetSize", api.set_target_size);
    resolve("AImageDecoder_computeSampledSize", api.compute_sampled_size);
    resolve("AImageDecoder_getMinimumStride", api.get_minimum_stride);
    resolve("AImageDecoder_decodeImage", api.decode_image);
    if (api_level >= kMinNdkIsAnimatedApiLevel) {
      resolve("AImageDecoder_isAnimated", api.is_animated);
    }
  }
};

const AndroidImageGenerator::NdkDecoderApi& GetNdkDecoderApi() {
  static const auto* holder = new NdkDecoderHolder();
  return holder->api;
}

struct NdkDecoderDeleter {
  void (*delete_fn)(AImageDecoder*) = nullptr;
  void operator()(AImageDecoder* decoder) const {
    if (decoder && delete_fn) {
      delete_fn(decoder);
    }
  }
};

using UniqueNdkDecoder = std::unique_ptr<AImageDecoder, NdkDecoderDeleter>;

uint32_t ReadBigEndian32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t ReadBigEndian64(const uint8_t* p) {
  return (static_cast<uint64_t>(ReadBigEndian32(p)) << 32) |
         static_cast<uint64_t>(ReadBigEndian32(p + 4));
}

struct FtypInfo {
  bool is_heif = false;
  bool is_sequence = false;
};

void ClassifyFtypBrand(std::string_view brand,
                       bool& has_heif,
                       bool& has_mif,
                       bool& has_avif,
                       bool& has_sequence) {
  if (brand == "heic" || brand == "heix" || brand == "hevc" ||
      brand == "hevx" || brand == "heim" || brand == "heis" ||
      brand == "hevm" || brand == "hevs") {
    has_heif = true;
  } else if (brand == "mif1" || brand == "msf1") {
    has_mif = true;
  } else if (brand == "avif" || brand == "avis") {
    has_avif = true;
  }
  if (brand == "msf1" || brand == "hevc" || brand == "hevx" ||
      brand == "avis") {
    has_sequence = true;
  }
}

FtypInfo InspectFtyp(const uint8_t* bytes, size_t size) {
  if (!bytes || size < 16u) {
    return {};
  }
  if (std::string_view(reinterpret_cast<const char*>(bytes + 4), 4) != "ftyp") {
    return {};
  }
  const uint32_t box_size32 = ReadBigEndian32(bytes);
  size_t major_offset = 8u;
  size_t compat_offset = 16u;
  size_t box_end = 0u;
  if (box_size32 == 0u) {
    box_end = size;
  } else if (box_size32 == 1u) {
    if (size < 24u) {
      return {};
    }
    const uint64_t box_size64 = ReadBigEndian64(bytes + 8);
    if (box_size64 < 24u || box_size64 > size) {
      return {};
    }
    major_offset = 16u;
    compat_offset = 24u;
    box_end = static_cast<size_t>(box_size64);
  } else {
    if (box_size32 < 16u || box_size32 > size) {
      return {};
    }
    box_end = box_size32;
  }

  bool has_heif = false;
  bool has_mif = false;
  bool has_avif = false;
  bool has_sequence = false;
  ClassifyFtypBrand(
      std::string_view(reinterpret_cast<const char*>(bytes + major_offset), 4),
      has_heif, has_mif, has_avif, has_sequence);
  const size_t scan_end = std::min(box_end, kMaxFtypScanBytes);
  for (size_t off = compat_offset; off + 4u <= scan_end; off += 4u) {
    ClassifyFtypBrand(
        std::string_view(reinterpret_cast<const char*>(bytes + off), 4),
        has_heif, has_mif, has_avif, has_sequence);
  }
  return FtypInfo{
      .is_heif = has_heif || (has_mif && !has_avif),
      .is_sequence = has_sequence,
  };
}

std::unique_ptr<uint8_t[]> DefaultAllocStaging(size_t size) {
  return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[size]);
}

bool ShouldRetryWithApi36Fallback(int status) {
  return status != ANDROID_IMAGE_DECODER_BAD_PARAMETER &&
         status != ANDROID_IMAGE_DECODER_INVALID_SCALE;
}

void CopyRgbaRows(const uint8_t* src,
                  size_t src_stride,
                  size_t copy_bytes,
                  uint8_t* dst,
                  size_t dst_row_bytes,
                  int width,
                  int height,
                  bool flip_x,
                  bool flip_y) {
  for (int y = 0; y < height; ++y) {
    const int src_y = flip_y ? (height - 1 - y) : y;
    const uint8_t* src_row = src + static_cast<size_t>(src_y) * src_stride;
    uint8_t* dst_row = dst + static_cast<size_t>(y) * dst_row_bytes;
    if (!flip_x) {
      std::memcpy(dst_row, src_row, copy_bytes);
    } else {
      for (int x = 0; x < width; ++x) {
        std::memcpy(dst_row + static_cast<size_t>(x) * kBytesPerPixelRgba8888,
                    src_row + static_cast<size_t>(width - 1 - x) *
                                  kBytesPerPixelRgba8888,
                    kBytesPerPixelRgba8888);
      }
    }
  }
}

}  // namespace

static fml::jni::ScopedJavaGlobalRef<jclass>* g_flutter_jni_class = nullptr;
static jmethodID g_decode_image_method = nullptr;
static jmethodID g_get_image_exif_orientation_method = nullptr;

bool AndroidImageGenerator::NdkDecoderApi::IsValid() const {
  return create_from_buffer && delete_decoder && get_header_info &&
         header_get_width && header_get_height && header_get_alpha_flags &&
         header_get_data_space && set_android_bitmap_format && set_data_space &&
         set_target_size && compute_sampled_size && get_minimum_stride &&
         decode_image;
}

// static
bool AndroidImageGenerator::CanWrapInDirectByteBufferSize(size_t size) {
  // ART's NewDirectByteBuffer rejects capacities larger than jint::max().
  return size > 0u &&
         size <= static_cast<size_t>(std::numeric_limits<jint>::max());
}

// static
bool AndroidImageGenerator::IsHeifData(const uint8_t* bytes, size_t size) {
  return InspectFtyp(bytes, size).is_heif;
}

AndroidImageGenerator::~AndroidImageGenerator() {
  if (decoder_ && ndk_api_.delete_decoder) {
    ndk_api_.delete_decoder(decoder_);
    decoder_ = nullptr;
  }
}

AndroidImageGenerator::AndroidImageGenerator(sk_sp<SkData> data,
                                             bool abort_on_jni_exception)
    : data_(std::move(data)),
      abort_on_jni_exception_(abort_on_jni_exception),
      image_info_(SkImageInfo::MakeUnknown(-1, -1)) {}

AndroidImageGenerator::AndroidImageGenerator(
    sk_sp<SkData> data,
    const SkImageInfo& image_info,
    AImageDecoder* decoder,
    const NdkDecoderApi& ndk_api,
    int api_level,
    bool is_heif,
    bool needs_color_xform,
    ExifOrientationFn exif_orientation_fn,
    JniDecodeFallbackFn jni_fallback_fn,
    StagingAllocFn staging_alloc_fn)
    : data_(std::move(data)),
      image_info_(image_info),
      use_ndk_decoder_(true),
      api_level_(api_level),
      is_heif_(is_heif),
      needs_color_xform_(needs_color_xform),
      ndk_api_(ndk_api),
      exif_orientation_fn_(std::move(exif_orientation_fn)),
      jni_fallback_fn_(std::move(jni_fallback_fn)),
      staging_alloc_fn_(staging_alloc_fn ? std::move(staging_alloc_fn)
                                         : &DefaultAllocStaging),
      decoder_(decoder) {
  header_decoded_latch_.Signal();
}

const SkImageInfo& AndroidImageGenerator::GetInfo() {
  if (!use_ndk_decoder_) {
    header_decoded_latch_.Wait();
  }
  return image_info_;
}

unsigned int AndroidImageGenerator::GetFrameCount() const {
  return 1;
}

unsigned int AndroidImageGenerator::GetPlayCount() const {
  return 1;
}

const ImageGenerator::FrameInfo AndroidImageGenerator::GetFrameInfo(
    unsigned int frame_index) {
  return {.required_frame = std::nullopt,
          .duration = 0,
          .disposal_method = SkCodecAnimation::DisposalMethod::kKeep};
}

SkISize AndroidImageGenerator::GetScaledDimensions(float desired_scale) {
  const SkISize full_size = GetInfo().dimensions();
  // On API 30-35, SkSampledCodec performs nearest-neighbor pixel dropping when
  // subsampling, whereas API 36+ uses filtered sampling. Keep full dimensions
  // below API 36 so the renderer downsamples with linear filtering.
  if (!use_ndk_decoder_ || api_level_ < kMinNdkFilteredSamplingApiLevel ||
      !std::isfinite(desired_scale) || desired_scale <= 0.0f ||
      desired_scale >= 1.0f) {
    return full_size;
  }

  const double inverse = std::floor((1.0 / static_cast<double>(desired_scale)) +
                                    kSampleSizeRoundEpsilon);
  const int sample_size =
      inverse >= static_cast<double>(std::numeric_limits<int>::max())
          ? std::numeric_limits<int>::max()
          : std::max(1, static_cast<int>(inverse));
  if (sample_size <= 1) {
    return full_size;
  }

  std::scoped_lock lock(decoder_mutex_);
  if (!decoder_) {
    AImageDecoder* created = nullptr;
    if (ndk_api_.create_from_buffer(data_->data(), data_->size(), &created) !=
            ANDROID_IMAGE_DECODER_SUCCESS ||
        !created) {
      return full_size;
    }
    decoder_ = created;
  }

  int32_t sampled_width = 0;
  int32_t sampled_height = 0;
  if (ndk_api_.compute_sampled_size(decoder_, sample_size, &sampled_width,
                                    &sampled_height) ==
          ANDROID_IMAGE_DECODER_SUCCESS &&
      sampled_width > 0 && sampled_height > 0) {
    return SkISize::Make(sampled_width, sampled_height);
  }
  return full_size;
}

bool AndroidImageGenerator::GetPixels(const SkImageInfo& info,
                                      void* pixels,
                                      size_t row_bytes,
                                      unsigned int frame_index,
                                      std::optional<unsigned int> prior_frame) {
  if (frame_index != 0u || !pixels) {
    return false;
  }

  if (kRGBA_8888_SkColorType != info.colorType()) {
    return false;
  }

  switch (info.alphaType()) {
    case kOpaque_SkAlphaType:
      if (kOpaque_SkAlphaType != GetInfo().alphaType()) {
        return false;
      }
      break;
    case kPremul_SkAlphaType:
      break;
    default:
      return false;
  }

  if (use_ndk_decoder_) {
    return GetPixelsWithNdk(info, pixels, row_bytes);
  }

  fully_decoded_latch_.Wait();

  if (!software_decoded_data_) {
    return false;
  }

  // TODO(bdero): Override `GetImage()` to use `SkImage::FromAHardwareBuffer` on
  // API level 30+ once it's updated to do symbol lookups and not get
  // preprocessed out in Skia. This will allow for avoiding this copy in
  // cases where the result image doesn't need to be resized.
  if (info.width() <= 0 || info.height() <= 0 ||
      !info.validRowBytes(row_bytes)) {
    return false;
  }
  size_t pixels_size = info.computeByteSize(row_bytes);
  if (pixels_size == SIZE_MAX) {
    return false;
  }
  if (software_decoded_stride_ > 0u) {
    if (software_decoded_width_ != info.width() ||
        software_decoded_height_ != info.height()) {
      return false;
    }
    const size_t width = static_cast<size_t>(info.width());
    const size_t height = static_cast<size_t>(info.height());
    if (width > std::numeric_limits<size_t>::max() / kBytesPerPixelRgba8888) {
      return false;
    }
    const size_t tight_stride = width * kBytesPerPixelRgba8888;
    if (software_decoded_stride_ < tight_stride ||
        software_decoded_stride_ >
            std::numeric_limits<size_t>::max() / height ||
        software_decoded_data_->size() < software_decoded_stride_ * height) {
      return false;
    }
    CopyRgbaRows(static_cast<const uint8_t*>(software_decoded_data_->data()),
                 software_decoded_stride_, tight_stride,
                 static_cast<uint8_t*>(pixels), row_bytes, info.width(),
                 info.height(), /*flip_x=*/false, /*flip_y=*/false);
    return true;
  }
  if (pixels_size < software_decoded_data_->size()) {
    return false;
  }
  memcpy(pixels, software_decoded_data_->data(),
         software_decoded_data_->size());
  return true;
}

bool AndroidImageGenerator::GetPixelsWithNdk(const SkImageInfo& info,
                                             void* pixels,
                                             size_t row_bytes) {
  if (info.width() <= 0 || info.height() <= 0 ||
      !info.validRowBytes(row_bytes)) {
    return false;
  }
  const size_t pixels_size = info.computeByteSize(row_bytes);
  if (pixels_size == SIZE_MAX) {
    return false;
  }
  const size_t width = static_cast<size_t>(info.width());
  const size_t height = static_cast<size_t>(info.height());
  if (width > std::numeric_limits<size_t>::max() / kBytesPerPixelRgba8888) {
    return false;
  }
  const size_t tight_stride = width * kBytesPerPixelRgba8888;

  UniqueNdkDecoder decoder(nullptr, NdkDecoderDeleter{ndk_api_.delete_decoder});
  {
    std::scoped_lock lock(decoder_mutex_);
    decoder.reset(std::exchange(decoder_, nullptr));
  }
  if (!decoder) {
    AImageDecoder* created = nullptr;
    const int create_rc =
        ndk_api_.create_from_buffer(data_->data(), data_->size(), &created);
    if (create_rc != ANDROID_IMAGE_DECODER_SUCCESS || !created) {
      if (create_rc != ANDROID_IMAGE_DECODER_SUCCESS &&
          !ShouldRetryWithApi36Fallback(create_rc)) {
        return false;
      }
      return DecodeWithApi36HeifFallback(info, pixels, row_bytes);
    }
    decoder.reset(created);
  }

  int config_rc = ndk_api_.set_android_bitmap_format(
      decoder.get(), ANDROID_BITMAP_FORMAT_RGBA_8888);
  if (config_rc == ANDROID_IMAGE_DECODER_SUCCESS) {
    config_rc = ndk_api_.set_data_space(decoder.get(), ADATASPACE_SRGB);
  }
  if (config_rc == ANDROID_IMAGE_DECODER_SUCCESS &&
      info.dimensions() != image_info_.dimensions()) {
    config_rc =
        ndk_api_.set_target_size(decoder.get(), info.width(), info.height());
  }
  if (config_rc != ANDROID_IMAGE_DECODER_SUCCESS) {
    if (!ShouldRetryWithApi36Fallback(config_rc)) {
      return false;
    }
    decoder.reset();
    return DecodeWithApi36HeifFallback(info, pixels, row_bytes);
  }

  const size_t min_stride = ndk_api_.get_minimum_stride(decoder.get());
  if (min_stride == 0u || min_stride < tight_stride) {
    return false;
  }

  bool flip_x = false;
  bool flip_y = false;
  if (api_level_ < kHeifFlipFixedApiLevel && is_heif_ && exif_orientation_fn_) {
    const int orientation = exif_orientation_fn_(data_);
    flip_x = (orientation == kExifOrientationFlipHorizontal ||
              orientation == kExifOrientationTransverse);
    flip_y = (orientation == kExifOrientationFlipVertical ||
              orientation == kExifOrientationTranspose);
  }

  const bool use_staging =
      flip_x || flip_y || min_stride > tight_stride || needs_color_xform_;
  int decode_result = ANDROID_IMAGE_DECODER_SUCCESS;
  if (use_staging) {
    // Decode into fallible cached CPU memory when flipping, when the codec's
    // minimum stride exceeds the tight row width, or when the source data space
    // is not sRGB (SkHeifCodec::readRows performs in-place color conversion on
    // dst, avoiding readbacks from write-combined GPU staging memory).
    if (min_stride > std::numeric_limits<size_t>::max() / height) {
      return false;
    }
    const size_t staging_size = min_stride * height;
    std::unique_ptr<uint8_t[]> staging = staging_alloc_fn_(staging_size);
    if (!staging) {
      return false;
    }
    decode_result = ndk_api_.decode_image(decoder.get(), staging.get(),
                                          min_stride, staging_size);
    if (decode_result == ANDROID_IMAGE_DECODER_SUCCESS) {
      CopyRgbaRows(staging.get(), min_stride, tight_stride,
                   static_cast<uint8_t*>(pixels), row_bytes, info.width(),
                   info.height(), flip_x, flip_y);
      return true;
    }
  } else {
    decode_result =
        ndk_api_.decode_image(decoder.get(), pixels, row_bytes, pixels_size);
    if (decode_result == ANDROID_IMAGE_DECODER_SUCCESS) {
      return true;
    }
  }

  if (!ShouldRetryWithApi36Fallback(decode_result)) {
    return false;
  }
  decoder.reset();
  return DecodeWithApi36HeifFallback(info, pixels, row_bytes);
}

bool AndroidImageGenerator::DecodeWithApi36HeifFallback(
    const SkImageInfo& info,
    void* pixels,
    size_t row_bytes) const {
  if (api_level_ != kHeifGainMapFallbackApiLevel || !is_heif_ ||
      !jni_fallback_fn_) {
    return false;
  }
  DecodedBitmap fallback = jni_fallback_fn_(data_);
  if (!fallback.data || fallback.width <= 0 || fallback.height <= 0) {
    return false;
  }
  const size_t src_width = static_cast<size_t>(fallback.width);
  const size_t src_height = static_cast<size_t>(fallback.height);
  if (src_width > std::numeric_limits<size_t>::max() / kBytesPerPixelRgba8888) {
    return false;
  }
  const size_t src_tight_stride = src_width * kBytesPerPixelRgba8888;
  if (fallback.stride < src_tight_stride ||
      fallback.stride > std::numeric_limits<size_t>::max() / src_height ||
      fallback.data->size() < fallback.stride * src_height) {
    return false;
  }
  if (fallback.width == info.width() && fallback.height == info.height()) {
    if (row_bytes < src_tight_stride) {
      return false;
    }
    CopyRgbaRows(static_cast<const uint8_t*>(fallback.data->data()),
                 fallback.stride, src_tight_stride,
                 static_cast<uint8_t*>(pixels), row_bytes, info.width(),
                 info.height(), /*flip_x=*/false, /*flip_y=*/false);
    return true;
  }
  const SkImageInfo src_info =
      SkImageInfo::Make(fallback.width, fallback.height, kRGBA_8888_SkColorType,
                        image_info_.alphaType(), info.refColorSpace());
  const SkPixmap src_pixmap(src_info, fallback.data->data(), fallback.stride);
  const SkPixmap dst_pixmap(info, pixels, row_bytes);
  return src_pixmap.scalePixels(dst_pixmap,
                                SkSamplingOptions(SkFilterMode::kLinear));
}

void AndroidImageGenerator::DecodeImage() {
  DoDecodeImage();

  header_decoded_latch_.Signal();
  fully_decoded_latch_.Signal();
}

// static
AndroidImageGenerator::DecodedBitmap AndroidImageGenerator::DecodeImageViaJni(
    const sk_sp<SkData>& data,
    jlong generator_address,
    bool abort_on_exception) {
  FML_DCHECK(!abort_on_exception ||
             (g_flutter_jni_class && g_decode_image_method));
  if (!g_flutter_jni_class || !g_decode_image_method || !data ||
      !CanWrapInDirectByteBufferSize(data->size())) {
    return {};
  }

  JNIEnv* env = fml::jni::AttachCurrentThread();

  // Create a frame to ensure that all local JNI references used here are freed.
  fml::jni::ScopedJavaLocalFrame scoped_local_reference_frame(env);

  jobject direct_buffer =
      env->NewDirectByteBuffer(const_cast<void*>(data->data()), data->size());
  if (!direct_buffer || env->ExceptionCheck()) {
    if (abort_on_exception) {
      FML_CHECK(fml::jni::CheckException(env));
    } else {
      static_cast<void>(fml::jni::CheckException(env));
    }
    return {};
  }

  jobject raw_bitmap = env->CallStaticObjectMethod(
      g_flutter_jni_class->obj(), g_decode_image_method, direct_buffer,
      generator_address);
  if (abort_on_exception) {
    FML_CHECK(fml::jni::CheckException(env));
  } else if (!fml::jni::CheckException(env)) {
    return {};
  }
  if (!raw_bitmap) {
    return {};
  }
  auto bitmap =
      std::make_unique<fml::jni::ScopedJavaGlobalRef<jobject>>(env, raw_bitmap);

  AndroidBitmapInfo info;
  [[maybe_unused]] int status;
  if ((status = AndroidBitmap_getInfo(env, bitmap->obj(), &info)) < 0) {
    FML_DLOG(ERROR) << "Failed to get bitmap info, status=" << status;
    return {};
  }
  FML_DCHECK(info.format == ANDROID_BITMAP_FORMAT_RGBA_8888);
  if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || info.width == 0u ||
      info.height == 0u ||
      info.width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      info.height > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      info.stride > std::numeric_limits<size_t>::max() / info.height) {
    return {};
  }

  void* pixel_lock;
  if ((status = AndroidBitmap_lockPixels(env, bitmap->obj(), &pixel_lock)) <
      0) {
    FML_DLOG(ERROR) << "Failed to lock pixels, error=" << status;
    return {};
  }

  SkData::ReleaseProc on_release = [](const void* ptr, void* context) -> void {
    fml::jni::ScopedJavaGlobalRef<jobject>* bitmap =
        reinterpret_cast<fml::jni::ScopedJavaGlobalRef<jobject>*>(context);
    auto env = fml::jni::AttachCurrentThread();
    AndroidBitmap_unlockPixels(env, bitmap->obj());
    delete bitmap;
  };

  return DecodedBitmap{
      .data = SkData::MakeWithProc(
          pixel_lock, static_cast<size_t>(info.stride) * info.height,
          on_release, bitmap.release()),
      .width = static_cast<int>(info.width),
      .height = static_cast<int>(info.height),
      .stride = info.stride,
  };
}

// static
int AndroidImageGenerator::GetHeifExifOrientationViaJni(
    const sk_sp<SkData>& data) {
  if (!g_flutter_jni_class || !g_get_image_exif_orientation_method || !data ||
      !CanWrapInDirectByteBufferSize(data->size())) {
    return 0;
  }
  JNIEnv* env = fml::jni::AttachCurrentThread();
  fml::jni::ScopedJavaLocalFrame scoped_local_reference_frame(env);
  jobject direct_buffer =
      env->NewDirectByteBuffer(const_cast<void*>(data->data()), data->size());
  if (!direct_buffer || env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  const jint orientation = env->CallStaticIntMethod(
      g_flutter_jni_class->obj(), g_get_image_exif_orientation_method,
      direct_buffer);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  return static_cast<int>(orientation);
}

void AndroidImageGenerator::DoDecodeImage() {
  DecodedBitmap decoded = DecodeImageViaJni(
      data_, reinterpret_cast<jlong>(this), abort_on_jni_exception_);
  software_decoded_width_ = decoded.width;
  software_decoded_height_ = decoded.height;
  software_decoded_stride_ = decoded.stride;
  software_decoded_data_ = std::move(decoded.data);
}

bool AndroidImageGenerator::Register(JNIEnv* env) {
  g_flutter_jni_class = new fml::jni::ScopedJavaGlobalRef<jclass>(
      env, env->FindClass("io/flutter/embedding/engine/FlutterJNI"));
  FML_DCHECK(!g_flutter_jni_class->is_null());

  g_decode_image_method = env->GetStaticMethodID(
      g_flutter_jni_class->obj(), "decodeImage",
      "(Ljava/nio/ByteBuffer;J)Landroid/graphics/Bitmap;");
  FML_DCHECK(g_decode_image_method);

  g_get_image_exif_orientation_method = env->GetStaticMethodID(
      g_flutter_jni_class->obj(), "getImageExifOrientation",
      "(Ljava/nio/ByteBuffer;)I");
  FML_DCHECK(g_get_image_exif_orientation_method);

  static const JNINativeMethod header_decoded_method = {
      .name = "nativeImageHeaderCallback",
      .signature = "(JII)V",
      .fnPtr = reinterpret_cast<void*>(
          &AndroidImageGenerator::NativeImageHeaderCallback),
  };
  if (env->RegisterNatives(g_flutter_jni_class->obj(), &header_decoded_method,
                           1) != 0) {
    FML_LOG(ERROR)
        << "Failed to register FlutterJNI.nativeImageHeaderCallback method";
    return false;
  }

  return true;
}

// static
AndroidImageGenerator::NdkCreateResult
AndroidImageGenerator::MakeFromDataWithNdk(
    sk_sp<SkData> data,
    const NdkDecoderApi& ndk_api,
    int api_level,
    bool is_heif,
    bool is_sequence,
    ExifOrientationFn exif_orientation_fn,
    JniDecodeFallbackFn jni_fallback_fn,
    StagingAllocFn staging_alloc_fn) {
  const bool has_is_animated =
      api_level >= kMinNdkIsAnimatedApiLevel && ndk_api.is_animated;
  if (!has_is_animated && is_sequence) {
    // NDK AImageDecoder prefers animation/sequence tracks whereas Java
    // ImageDecoder uses kPreferStillImage. Without AImageDecoder_isAnimated
    // (API 30), route sequence containers back to JNI.
    return {.fallback_to_jni = true};
  }
  const bool allow_api36_heif_fallback =
      api_level == kHeifGainMapFallbackApiLevel && is_heif;
  AImageDecoder* raw_decoder = nullptr;
  const int create_rc =
      ndk_api.create_from_buffer(data->data(), data->size(), &raw_decoder);
  if (create_rc != ANDROID_IMAGE_DECODER_SUCCESS || !raw_decoder) {
    const bool should_fallback = allow_api36_heif_fallback &&
                                 (create_rc == ANDROID_IMAGE_DECODER_SUCCESS ||
                                  ShouldRetryWithApi36Fallback(create_rc));
    return {.fallback_to_jni = should_fallback};
  }
  UniqueNdkDecoder decoder(raw_decoder,
                           NdkDecoderDeleter{ndk_api.delete_decoder});
  if (has_is_animated && ndk_api.is_animated(decoder.get())) {
    return {.fallback_to_jni = true};
  }
  const AImageDecoderHeaderInfo* header_info =
      ndk_api.get_header_info(decoder.get());
  if (!header_info) {
    return {.fallback_to_jni = allow_api36_heif_fallback};
  }
  const int32_t width = ndk_api.header_get_width(header_info);
  const int32_t height = ndk_api.header_get_height(header_info);
  if (width <= 0 || height <= 0) {
    return {.fallback_to_jni = allow_api36_heif_fallback};
  }
  const int alpha_flags = ndk_api.header_get_alpha_flags(header_info);
  const SkAlphaType alpha_type =
      alpha_flags == ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE ? kOpaque_SkAlphaType
                                                       : kPremul_SkAlphaType;
  const bool needs_color_xform =
      ndk_api.header_get_data_space(header_info) != ADATASPACE_SRGB;
  const SkImageInfo image_info =
      SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, alpha_type);
  return {
      .generator =
          std::shared_ptr<AndroidImageGenerator>(new AndroidImageGenerator(
              std::move(data), image_info, decoder.release(), ndk_api,
              api_level, is_heif, needs_color_xform,
              std::move(exif_orientation_fn), std::move(jni_fallback_fn),
              std::move(staging_alloc_fn))),
  };
}

// static
std::shared_ptr<ImageGenerator> AndroidImageGenerator::MakeFromDataForTesting(
    sk_sp<SkData> data,
    const fml::RefPtr<fml::TaskRunner>& task_runner,
    const NdkDecoderApi& ndk_api,
    int api_level,
    ExifOrientationFn exif_orientation_fn,
    JniDecodeFallbackFn jni_fallback_fn,
    StagingAllocFn staging_alloc_fn) {
  if (!data || data->isEmpty()) {
    return nullptr;
  }
  bool is_ndk_fallback = false;
  if (api_level >= kMinNdkImageDecoderApiLevel && ndk_api.IsValid()) {
    const FtypInfo ftyp = InspectFtyp(data->bytes(), data->size());
    NdkCreateResult result = MakeFromDataWithNdk(
        data, ndk_api, api_level, ftyp.is_heif, ftyp.is_sequence,
        std::move(exif_orientation_fn), std::move(jni_fallback_fn),
        std::move(staging_alloc_fn));
    if (result.generator) {
      return std::move(result.generator);
    }
    if (!result.fallback_to_jni) {
      return nullptr;
    }
    is_ndk_fallback = true;
  }

  if (!task_runner) {
    return nullptr;
  }
  std::shared_ptr<AndroidImageGenerator> generator(new AndroidImageGenerator(
      std::move(data), /*abort_on_jni_exception=*/!is_ndk_fallback));

  fml::TaskRunner::RunNowOrPostTask(
      task_runner, [generator]() { generator->DecodeImage(); });

  if (generator->IsValidImageData()) {
    return generator;
  }

  return nullptr;
}

std::shared_ptr<ImageGenerator> AndroidImageGenerator::MakeFromData(
    sk_sp<SkData> data,
    const fml::RefPtr<fml::TaskRunner>& task_runner) {
  return MakeFromDataForTesting(
      std::move(data), task_runner, GetNdkDecoderApi(),
      android_get_device_api_level(), &GetHeifExifOrientationViaJni,
      [](const sk_sp<SkData>& encoded) {
        return DecodeImageViaJni(encoded, /*generator_address=*/0,
                                 /*abort_on_exception=*/false);
      });
}

std::shared_ptr<AndroidImageGenerator> AndroidImageGenerator::MakeForTesting(
    const SkImageInfo& header_info,
    sk_sp<SkData> decoded_data) {
  std::shared_ptr<AndroidImageGenerator> generator(
      new AndroidImageGenerator(SkData::MakeEmpty()));
  generator->image_info_ = header_info;
  generator->software_decoded_data_ = std::move(decoded_data);
  generator->header_decoded_latch_.Signal();
  generator->fully_decoded_latch_.Signal();
  return generator;
}

void AndroidImageGenerator::NativeImageHeaderCallback(JNIEnv* env,
                                                      jclass jcaller,
                                                      jlong generator_address,
                                                      int width,
                                                      int height) {
  if (generator_address == 0) {
    return;
  }
  AndroidImageGenerator* generator =
      reinterpret_cast<AndroidImageGenerator*>(generator_address);

  if (width > 0 && height > 0) {
    generator->image_info_ = SkImageInfo::Make(
        width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  }
  generator->header_decoded_latch_.Signal();
}

bool AndroidImageGenerator::IsValidImageData() {
  // The generator kicks off an IO task to decode everything, and calls to
  // "GetInfo()" block until either the header has been decoded or decoding has
  // failed, whichever is sooner. The decoder is initialized with a width and
  // height of -1 and will update the dimensions if the image is able to be
  // decoded.
  const SkImageInfo& info = GetInfo();
  return info.width() > 0 && info.height() > 0;
}

}  // namespace flutter
