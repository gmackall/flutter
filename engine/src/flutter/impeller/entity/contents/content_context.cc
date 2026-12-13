// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/entity/contents/content_context.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include "flutter/display_list/image/dl_image.h"
#include "flutter/fml/closure.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/message_loop_task_queues.h"
#include "flutter/shell/version/version.h"
#include "fml/trace_event.h"
#include "impeller/base/validation.h"
#include "impeller/core/formats.h"
#include "impeller/core/texture_descriptor.h"
#include "impeller/entity/contents/framebuffer_blend_contents.h"
#include "impeller/entity/contents/pipeline_variant_recording.h"
#include "impeller/entity/contents/pipelines.h"
#include "impeller/entity/contents/text_shadow_cache.h"
#include "impeller/entity/entity.h"
#include "impeller/entity/render_target_cache.h"
#include "impeller/renderer/command_buffer.h"
#include "impeller/renderer/pipeline.h"
#include "impeller/renderer/pipeline_descriptor.h"
#include "impeller/renderer/pipeline_library.h"
#include "impeller/renderer/render_target.h"
#include "impeller/renderer/texture_util.h"
#include "impeller/tessellator/tessellator.h"
#include "impeller/typographer/typographer_context.h"
#include "third_party/abseil-cpp/absl/strings/str_cat.h"

namespace impeller {

namespace {

#define IMPELLER_FOR_EACH_STARTUP_PIPELINE_ID(V) \
  V(kGlyphAtlas)                                 \
  V(kSolidFill)                                  \
  V(kTexture)                                    \
  V(kFastGradient)                               \
  V(kCircle)                                     \
  V(kUberSDFSSBO)                                \
  V(kUberSDF)                                    \
  V(kComplexRSE)                                 \
  V(kLinearGradientSSBOFill)                     \
  V(kRadialGradientSSBOFill)                     \
  V(kConicalGradientSSBOFill)                    \
  V(kConicalGradientSSBOFillRadial)              \
  V(kConicalGradientSSBOFillStrip)               \
  V(kConicalGradientSSBOFillStripAndRadial)      \
  V(kSweepGradientSSBOFill)                      \
  V(kLinearGradientUniformFill)                  \
  V(kRadialGradientUniformFill)                  \
  V(kConicalGradientUniformFill)                 \
  V(kConicalGradientUniformFillRadial)           \
  V(kConicalGradientUniformFillStrip)            \
  V(kConicalGradientUniformFillStripAndRadial)   \
  V(kSweepGradientUniformFill)                   \
  V(kLinearGradientFill)                         \
  V(kRadialGradientFill)                         \
  V(kConicalGradientFill)                        \
  V(kConicalGradientFillRadial)                  \
  V(kConicalGradientFillStrip)                   \
  V(kConicalGradientFillStripAndRadial)          \
  V(kSweepGradientFill)                          \
  V(kClip)                                       \
  V(kTextureDownsample)                          \
  V(kTextureDownsampleBounded)                   \
  V(kRRectBlur)                                  \
  V(kRSuperellipseBlur)                          \
  V(kTextureStrictSrc)                           \
  V(kTiledTexture)                               \
  V(kGaussianBlur)                               \
  V(kColorMatrixColorFilter)                     \
  V(kShadowVertices)                             \
  V(kVerticesUber1)                              \
  V(kVerticesUber2)                              \
  V(kPorterDuffBlend)                            \
  V(kFramebufferBlendColor)                      \
  V(kFramebufferBlendColorBurn)                  \
  V(kFramebufferBlendColorDodge)                 \
  V(kFramebufferBlendDarken)                     \
  V(kFramebufferBlendDifference)                 \
  V(kFramebufferBlendExclusion)                  \
  V(kFramebufferBlendHardLight)                  \
  V(kFramebufferBlendHue)                        \
  V(kFramebufferBlendLighten)                    \
  V(kFramebufferBlendLuminosity)                 \
  V(kFramebufferBlendMultiply)                   \
  V(kFramebufferBlendOverlay)                    \
  V(kFramebufferBlendSaturation)                 \
  V(kFramebufferBlendScreen)                     \
  V(kFramebufferBlendSoftLight)                  \
  V(kBlendColor)                                 \
  V(kBlendColorBurn)                             \
  V(kBlendColorDodge)                            \
  V(kBlendDarken)                                \
  V(kBlendDifference)                            \
  V(kBlendExclusion)                             \
  V(kBlendHardLight)                             \
  V(kBlendHue)                                   \
  V(kBlendLighten)                               \
  V(kBlendLuminosity)                            \
  V(kBlendMultiply)                              \
  V(kBlendOverlay)                               \
  V(kBlendSaturation)                            \
  V(kBlendScreen)                                \
  V(kBlendSoftLight)                             \
  V(kMorphologyFilter)                           \
  V(kLinearToSrgbFilter)                         \
  V(kSrgbToLinearFilter)                         \
  V(kYUVToRGBFilter)                             \
  V(kTiledTextureExternal)                       \
  V(kTiledTextureUvExternal)                     \
  V(kTextureDownsampleGles)

enum class StartupPipelineId : uint16_t {
#define IMPELLER_STARTUP_PIPELINE_ENUM(name) name,
  IMPELLER_FOR_EACH_STARTUP_PIPELINE_ID(IMPELLER_STARTUP_PIPELINE_ENUM)
#undef IMPELLER_STARTUP_PIPELINE_ENUM
  kCount,
};

constexpr size_t kStartupPipelineCount =
    static_cast<size_t>(StartupPipelineId::kCount);
constexpr uint32_t kStartupManifestMagic = 0x4631504Du;  // 'F1PM'
constexpr uint32_t kStartupManifestVersion = 3u;
constexpr size_t kMaxStartupManifestEntries = 64u;

constexpr uint64_t Fnv1aMixByte(uint64_t hash, uint8_t byte) {
  return (hash ^ static_cast<uint64_t>(byte)) * 1099511628211ull;
}

constexpr uint64_t Fnv1aMixU64(uint64_t hash, uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    hash = Fnv1aMixByte(hash, static_cast<uint8_t>((value >> (i * 8)) & 0xFFu));
  }
  return hash;
}

constexpr uint64_t Fnv1aMixString(uint64_t hash, const char* str) {
  for (; *str != '\0'; ++str) {
    hash = Fnv1aMixByte(hash, static_cast<uint8_t>(*str));
  }
  return Fnv1aMixByte(hash, 0xFFu);
}

// Compile-time schema hash covering both the exact StartupPipelineId enum order
// and ContentContextOptions::ToKey() bit packing so manifest invalidation is
// automatic without relying on manual version bumps.
constexpr uint64_t ComputeStartupSchemaHash() {
  uint64_t h = 14695981039346656037ull;
#define IMPELLER_STARTUP_PIPELINE_HASH(name) h = Fnv1aMixString(h, #name);
  IMPELLER_FOR_EACH_STARTUP_PIPELINE_ID(IMPELLER_STARTUP_PIPELINE_HASH)
#undef IMPELLER_STARTUP_PIPELINE_HASH
  ContentContextOptions probe;
  probe.sample_count = SampleCount::kCount4;
  probe.blend_mode = BlendMode::kSrcOver;
  probe.depth_compare = CompareFunction::kGreaterEqual;
  probe.stencil_mode = ContentContextOptions::StencilMode::kCoverCompareInverted;
  probe.primitive_type = PrimitiveType::kTriangleStrip;
  probe.color_attachment_pixel_format = PixelFormat::kR8G8B8A8UNormInt;
  probe.has_depth_stencil_attachments = true;
  probe.depth_write_enabled = true;
  probe.is_for_rrect_blur_clear = true;
  probe.uses_input_attachments = true;
  h = Fnv1aMixU64(h, probe.ToKey());
  return h;
}

#undef IMPELLER_FOR_EACH_STARTUP_PIPELINE_ID

constexpr uint64_t kStartupSchemaHash = ComputeStartupSchemaHash();

struct StartupManifestHeader {
  uint32_t magic = kStartupManifestMagic;
  uint32_t version = kStartupManifestVersion;
  uint64_t caps_fingerprint = 0u;
  uint32_t entry_count = 0u;
  uint32_t reserved = 0u;
};

struct StartupManifestEntry {
  uint16_t pipeline_id = 0u;
  uint16_t reserved = 0u;
  uint32_t padding = 0u;
  uint64_t options_key = 0u;
};

uint64_t ComputeStartupCapsFingerprint(const Context& context) {
  const Capabilities& caps = *context.GetCapabilities();
  uint64_t fp = static_cast<uint64_t>(kStartupPipelineCount);
  fp = (fp << 8) | static_cast<uint64_t>(caps.GetDefaultColorFormat());
  fp = (fp << 8) | static_cast<uint64_t>(caps.GetDefaultGlyphAtlasFormat());
  fp = (fp << 1) | (caps.SupportsOffscreenMSAA() ? 1ull : 0ull);
  fp = (fp << 1) | (caps.SupportsSSBO() ? 1ull : 0ull);
  fp = (fp << 1) | (caps.SupportsFramebufferFetch() ? 1ull : 0ull);
  fp = (fp << 1) | (caps.SupportsDecalSamplerAddressMode() ? 1ull : 0ull);
  fp = (fp << 1) | (context.GetFlags().use_sdfs ? 1ull : 0ull);
  uint64_t hash = Fnv1aMixU64(kStartupSchemaHash, fp);
  if (const char* engine_version = flutter::GetFlutterEngineVersion()) {
    hash = Fnv1aMixString(hash, engine_version);
  }
  return hash;
}

std::vector<std::pair<uint16_t, uint64_t>> ParseStartupManifest(
    const std::vector<uint8_t>& raw,
    uint64_t expected_fingerprint) {
  if (raw.size() < sizeof(StartupManifestHeader)) {
    return {};
  }
  StartupManifestHeader header;
  std::memcpy(&header, raw.data(), sizeof(header));
  if (header.magic != kStartupManifestMagic ||
      header.version != kStartupManifestVersion ||
      header.caps_fingerprint != expected_fingerprint ||
      header.entry_count == 0u ||
      header.entry_count > kMaxStartupManifestEntries) {
    return {};
  }
  const size_t expected_size =
      sizeof(StartupManifestHeader) +
      static_cast<size_t>(header.entry_count) * sizeof(StartupManifestEntry);
  if (raw.size() != expected_size) {
    return {};
  }
  std::vector<std::pair<uint16_t, uint64_t>> entries;
  entries.reserve(header.entry_count);
  const uint8_t* ptr = raw.data() + sizeof(StartupManifestHeader);
  for (uint32_t i = 0; i < header.entry_count; ++i) {
    StartupManifestEntry entry;
    std::memcpy(&entry, ptr + i * sizeof(StartupManifestEntry), sizeof(entry));
    if (entry.pipeline_id < kStartupPipelineCount) {
      entries.emplace_back(entry.pipeline_id, entry.options_key);
    }
  }
  return entries;
}

std::vector<uint8_t> SerializeStartupManifest(
    uint64_t caps_fingerprint,
    const std::vector<std::pair<uint16_t, uint64_t>>& entries) {
  const uint32_t count = static_cast<uint32_t>(
      std::min(entries.size(), kMaxStartupManifestEntries));
  if (count == 0u) {
    return {};
  }
  StartupManifestHeader header;
  header.caps_fingerprint = caps_fingerprint;
  header.entry_count = count;

  std::vector<uint8_t> out(sizeof(StartupManifestHeader) +
                           static_cast<size_t>(count) *
                               sizeof(StartupManifestEntry));
  std::memcpy(out.data(), &header, sizeof(header));
  uint8_t* ptr = out.data() + sizeof(StartupManifestHeader);
  for (uint32_t i = 0; i < count; ++i) {
    StartupManifestEntry entry;
    entry.pipeline_id = entries[i].first;
    entry.options_key = entries[i].second;
    std::memcpy(ptr + i * sizeof(StartupManifestEntry), &entry, sizeof(entry));
  }
  return out;
}

/// A generic version of `Variants` which mostly exists to reduce code size.
class GenericVariants {
 public:
  virtual ~GenericVariants() = default;

  virtual bool WarmDefaultAsync(const Context& context) = 0;

  virtual bool WarmVariantAsync(const Context& context,
                                const ContentContextOptions& opts) = 0;

  void Set(const ContentContextOptions& options,
           std::unique_ptr<GenericRenderPipelineHandle> pipeline) {
    uint64_t p_key = options.ToKey();
    for (const auto& [key, pipeline] : pipelines_) {
      if (key == p_key) {
        return;
      }
    }
    IMPELLER_RECORD_PIPELINE_VARIANT(options, pipeline.get());
    pipelines_.push_back(std::make_pair(p_key, std::move(pipeline)));
  }

  /// Defaults are created ahead of time rather than on first use, so they are
  /// logged as eagerly created with the pipeline library.
  void SetDefault(PipelineLibrary& pipeline_library,
                  const ContentContextOptions& options,
                  std::unique_ptr<GenericRenderPipelineHandle> pipeline) {
    default_options_ = options;
    if (pipeline) {
      if (std::optional<PipelineDescriptor> desc = pipeline->GetDescriptor()) {
        pipeline_library.LogPipelineCreation(*desc);
      }
      Set(options, std::move(pipeline));
    }
  }

  GenericRenderPipelineHandle* Get(const ContentContextOptions& options) const {
    uint64_t p_key = options.ToKey();
    for (const auto& [key, pipeline] : pipelines_) {
      if (key == p_key) {
        return pipeline.get();
      }
    }
    return nullptr;
  }

  void SetDefaultDescriptor(std::optional<PipelineDescriptor> desc) {
    desc_ = std::move(desc);
  }

  size_t GetPipelineCount() const { return pipelines_.size(); }

  bool IsDefault(const ContentContextOptions& opts) const {
    return default_options_.has_value() &&
           opts.ToKey() == default_options_.value().ToKey();
  }

  uint16_t GetStartupId() const { return startup_id_; }

 protected:
  uint16_t startup_id_ = 0u;
  bool disable_color_writes_ = false;
  std::vector<Scalar> constants_;
  std::optional<PipelineDescriptor> desc_;
  std::optional<ContentContextOptions> default_options_;
  std::vector<std::pair<uint64_t, std::unique_ptr<GenericRenderPipelineHandle>>>
      pipelines_;
};

/// Holds multiple Pipelines associated with the same PipelineHandle types.
///
/// For example, it may have multiple
/// RenderPipelineHandle<SolidFillVertexShader, SolidFillFragmentShader>
/// instances for different blend modes. From them you can access the
/// Pipeline.
///
/// See also:
///  - impeller::ContentContextOptions - options from which variants are
///    created.
///  - impeller::Pipeline::CreateVariant
///  - impeller::RenderPipelineHandle<> - The type of objects this typically
///    contains.
template <class PipelineHandleT>
class Variants : public GenericVariants {
  static_assert(
      ShaderStageCompatibilityChecker<
          typename PipelineHandleT::VertexShader,
          typename PipelineHandleT::FragmentShader>::Check(),
      "The output slots for the fragment shader don't have matches in the "
      "vertex shader's output slots. This will result in a linker error.");

 public:
  Variants() = default;

  void Configure(uint16_t startup_id,
                 const ContentContextOptions& options,
                 std::vector<Scalar> constants = {},
                 bool disable_color_writes = false) {
    startup_id_ = startup_id;
    default_options_ = options;
    constants_ = std::move(constants);
    disable_color_writes_ = disable_color_writes;
  }

  void Set(const ContentContextOptions& options,
           std::unique_ptr<PipelineHandleT> pipeline) {
    GenericVariants::Set(options, std::move(pipeline));
  }

  void SetDefault(PipelineLibrary& pipeline_library,
                  const ContentContextOptions& options,
                  std::unique_ptr<PipelineHandleT> pipeline) {
    GenericVariants::SetDefault(pipeline_library, options, std::move(pipeline));
  }

  bool WarmDefaultAsync(const Context& context) override {
    if (!default_options_.has_value()) {
      return false;
    }
    if (Get(*default_options_) != nullptr) {
      return true;
    }
    if (!EnsureBaseDescriptor(context)) {
      return false;
    }
    PipelineDescriptor desc =
        BuildDescriptor(*default_options_, /*is_variant=*/false);
    SetDefault(*context.GetPipelineLibrary(), *default_options_,
               std::make_unique<PipelineHandleT>(context, desc,
                                                 /*async=*/true));
    return true;
  }

  bool WarmVariantAsync(const Context& context,
                        const ContentContextOptions& opts) override {
    if (!default_options_.has_value()) {
      return false;
    }
    if (Get(opts) != nullptr) {
      return true;
    }
    if (IsDefault(opts)) {
      return WarmDefaultAsync(context);
    }
    if (!EnsureBaseDescriptor(context)) {
      return false;
    }
    PipelineDescriptor desc = BuildDescriptor(opts, /*is_variant=*/true);
    Set(opts, std::make_unique<PipelineHandleT>(context, desc, /*async=*/true));
    return true;
  }

  PipelineHandleT* Get(const ContentContextOptions& options) const {
    return static_cast<PipelineHandleT*>(GenericVariants::Get(options));
  }

  PipelineHandleT* GetOrCreateSync(const Context& context,
                                   const ContentContextOptions& opts) {
    if (PipelineHandleT* found = Get(opts)) {
      return found;
    }
    if (!default_options_.has_value()) {
      return nullptr;
    }
    if (!EnsureBaseDescriptor(context)) {
      return nullptr;
    }
    const bool is_variant = !IsDefault(opts);
    PipelineDescriptor desc = BuildDescriptor(opts, is_variant);
    Set(opts,
        std::make_unique<PipelineHandleT>(context, desc, /*async=*/false));
    return Get(opts);
  }

 private:
  bool EnsureBaseDescriptor(const Context& context) {
    if (desc_.has_value()) {
      return true;
    }
    std::optional<PipelineDescriptor> desc =
        PipelineHandleT::Builder::MakeDefaultPipelineDescriptor(context,
                                                                constants_);
    if (!desc.has_value()) {
      VALIDATION_LOG << "Failed to create default pipeline.";
      return false;
    }
    desc_ = std::move(desc);
    return true;
  }

  PipelineDescriptor BuildDescriptor(const ContentContextOptions& opts,
                                     bool is_variant) const {
    FML_DCHECK(desc_.has_value());
    PipelineDescriptor desc = *desc_;
    opts.ApplyToPipelineDescriptor(desc);
    if (disable_color_writes_) {
      auto color_attachments = desc.GetColorAttachmentDescriptors();
      for (auto& color_attachment : color_attachments) {
        color_attachment.second.write_mask = ColorWriteMaskBits::kNone;
      }
      desc.SetColorAttachmentDescriptors(std::move(color_attachments));
    }
    if (is_variant) {
      desc.SetLabel(absl::StrCat(desc.GetLabel(), " V#", GetPipelineCount()));
    }
    return desc;
  }

  Variants(const Variants&) = delete;

  Variants& operator=(const Variants&) = delete;
};

template <class RenderPipelineHandleT>
RenderPipelineHandleT* CreateIfNeeded(
    const ContentContext* context,
    Variants<RenderPipelineHandleT>& container,
    ContentContextOptions opts) {
  if (!context->IsValid()) {
    return nullptr;
  }

  if (RenderPipelineHandleT* found = container.Get(opts)) {
    return found;
  }

  IMPELLER_PIPELINE_VARIANT_LAZY_SCOPE(context);

  return container.GetOrCreateSync(*context->GetContext(), opts);
}

}  // namespace

struct ContentContextStartupRecorder {
  static void RecordUsage(const ContentContext* context,
                          uint16_t startup_id,
                          const ContentContextOptions& opts) {
    context->RecordStartupPipeline(startup_id, opts);
  }
};

struct ContentContext::Pipelines {
  std::array<GenericVariants*, kStartupPipelineCount> by_id{};
  // clang-format off
  Variants<BlendColorBurnPipeline> blend_colorburn;
  Variants<BlendColorDodgePipeline> blend_colordodge;
  Variants<BlendColorPipeline> blend_color;
  Variants<BlendDarkenPipeline> blend_darken;
  Variants<BlendDifferencePipeline> blend_difference;
  Variants<BlendExclusionPipeline> blend_exclusion;
  Variants<BlendHardLightPipeline> blend_hardlight;
  Variants<BlendHuePipeline> blend_hue;
  Variants<BlendLightenPipeline> blend_lighten;
  Variants<BlendLuminosityPipeline> blend_luminosity;
  Variants<BlendMultiplyPipeline> blend_multiply;
  Variants<BlendOverlayPipeline> blend_overlay;
  Variants<BlendSaturationPipeline> blend_saturation;
  Variants<BlendScreenPipeline> blend_screen;
  Variants<BlendSoftLightPipeline> blend_softlight;
  Variants<CirclePipeline> circle;
  Variants<ClipPipeline> clip;
  Variants<ColorMatrixColorFilterPipeline> color_matrix_color_filter;
  Variants<ConicalGradientFillConicalPipeline> conical_gradient_fill;
  Variants<ConicalGradientFillRadialPipeline> conical_gradient_fill_radial;
  Variants<ConicalGradientFillStripPipeline> conical_gradient_fill_strip;
  Variants<ConicalGradientFillStripRadialPipeline> conical_gradient_fill_strip_and_radial;
  Variants<ConicalGradientSSBOFillPipeline> conical_gradient_ssbo_fill;
  Variants<ConicalGradientSSBOFillPipeline> conical_gradient_ssbo_fill_radial;
  Variants<ConicalGradientSSBOFillPipeline> conical_gradient_ssbo_fill_strip_and_radial;
  Variants<ConicalGradientSSBOFillPipeline> conical_gradient_ssbo_fill_strip;
  Variants<ConicalGradientUniformFillConicalPipeline> conical_gradient_uniform_fill;
  Variants<ConicalGradientUniformFillRadialPipeline> conical_gradient_uniform_fill_radial;
  Variants<ConicalGradientUniformFillStripPipeline> conical_gradient_uniform_fill_strip;
  Variants<ConicalGradientUniformFillStripRadialPipeline> conical_gradient_uniform_fill_strip_and_radial;
  Variants<FastGradientPipeline> fast_gradient;
  Variants<FramebufferBlendColorBurnPipeline> framebuffer_blend_colorburn;
  Variants<FramebufferBlendColorDodgePipeline> framebuffer_blend_colordodge;
  Variants<FramebufferBlendColorPipeline> framebuffer_blend_color;
  Variants<FramebufferBlendDarkenPipeline> framebuffer_blend_darken;
  Variants<FramebufferBlendDifferencePipeline> framebuffer_blend_difference;
  Variants<FramebufferBlendExclusionPipeline> framebuffer_blend_exclusion;
  Variants<FramebufferBlendHardLightPipeline> framebuffer_blend_hardlight;
  Variants<FramebufferBlendHuePipeline> framebuffer_blend_hue;
  Variants<FramebufferBlendLightenPipeline> framebuffer_blend_lighten;
  Variants<FramebufferBlendLuminosityPipeline> framebuffer_blend_luminosity;
  Variants<FramebufferBlendMultiplyPipeline> framebuffer_blend_multiply;
  Variants<FramebufferBlendOverlayPipeline> framebuffer_blend_overlay;
  Variants<FramebufferBlendSaturationPipeline> framebuffer_blend_saturation;
  Variants<FramebufferBlendScreenPipeline> framebuffer_blend_screen;
  Variants<FramebufferBlendSoftLightPipeline> framebuffer_blend_softlight;
  Variants<GaussianBlurPipeline> gaussian_blur;
  Variants<GlyphAtlasPipeline> glyph_atlas;
  Variants<LinearGradientFillPipeline> linear_gradient_fill;
  Variants<LinearGradientSSBOFillPipeline> linear_gradient_ssbo_fill;
  Variants<LinearGradientUniformFillPipeline> linear_gradient_uniform_fill;
  Variants<LinearToSrgbFilterPipeline> linear_to_srgb_filter;
  Variants<MorphologyFilterPipeline> morphology_filter;
  Variants<PorterDuffBlendPipeline> porter_duff_blend;
  Variants<RadialGradientFillPipeline> radial_gradient_fill;
  Variants<RadialGradientSSBOFillPipeline> radial_gradient_ssbo_fill;
  Variants<RadialGradientUniformFillPipeline> radial_gradient_uniform_fill;
  Variants<RRectBlurPipeline> rrect_blur;
  Variants<RSuperellipseBlurPipeline> rsuperellipse_blur;
  Variants<ShadowVerticesShader> shadow_vertices_;
  Variants<SolidFillPipeline> solid_fill;
  Variants<SrgbToLinearFilterPipeline> srgb_to_linear_filter;
  Variants<SweepGradientFillPipeline> sweep_gradient_fill;
  Variants<SweepGradientSSBOFillPipeline> sweep_gradient_ssbo_fill;
  Variants<SweepGradientUniformFillPipeline> sweep_gradient_uniform_fill;
  Variants<TextureDownsamplePipeline> texture_downsample;
  Variants<TextureDownsampleBoundedPipeline> texture_downsample_bounded;
  Variants<TexturePipeline> texture;
  Variants<TextureStrictSrcPipeline> texture_strict_src;
  Variants<TiledTexturePipeline> tiled_texture;
  Variants<VerticesUber1Shader> vertices_uber_1_;
  Variants<VerticesUber2Shader> vertices_uber_2_;
  Variants<UberSDFPipeline> uber_sdf;
  Variants<UberSDFSSBOPipeline> uber_sdf_ssbo;
  Variants<ComplexRSEPipeline> complex_rse;
  Variants<YUVToRGBFilterPipeline> yuv_to_rgb_filter;

// Web doesn't support external texture OpenGL extensions
#if defined(IMPELLER_ENABLE_OPENGLES) && !defined(FML_OS_EMSCRIPTEN)
  Variants<TiledTextureExternalPipeline> tiled_texture_external;
  Variants<TiledTextureUvExternalPipeline> tiled_texture_uv_external;
#endif

#if defined(IMPELLER_ENABLE_OPENGLES)
  Variants<TextureDownsampleGlesPipeline> texture_downsample_gles;
#endif  // IMPELLER_ENABLE_OPENGLES
  // clang-format on
};

namespace {
template <class TypedPipeline>
PipelineRef GetPipeline(const ContentContext* context,
                        Variants<TypedPipeline>& container,
                        ContentContextOptions opts) {
  ContentContextStartupRecorder::RecordUsage(context, container.GetStartupId(),
                                             opts);
  TypedPipeline* pipeline = CreateIfNeeded(context, container, opts);
  if (!pipeline) {
    return raw_ptr<Pipeline<PipelineDescriptor>>();
  }
  return raw_ptr(pipeline->WaitAndGet());
}
}  // namespace

std::optional<ContentContextOptions> ContentContextOptions::FromKey(
    uint64_t key) {
  ContentContextOptions opts;
  opts.is_for_rrect_blur_clear = ((key >> 0) & 1ull) != 0;
  opts.uses_input_attachments = ((key >> 1) & 1ull) != 0;
  opts.has_depth_stencil_attachments = ((key >> 2) & 1ull) != 0;
  opts.depth_write_enabled = ((key >> 3) & 1ull) != 0;
  const uint8_t color_fmt = static_cast<uint8_t>((key >> 8) & 0xFFu);
  const uint8_t prim_type = static_cast<uint8_t>((key >> 16) & 0xFFu);
  const uint8_t stencil = static_cast<uint8_t>((key >> 24) & 0xFFu);
  const uint8_t depth_cmp = static_cast<uint8_t>((key >> 32) & 0xFFu);
  const uint8_t blend = static_cast<uint8_t>((key >> 40) & 0xFFu);
  const uint8_t samples = static_cast<uint8_t>((key >> 48) & 0xFFu);

  if (samples != static_cast<uint8_t>(SampleCount::kCount1) &&
      samples != static_cast<uint8_t>(SampleCount::kCount4)) {
    return std::nullopt;
  }
  if (blend > static_cast<uint8_t>(Entity::kLastPipelineBlendMode)) {
    return std::nullopt;
  }
  if (depth_cmp > static_cast<uint8_t>(CompareFunction::kGreaterEqual)) {
    return std::nullopt;
  }
  if (stencil > static_cast<uint8_t>(StencilMode::kCoverCompareInverted)) {
    return std::nullopt;
  }
  if (prim_type > static_cast<uint8_t>(PrimitiveType::kPoint)) {
    return std::nullopt;
  }
  if (color_fmt == static_cast<uint8_t>(PixelFormat::kUnknown) ||
      color_fmt > static_cast<uint8_t>(PixelFormat::kASTC4x4LDRSRGB)) {
    return std::nullopt;
  }

  opts.color_attachment_pixel_format = static_cast<PixelFormat>(color_fmt);
  opts.primitive_type = static_cast<PrimitiveType>(prim_type);
  opts.stencil_mode = static_cast<StencilMode>(stencil);
  opts.depth_compare = static_cast<CompareFunction>(depth_cmp);
  opts.blend_mode = static_cast<BlendMode>(blend);
  opts.sample_count = static_cast<SampleCount>(samples);
  return opts;
}

void ContentContextOptions::ApplyToPipelineDescriptor(
    PipelineDescriptor& desc) const {
  auto pipeline_blend = blend_mode;
  if (blend_mode > Entity::kLastPipelineBlendMode) {
    VALIDATION_LOG << "Cannot use blend mode " << static_cast<int>(blend_mode)
                   << " as a pipeline blend.";
    pipeline_blend = BlendMode::kSrcOver;
  }

  desc.SetSampleCount(sample_count);
  desc.SetUsesInputAttachments(uses_input_attachments);

  ColorAttachmentDescriptor color0 = *desc.GetColorAttachmentDescriptor(0u);
  // Variants are created from the descriptor of the default variant, so reset
  // everything that only some of the blend modes below set.
  color0.format = color_attachment_pixel_format;
  color0.blending_enabled = true;
  color0.alpha_blend_op = BlendOperation::kAdd;
  color0.color_blend_op = BlendOperation::kAdd;
  color0.write_mask = ColorWriteMaskBits::kAll;

  switch (pipeline_blend) {
    case BlendMode::kClear:
      if (is_for_rrect_blur_clear) {
        color0.alpha_blend_op = BlendOperation::kReverseSubtract;
        color0.color_blend_op = BlendOperation::kReverseSubtract;
        color0.dst_alpha_blend_factor = BlendFactor::kOne;
        color0.dst_color_blend_factor = BlendFactor::kOne;
        color0.src_alpha_blend_factor = BlendFactor::kDestinationColor;
        color0.src_color_blend_factor = BlendFactor::kDestinationColor;
      } else {
        color0.dst_alpha_blend_factor = BlendFactor::kZero;
        color0.dst_color_blend_factor = BlendFactor::kZero;
        color0.src_alpha_blend_factor = BlendFactor::kZero;
        color0.src_color_blend_factor = BlendFactor::kZero;
      }
      break;
    case BlendMode::kSrc:
      color0.blending_enabled = false;
      color0.dst_alpha_blend_factor = BlendFactor::kZero;
      color0.dst_color_blend_factor = BlendFactor::kZero;
      color0.src_alpha_blend_factor = BlendFactor::kOne;
      color0.src_color_blend_factor = BlendFactor::kOne;
      break;
    case BlendMode::kDst:
      color0.dst_alpha_blend_factor = BlendFactor::kOne;
      color0.dst_color_blend_factor = BlendFactor::kOne;
      color0.src_alpha_blend_factor = BlendFactor::kZero;
      color0.src_color_blend_factor = BlendFactor::kZero;
      color0.write_mask = ColorWriteMaskBits::kNone;
      break;
    case BlendMode::kSrcOver:
      color0.dst_alpha_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kOne;
      color0.src_color_blend_factor = BlendFactor::kOne;
      break;
    case BlendMode::kDstOver:
      color0.dst_alpha_blend_factor = BlendFactor::kOne;
      color0.dst_color_blend_factor = BlendFactor::kOne;
      color0.src_alpha_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      break;
    case BlendMode::kSrcIn:
      color0.dst_alpha_blend_factor = BlendFactor::kZero;
      color0.dst_color_blend_factor = BlendFactor::kZero;
      color0.src_alpha_blend_factor = BlendFactor::kDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kDestinationAlpha;
      break;
    case BlendMode::kDstIn:
      color0.dst_alpha_blend_factor = BlendFactor::kSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kZero;
      color0.src_color_blend_factor = BlendFactor::kZero;
      break;
    case BlendMode::kSrcOut:
      color0.dst_alpha_blend_factor = BlendFactor::kZero;
      color0.dst_color_blend_factor = BlendFactor::kZero;
      color0.src_alpha_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      break;
    case BlendMode::kDstOut:
      color0.dst_alpha_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kZero;
      color0.src_color_blend_factor = BlendFactor::kZero;
      break;
    case BlendMode::kSrcATop:
      color0.dst_alpha_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kDestinationAlpha;
      break;
    case BlendMode::kDstATop:
      color0.dst_alpha_blend_factor = BlendFactor::kSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      break;
    case BlendMode::kXor:
      color0.dst_alpha_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kOneMinusSourceAlpha;
      color0.src_alpha_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      color0.src_color_blend_factor = BlendFactor::kOneMinusDestinationAlpha;
      break;
    case BlendMode::kPlus:
      color0.dst_alpha_blend_factor = BlendFactor::kOne;
      color0.dst_color_blend_factor = BlendFactor::kOne;
      color0.src_alpha_blend_factor = BlendFactor::kOne;
      color0.src_color_blend_factor = BlendFactor::kOne;
      break;
    case BlendMode::kModulate:
      color0.dst_alpha_blend_factor = BlendFactor::kSourceAlpha;
      color0.dst_color_blend_factor = BlendFactor::kSourceColor;
      color0.src_alpha_blend_factor = BlendFactor::kZero;
      color0.src_color_blend_factor = BlendFactor::kZero;
      break;
    default:
      FML_UNREACHABLE();
  }
  desc.SetColorAttachmentDescriptor(0u, color0);

  if (!has_depth_stencil_attachments) {
    desc.ClearDepthAttachment();
    desc.ClearStencilAttachments();
  }

  auto maybe_stencil = desc.GetFrontStencilAttachmentDescriptor();
  auto maybe_depth = desc.GetDepthStencilAttachmentDescriptor();
  FML_DCHECK(has_depth_stencil_attachments == maybe_depth.has_value())
      << "Depth attachment doesn't match expected pipeline state. "
         "has_depth_stencil_attachments="
      << has_depth_stencil_attachments;
  FML_DCHECK(has_depth_stencil_attachments == maybe_stencil.has_value())
      << "Stencil attachment doesn't match expected pipeline state. "
         "has_depth_stencil_attachments="
      << has_depth_stencil_attachments;
  if (maybe_stencil.has_value()) {
    StencilAttachmentDescriptor front_stencil = maybe_stencil.value();
    // As with the blend modes, reset the operations that only some of the
    // stencil modes below set.
    front_stencil.stencil_failure = StencilOperation::kKeep;
    front_stencil.depth_stencil_pass = StencilOperation::kKeep;
    StencilAttachmentDescriptor back_stencil = front_stencil;

    switch (stencil_mode) {
      case StencilMode::kIgnore:
        front_stencil.stencil_compare = CompareFunction::kAlways;
        front_stencil.depth_stencil_pass = StencilOperation::kKeep;
        desc.SetStencilAttachmentDescriptors(front_stencil);
        break;
      case StencilMode::kStencilNonZeroFill:
        // The stencil ref should be 0 on commands that use this mode.
        front_stencil.stencil_compare = CompareFunction::kAlways;
        front_stencil.depth_stencil_pass = StencilOperation::kIncrementWrap;
        back_stencil.stencil_compare = CompareFunction::kAlways;
        back_stencil.depth_stencil_pass = StencilOperation::kDecrementWrap;
        desc.SetStencilAttachmentDescriptors(front_stencil, back_stencil);
        break;
      case StencilMode::kStencilEvenOddFill:
        // The stencil ref should be 0 on commands that use this mode.
        front_stencil.stencil_compare = CompareFunction::kEqual;
        front_stencil.depth_stencil_pass = StencilOperation::kIncrementWrap;
        front_stencil.stencil_failure = StencilOperation::kDecrementWrap;
        desc.SetStencilAttachmentDescriptors(front_stencil);
        break;
      case StencilMode::kStencilIncrementAll:
        // The stencil ref should be 0 on commands that use this mode.
        front_stencil.stencil_compare = CompareFunction::kEqual;
        front_stencil.depth_stencil_pass = StencilOperation::kIncrementWrap;
        desc.SetStencilAttachmentDescriptors(front_stencil);
        break;
      case StencilMode::kCoverCompare:
        // The stencil ref should be 0 on commands that use this mode.
        front_stencil.stencil_compare = CompareFunction::kNotEqual;
        front_stencil.depth_stencil_pass =
            StencilOperation::kSetToReferenceValue;
        desc.SetStencilAttachmentDescriptors(front_stencil);
        break;
      case StencilMode::kCoverCompareInverted:
        // The stencil ref should be 0 on commands that use this mode.
        front_stencil.stencil_compare = CompareFunction::kEqual;
        front_stencil.stencil_failure = StencilOperation::kSetToReferenceValue;
        desc.SetStencilAttachmentDescriptors(front_stencil);
        break;
    }
  }
  if (maybe_depth.has_value()) {
    DepthAttachmentDescriptor depth = maybe_depth.value();
    depth.depth_write_enabled = depth_write_enabled;
    depth.depth_compare = depth_compare;
    desc.SetDepthStencilAttachmentDescriptor(depth);
  }

  desc.SetPrimitiveType(primitive_type);
  desc.SetPolygonMode(PolygonMode::kFill);
}

template <typename PipelineT>
static std::unique_ptr<PipelineT> CreateDefaultPipeline(
    const Context& context) {
  auto desc = PipelineT::Builder::MakeDefaultPipelineDescriptor(context);
  if (!desc.has_value()) {
    return nullptr;
  }
  // Apply default ContentContextOptions to the descriptor.
  const auto default_color_format =
      context.GetCapabilities()->GetDefaultColorFormat();
  ContentContextOptions{.sample_count = SampleCount::kCount4,
                        .primitive_type = PrimitiveType::kTriangleStrip,
                        .color_attachment_pixel_format = default_color_format}
      .ApplyToPipelineDescriptor(*desc);
  return std::make_unique<PipelineT>(context, desc);
}

std::unique_ptr<ContentContext::Pipelines>
ContentContext::CreateDefaultPipelines(const Context& context) {
  const bool use_two_wave =
      context.GetBackendType() == Context::BackendType::kOpenGLES;
  return CreatePipelines(context, /*eager_all=*/!use_two_wave, /*manifest=*/{});
}

std::unique_ptr<ContentContext::Pipelines> ContentContext::CreatePipelines(
    const Context& context,
    bool eager_all,
    const std::vector<std::pair<uint16_t, uint64_t>>& manifest,
    bool enqueue_wave2) {
  auto pipelines = std::make_unique<Pipelines>();
  std::vector<StartupPipelineId> registered_order;
  registered_order.reserve(kStartupPipelineCount);

  auto register_pipeline = [&](StartupPipelineId id, auto& variants,
                               const ContentContextOptions& options,
                               std::vector<Scalar> constants = {},
                               bool disable_color_writes = false) {
    const uint16_t raw_id = static_cast<uint16_t>(id);
    variants.Configure(raw_id, options, std::move(constants),
                       disable_color_writes);
    pipelines->by_id[raw_id] = &variants;
    registered_order.push_back(id);
  };

  // A warmed variant is only used if its options match, field for field, the
  // options that the contents using it draw with. Those always start from
  // `OptionsFromPass`, which compares depth with `kGreaterEqual`, and the
  // passes they draw into are only multisampled if offscreen MSAA is supported
  // (see `CreateRenderTarget` in canvas.cc).
  const SampleCount pass_sample_count =
      context.GetCapabilities()->SupportsOffscreenMSAA() ? SampleCount::kCount4
                                                         : SampleCount::kCount1;
  const PixelFormat default_color_format =
      context.GetCapabilities()->GetDefaultColorFormat();
  // For contents that draw triangle lists, such as text and shadows.
  const auto options_triangle = ContentContextOptions{
      .sample_count = pass_sample_count,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangle,
      .color_attachment_pixel_format = default_color_format};
  // For contents that draw triangle strips, which is what rectangle, rounded
  // rectangle, circle, stroke, and convex path geometry produce.
  const auto options_trianglestrip = ContentContextOptions{
      .sample_count = pass_sample_count,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format};
  // The same, for opaque contents. The canvas draws those with `kSrc` instead
  // of `kSrcOver`, and color sources then also write depth (see
  // `Canvas::AddRenderEntityToCurrentPass` and
  // `ColorSourceContents::DrawGeometry`).
  const auto options_opaque_trianglestrip = ContentContextOptions{
      .sample_count = pass_sample_count,
      .blend_mode = BlendMode::kSrc,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format,
      .depth_write_enabled = true};
  // For filters that draw into a subpass without MSAA or depth/stencil.
  const auto options_no_msaa_no_depth_stencil = ContentContextOptions{
      .sample_count = SampleCount::kCount1,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format,
      .has_depth_stencil_attachments = false};
  // The same, for filters that overwrite their subpass with `kSrc`.
  const auto options_no_msaa_no_depth_stencil_src = ContentContextOptions{
      .sample_count = SampleCount::kCount1,
      .blend_mode = BlendMode::kSrc,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format,
      .has_depth_stencil_attachments = false};
  // Framebuffer blends compute the blended color themselves and write it with
  // `kSrc`, see `FramebufferBlendContents`.
  const auto options_framebuffer_blend = ContentContextOptions{
      .sample_count = pass_sample_count,
      .blend_mode = BlendMode::kSrc,
      .depth_compare = CompareFunction::kGreaterEqual,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format,
      .uses_input_attachments = true};
  const auto supports_decal = static_cast<Scalar>(
      context.GetCapabilities()->SupportsDecalSamplerAddressMode());

  // Clips blend with `kDst` so that they never change the color, see
  // `ClipContents::Render`. Every intersect clip that uses the stencil
  // buffer, such as one to a rounded rectangle or a path, ends with this
  // draw, which writes depth outside the clip shape.
  const auto clip_options = ContentContextOptions{
      .sample_count = pass_sample_count,
      .blend_mode = BlendMode::kDst,
      .depth_compare = CompareFunction::kGreaterEqual,
      .stencil_mode = ContentContextOptions::StencilMode::kCoverCompareInverted,
      .primitive_type = PrimitiveType::kTriangleStrip,
      .color_attachment_pixel_format = default_color_format,
      .depth_write_enabled = true};

  // Register metadata for all pipelines in priority order. No shaders or
  // descriptors are compiled during registration.
  register_pipeline(
      StartupPipelineId::kGlyphAtlas, pipelines->glyph_atlas, options_triangle,
      {static_cast<Scalar>(
          context.GetCapabilities()->GetDefaultGlyphAtlasFormat() ==
          PixelFormat::kA8UNormInt)});
  register_pipeline(StartupPipelineId::kSolidFill, pipelines->solid_fill,
                    options_opaque_trianglestrip);
  register_pipeline(StartupPipelineId::kTexture, pipelines->texture,
                    options_trianglestrip);
  register_pipeline(StartupPipelineId::kFastGradient, pipelines->fast_gradient,
                    options_triangle);
  register_pipeline(StartupPipelineId::kCircle, pipelines->circle,
                    options_trianglestrip);
  if (context.GetFlags().use_sdfs) {
    if (context.GetCapabilities()->SupportsSSBO()) {
      register_pipeline(StartupPipelineId::kUberSDFSSBO,
                        pipelines->uber_sdf_ssbo, options_trianglestrip);
    } else {
      register_pipeline(StartupPipelineId::kUberSDF, pipelines->uber_sdf,
                        options_trianglestrip);
    }
    register_pipeline(StartupPipelineId::kComplexRSE, pipelines->complex_rse,
                      options_trianglestrip);
  }

  if (context.GetCapabilities()->SupportsSSBO()) {
    register_pipeline(StartupPipelineId::kLinearGradientSSBOFill,
                      pipelines->linear_gradient_ssbo_fill,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kRadialGradientSSBOFill,
                      pipelines->radial_gradient_ssbo_fill,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientSSBOFill,
                      pipelines->conical_gradient_ssbo_fill,
                      options_trianglestrip, {3.0});
    register_pipeline(StartupPipelineId::kConicalGradientSSBOFillRadial,
                      pipelines->conical_gradient_ssbo_fill_radial,
                      options_trianglestrip, {1.0});
    register_pipeline(StartupPipelineId::kConicalGradientSSBOFillStrip,
                      pipelines->conical_gradient_ssbo_fill_strip,
                      options_trianglestrip, {2.0});
    register_pipeline(StartupPipelineId::kConicalGradientSSBOFillStripAndRadial,
                      pipelines->conical_gradient_ssbo_fill_strip_and_radial,
                      options_trianglestrip, {0.0});
    register_pipeline(StartupPipelineId::kSweepGradientSSBOFill,
                      pipelines->sweep_gradient_ssbo_fill,
                      options_trianglestrip);
  } else {
    register_pipeline(StartupPipelineId::kLinearGradientUniformFill,
                      pipelines->linear_gradient_uniform_fill,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kRadialGradientUniformFill,
                      pipelines->radial_gradient_uniform_fill,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientUniformFill,
                      pipelines->conical_gradient_uniform_fill,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientUniformFillRadial,
                      pipelines->conical_gradient_uniform_fill_radial,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientUniformFillStrip,
                      pipelines->conical_gradient_uniform_fill_strip,
                      options_trianglestrip);
    register_pipeline(
        StartupPipelineId::kConicalGradientUniformFillStripAndRadial,
        pipelines->conical_gradient_uniform_fill_strip_and_radial,
        options_trianglestrip);
    register_pipeline(StartupPipelineId::kSweepGradientUniformFill,
                      pipelines->sweep_gradient_uniform_fill,
                      options_trianglestrip);

    register_pipeline(StartupPipelineId::kLinearGradientFill,
                      pipelines->linear_gradient_fill, options_trianglestrip);
    register_pipeline(StartupPipelineId::kRadialGradientFill,
                      pipelines->radial_gradient_fill, options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientFill,
                      pipelines->conical_gradient_fill, options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientFillRadial,
                      pipelines->conical_gradient_fill_radial,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientFillStrip,
                      pipelines->conical_gradient_fill_strip,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kConicalGradientFillStripAndRadial,
                      pipelines->conical_gradient_fill_strip_and_radial,
                      options_trianglestrip);
    register_pipeline(StartupPipelineId::kSweepGradientFill,
                      pipelines->sweep_gradient_fill, options_trianglestrip);
  }

  register_pipeline(StartupPipelineId::kClip, pipelines->clip, clip_options,
                    /*constants=*/{}, /*disable_color_writes=*/true);
  register_pipeline(StartupPipelineId::kTextureDownsample,
                    pipelines->texture_downsample,
                    options_no_msaa_no_depth_stencil);
  register_pipeline(StartupPipelineId::kTextureDownsampleBounded,
                    pipelines->texture_downsample_bounded,
                    options_no_msaa_no_depth_stencil);
  register_pipeline(StartupPipelineId::kRRectBlur, pipelines->rrect_blur,
                    options_trianglestrip);
  register_pipeline(StartupPipelineId::kRSuperellipseBlur,
                    pipelines->rsuperellipse_blur, options_trianglestrip);
  register_pipeline(StartupPipelineId::kTextureStrictSrc,
                    pipelines->texture_strict_src, options_trianglestrip);
  register_pipeline(StartupPipelineId::kTiledTexture, pipelines->tiled_texture,
                    options_trianglestrip, {supports_decal});
  register_pipeline(StartupPipelineId::kGaussianBlur, pipelines->gaussian_blur,
                    options_no_msaa_no_depth_stencil, {supports_decal});
  register_pipeline(StartupPipelineId::kColorMatrixColorFilter,
                    pipelines->color_matrix_color_filter,
                    options_trianglestrip);
  register_pipeline(StartupPipelineId::kShadowVertices,
                    pipelines->shadow_vertices_, options_triangle);
  register_pipeline(StartupPipelineId::kVerticesUber1,
                    pipelines->vertices_uber_1_, options_triangle,
                    {supports_decal});
  register_pipeline(StartupPipelineId::kVerticesUber2,
                    pipelines->vertices_uber_2_, options_triangle,
                    {supports_decal});
  register_pipeline(StartupPipelineId::kPorterDuffBlend,
                    pipelines->porter_duff_blend, options_trianglestrip,
                    {supports_decal});

  if (context.GetCapabilities()->SupportsFramebufferFetch()) {
    register_pipeline(
        StartupPipelineId::kFramebufferBlendColor,
        pipelines->framebuffer_blend_color, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kColor), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendColorBurn,
        pipelines->framebuffer_blend_colorburn, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kColorBurn), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendColorDodge,
        pipelines->framebuffer_blend_colordodge, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kColorDodge), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendDarken,
        pipelines->framebuffer_blend_darken, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kDarken), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendDifference,
        pipelines->framebuffer_blend_difference, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kDifference), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendExclusion,
        pipelines->framebuffer_blend_exclusion, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kExclusion), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendHardLight,
        pipelines->framebuffer_blend_hardlight, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kHardLight), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendHue,
        pipelines->framebuffer_blend_hue, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kHue), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendLighten,
        pipelines->framebuffer_blend_lighten, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kLighten), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendLuminosity,
        pipelines->framebuffer_blend_luminosity, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kLuminosity), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendMultiply,
        pipelines->framebuffer_blend_multiply, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kMultiply), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendOverlay,
        pipelines->framebuffer_blend_overlay, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kOverlay), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendSaturation,
        pipelines->framebuffer_blend_saturation, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kSaturation), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendScreen,
        pipelines->framebuffer_blend_screen, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kScreen), supports_decal});
    register_pipeline(
        StartupPipelineId::kFramebufferBlendSoftLight,
        pipelines->framebuffer_blend_softlight, options_framebuffer_blend,
        {static_cast<Scalar>(BlendSelectValues::kSoftLight), supports_decal});
  } else {
    register_pipeline(
        StartupPipelineId::kBlendColor, pipelines->blend_color,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kColor), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendColorBurn, pipelines->blend_colorburn,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kColorBurn), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendColorDodge, pipelines->blend_colordodge,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kColorDodge), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendDarken, pipelines->blend_darken,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kDarken), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendDifference, pipelines->blend_difference,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kDifference), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendExclusion, pipelines->blend_exclusion,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kExclusion), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendHardLight, pipelines->blend_hardlight,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kHardLight), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendHue, pipelines->blend_hue,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kHue), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendLighten, pipelines->blend_lighten,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kLighten), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendLuminosity, pipelines->blend_luminosity,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kLuminosity), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendMultiply, pipelines->blend_multiply,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kMultiply), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendOverlay, pipelines->blend_overlay,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kOverlay), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendSaturation, pipelines->blend_saturation,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kSaturation), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendScreen, pipelines->blend_screen,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kScreen), supports_decal});
    register_pipeline(
        StartupPipelineId::kBlendSoftLight, pipelines->blend_softlight,
        options_trianglestrip,
        {static_cast<Scalar>(BlendSelectValues::kSoftLight), supports_decal});
  }

  // Morphology filters only draw into a subpass without MSAA or depth/stencil.
  register_pipeline(StartupPipelineId::kMorphologyFilter,
                    pipelines->morphology_filter,
                    options_no_msaa_no_depth_stencil_src, {supports_decal});
  register_pipeline(StartupPipelineId::kLinearToSrgbFilter,
                    pipelines->linear_to_srgb_filter, options_trianglestrip);
  register_pipeline(StartupPipelineId::kSrgbToLinearFilter,
                    pipelines->srgb_to_linear_filter, options_trianglestrip);
  register_pipeline(StartupPipelineId::kYUVToRGBFilter,
                    pipelines->yuv_to_rgb_filter, options_trianglestrip);

  if (context.GetBackendType() == Context::BackendType::kOpenGLES) {
#if defined(IMPELLER_ENABLE_OPENGLES) && !defined(FML_OS_MACOSX) && \
    !defined(FML_OS_EMSCRIPTEN)
    register_pipeline(StartupPipelineId::kTiledTextureExternal,
                      pipelines->tiled_texture_external, options_trianglestrip);
    register_pipeline(StartupPipelineId::kTiledTextureUvExternal,
                      pipelines->tiled_texture_uv_external,
                      options_trianglestrip);
#endif  // !defined(FML_OS_MACOSX)

#if defined(IMPELLER_ENABLE_OPENGLES)
    register_pipeline(StartupPipelineId::kTextureDownsampleGles,
                      pipelines->texture_downsample_gles,
                      options_no_msaa_no_depth_stencil);
#endif  // IMPELLER_ENABLE_OPENGLES
  }

  if (eager_all) {
    for (StartupPipelineId id : registered_order) {
      GenericVariants* v = pipelines->by_id[static_cast<size_t>(id)];
      if (v && !v->WarmDefaultAsync(context) &&
          id == StartupPipelineId::kClip) {
        return nullptr;
      }
    }
    return pipelines;
  }

  // Priority-ordered eager startup mode (Vulkan):
  // Wave 1 (high priority): enqueue the persisted first-frame pipeline
  // manifest (or the universal Tier-0 first-frame set on cold manifest) at the
  // head of the compile queue so Frame 1 never waits behind unrelated shaders.
  // Wave 2 (normal background priority): immediately enqueue EVERY remaining
  // default pipeline eagerly right behind Wave 1 (never deferred to first use),
  // using bounded background concurrency so all default shaders finish shortly
  // after startup with zero later-frame compile jank.
  auto pipeline_library = context.GetPipelineLibrary();
  size_t warmed = 0u;
  if (!manifest.empty()) {
    for (const auto& [raw_id, opts_key] : manifest) {
      if (raw_id >= kStartupPipelineCount) {
        continue;
      }
      GenericVariants* v = pipelines->by_id[raw_id];
      if (!v) {
        continue;
      }
      std::optional<ContentContextOptions> opts =
          ContentContextOptions::FromKey(opts_key);
      if (!opts.has_value()) {
        continue;
      }
      if (v->WarmVariantAsync(context, *opts)) {
        warmed++;
      }
    }
  }

  if (warmed == 0u) {
    // On Vulkan (4 parallel io.worker threads), order cold-manifest Wave 1
    // longest-compile-time-first (LPT) with kFastGradient swapped in for
    // kTexture (decoded images land Frame 2+, so kTexture sits at the head of
    // Wave 2). On OpenGLES (single serial 1.io compiler), keep the original
    // draw-order-first sequence so kGlyphAtlas + kSolidFill + kClip finish
    // before Draw1 instead of sitting behind kRRectBlur + kFastGradient.
    static constexpr std::array<StartupPipelineId, 6> kVulkanTier0Pipelines = {
        StartupPipelineId::kRRectBlur,  StartupPipelineId::kFastGradient,
        StartupPipelineId::kGlyphAtlas, StartupPipelineId::kCircle,
        StartupPipelineId::kSolidFill,  StartupPipelineId::kClip,
    };
    static constexpr std::array<StartupPipelineId, 6> kGlesTier0Pipelines = {
        StartupPipelineId::kGlyphAtlas, StartupPipelineId::kSolidFill,
        StartupPipelineId::kRRectBlur,  StartupPipelineId::kClip,
        StartupPipelineId::kCircle,     StartupPipelineId::kTexture,
    };
    const auto& tier0 =
        context.GetBackendType() == Context::BackendType::kVulkan
            ? kVulkanTier0Pipelines
            : kGlesTier0Pipelines;
    for (StartupPipelineId id : tier0) {
      GenericVariants* v = pipelines->by_id[static_cast<size_t>(id)];
      if (v && !v->WarmDefaultAsync(context) &&
          id == StartupPipelineId::kClip) {
        return nullptr;
      }
    }
    if (context.GetFlags().use_sdfs) {
      const StartupPipelineId sdf_id =
          context.GetCapabilities()->SupportsSSBO()
              ? StartupPipelineId::kUberSDFSSBO
              : StartupPipelineId::kUberSDF;
      if (GenericVariants* v = pipelines->by_id[static_cast<size_t>(sdf_id)]) {
        v->WarmDefaultAsync(context);
      }
      if (GenericVariants* v =
              pipelines->by_id[static_cast<size_t>(StartupPipelineId::kComplexRSE)]) {
        v->WarmDefaultAsync(context);
      }
    }
  }

  if (!enqueue_wave2) {
    return pipelines;
  }

  // Wave 2: eagerly warm all remaining default pipelines at low background
  // priority immediately behind Wave 1 (zero deferral — Wave 2 drains right
  // after Wave 1 with cold-aware background concurrency so Frame 1 is never
  // starved, while all default shaders still compile eagerly).
  if (pipeline_library) {
    pipeline_library->SetAsyncCompileLowPriority(true);
  }
  fml::ScopedCleanupClosure reset_priority([&pipeline_library]() {
    if (pipeline_library) {
      pipeline_library->SetAsyncCompileLowPriority(false);
    }
  });
  for (StartupPipelineId id : registered_order) {
    GenericVariants* v = pipelines->by_id[static_cast<size_t>(id)];
    if (v && !v->WarmDefaultAsync(context) && id == StartupPipelineId::kClip) {
      return nullptr;
    }
  }

  if (pipeline_library) {
    if (fml::MessageLoop::IsInitializedForCurrentThread()) {
      std::weak_ptr<PipelineLibrary> weak_library = pipeline_library;
      fml::MessageLoopTaskQueues::GetInstance()->RegisterTask(
          fml::MessageLoop::GetCurrentTaskQueueId(),
          [weak_library]() {
            if (auto lib = weak_library.lock()) {
              lib->ReleaseLowPriorityCompiles();
            }
          },
          fml::TimePoint::Now() + fml::TimeDelta::FromMilliseconds(300));
    } else {
      pipeline_library->ReleaseLowPriorityCompiles();
    }
  }

  return pipelines;
}

void ContentContext::WarmDefaultPipelines(const Context& context) {
  if (!context.IsValid()) {
    return;
  }
  TRACE_EVENT0("impeller", "ContentContext::WarmDefaultPipelines");
  // The returned pipelines are discarded right away. The pipelines they
  // requested stay in the context's pipeline library, compiled or in flight,
  // where the ContentContexts created later on find them.
  CreateDefaultPipelines(context);
}

void ContentContext::WarmStartupManifestPipelines(const Context& context) {
  if (!context.IsValid() ||
      (context.GetBackendType() != Context::BackendType::kVulkan &&
       context.GetBackendType() != Context::BackendType::kOpenGLES)) {
    return;
  }
  auto pipeline_library = context.GetPipelineLibrary();
  if (!pipeline_library) {
    return;
  }
  TRACE_EVENT0("impeller", "ContentContext::WarmStartupManifestPipelines");
  const uint64_t fingerprint = ComputeStartupCapsFingerprint(context);
  const auto manifest =
      ParseStartupManifest(pipeline_library->LoadStartupManifest(), fingerprint);
  (void)CreatePipelines(context, /*eager_all=*/false, manifest,
                        /*enqueue_wave2=*/false);
}

ContentContext::ContentContext(
    std::shared_ptr<Context> context,
    std::shared_ptr<TypographerContext> typographer_context,
    std::shared_ptr<RenderTargetAllocator> render_target_allocator)
    : context_(std::move(context)),
      lazy_glyph_atlas_(
          std::make_shared<LazyGlyphAtlas>(std::move(typographer_context))),
      pipelines_(new Pipelines()),
      tessellator_(std::make_shared<Tessellator>(
          context_->GetCapabilities()->Supports32BitPrimitiveIndices())),
      render_target_cache_(render_target_allocator == nullptr
                               ? std::make_shared<RenderTargetCache>(
                                     context_->GetResourceAllocator())
                               : std::move(render_target_allocator)),
      data_host_buffer_(HostBuffer::Create(
          context_->GetResourceAllocator(),
          context_->GetIdleWaiter(),
          context_->GetCapabilities()->GetMinimumUniformAlignment(),
          context_->GetSubmissionTracker())),
      text_shadow_cache_(std::make_unique<TextShadowCache>()) {
  if (!context_ || !context_->IsValid()) {
    return;
  }
  TRACE_EVENT0("impeller", "ContentContext::ContentContext");

  IMPELLER_PIPELINE_VARIANT_WARMING_SCOPE(this);

  // On most backends, indexes and other data can be allocated into the same
  // buffers. However, some backends (namely WebGL) require indexes used in
  // indexed draws to be allocated separately from other data. For those
  // backends, we allocate a separate host buffer just for indexes.
  indexes_host_buffer_ =
      context_->GetCapabilities()->NeedsPartitionedHostBuffer()
          ? HostBuffer::Create(
                context_->GetResourceAllocator(), context_->GetIdleWaiter(),
                context_->GetCapabilities()->GetMinimumUniformAlignment(),
                context_->GetSubmissionTracker())
          : data_host_buffer_;

  const bool use_two_wave =
      context_->GetBackendType() == Context::BackendType::kVulkan ||
      context_->GetBackendType() == Context::BackendType::kOpenGLES;
  if (use_two_wave) {
    startup_caps_fingerprint_ = ComputeStartupCapsFingerprint(*context_);
    if (auto pipeline_library = context_->GetPipelineLibrary()) {
      loaded_manifest_pipelines_ = ParseStartupManifest(
          pipeline_library->LoadStartupManifest(), startup_caps_fingerprint_);
    }
  }

  // Kick off async RenderPass + Android Gralloc HAL warmup BEFORE queuing PSO
  // compiles so Gralloc Binder/dlopen runs immediately on an idle io.worker
  // thread instead of waiting behind pipeline compilation.
  context_->InitializeCommonlyUsedShadersAsync();

  std::unique_ptr<Pipelines> pipelines =
      CreatePipelines(*context_, /*eager_all=*/!use_two_wave,
                      loaded_manifest_pipelines_);
  if (!pipelines) {
    return;
  }
  pipelines_ = std::move(pipelines);

  is_valid_ = true;
}

ContentContext::~ContentContext() {
  IMPELLER_REPORT_PIPELINE_VARIANTS(this, context_);
}

bool ContentContext::IsValid() const {
  return is_valid_;
}

std::shared_ptr<Texture> ContentContext::GetEmptyTexture() const {
  if (empty_texture_) {
    return empty_texture_;
  }
  TextureDescriptor desc;
  desc.storage_mode = StorageMode::kDevicePrivate;
  desc.format = PixelFormat::kR8G8B8A8UNormInt;
  desc.size = ISize{1, 1};
  empty_texture_ = GetContext()->GetResourceAllocator()->CreateTexture(desc);
  if (!empty_texture_) {
    return nullptr;
  }

  std::array<uint8_t, 4> data = Color::BlackTransparent().ToR8G8B8A8();
  std::shared_ptr<CommandBuffer> cmd_buffer =
      GetContext()->CreateCommandBuffer();
  std::shared_ptr<BlitPass> blit_pass = cmd_buffer->CreateBlitPass();
  HostBuffer& data_host_buffer = GetTransientsDataBuffer();
  BufferView buffer_view = data_host_buffer.Emplace(data);
  blit_pass->AddCopy(buffer_view, empty_texture_);

  if (!blit_pass->EncodeCommands() || !GetContext()
                                           ->GetCommandQueue()
                                           ->Submit({std::move(cmd_buffer)})
                                           .ok()) {
    VALIDATION_LOG << "Failed to create empty texture.";
  }
  return empty_texture_;
}

void ContentContext::RecordStartupPipeline(
    uint16_t id,
    const ContentContextOptions& opts) const {
  if (first_frame_presented_ ||
      first_frame_pipelines_.size() >= kMaxStartupManifestEntries) {
    return;
  }
  const uint64_t key = opts.ToKey();
  for (const auto& entry : first_frame_pipelines_) {
    if (entry.first == id && entry.second == key) {
      return;
    }
  }
  first_frame_pipelines_.emplace_back(id, key);
}

void ContentContext::OnFirstFramePresented() const {
  if (first_frame_presented_) {
    return;
  }
  first_frame_presented_ = true;
  if (!context_ ||
      (context_->GetBackendType() != Context::BackendType::kVulkan &&
       context_->GetBackendType() != Context::BackendType::kOpenGLES)) {
    return;
  }
  auto pipeline_library = context_->GetPipelineLibrary();
  if (!pipeline_library) {
    return;
  }
  if (!first_frame_pipelines_.empty() &&
      first_frame_pipelines_ != loaded_manifest_pipelines_) {
    std::vector<uint8_t> encoded = SerializeStartupManifest(
        startup_caps_fingerprint_, first_frame_pipelines_);
    if (!encoded.empty()) {
      pipeline_library->PersistStartupManifest(std::move(encoded));
    }
  }
  if (fml::MessageLoop::IsInitializedForCurrentThread()) {
    // Under surface-independent first frame (SIFF), OnFirstFramePresented()
    // runs when Frame 1 GPU encoding finishes, ~2-12 ms before HWUI's
    // RenderThread DrawFrames + reportDrawFinished completes. Defer releasing
    // Wave-2 background pipeline compiles by 15 ms so io.worker threads never
    // contend with Frame 1 display.
    auto queue_id = fml::MessageLoop::GetCurrentTaskQueueId();
    fml::MessageLoopTaskQueues::GetInstance()->RegisterTask(
        queue_id,
        [weak_lib = std::weak_ptr<PipelineLibrary>(pipeline_library)]() {
          if (auto lib = weak_lib.lock()) {
            lib->ReleaseLowPriorityCompiles();
            lib->PersistCacheToDisk();
          }
        },
        fml::TimePoint::Now() + fml::TimeDelta::FromMilliseconds(15));
  } else {
    pipeline_library->ReleaseLowPriorityCompiles();
    pipeline_library->PersistCacheToDisk();
  }
}

absl::StatusOr<RenderTarget> ContentContext::MakeSubpass(
    std::string_view label,
    ISize texture_size,
    const std::shared_ptr<CommandBuffer>& command_buffer,
    const SubpassCallback& subpass_callback,
    bool msaa_enabled,
    bool depth_stencil_enabled,
    int32_t mip_count,
    bool enable_input_attachments) const {
  const std::shared_ptr<Context>& context = GetContext();
  RenderTarget subpass_target;

  std::optional<RenderTarget::AttachmentConfig> depth_stencil_config =
      depth_stencil_enabled ? RenderTarget::kDefaultStencilAttachmentConfig
                            : std::optional<RenderTarget::AttachmentConfig>();

  if (context->GetCapabilities()->SupportsOffscreenMSAA() && msaa_enabled) {
    subpass_target = GetRenderTargetCache()->CreateOffscreenMSAA(
        /*context=*/*context,
        /*size=*/texture_size,
        /*mip_count=*/mip_count,
        /*label=*/label,
        /*color_attachment_config=*/
        RenderTarget::kDefaultColorAttachmentConfigMSAA,
        /*stencil_attachment_config=*/depth_stencil_config,
        /*existing_color_msaa_texture=*/nullptr,
        /*existing_color_resolve_texture=*/nullptr,
        /*existing_depth_stencil_texture=*/nullptr,
        /*target_pixel_format=*/std::nullopt);
  } else {
    subpass_target = GetRenderTargetCache()->CreateOffscreen(
        *context, texture_size,
        /*mip_count=*/mip_count, label,
        RenderTarget::kDefaultColorAttachmentConfig, depth_stencil_config);
  }
  subpass_target.SetEnableInputAttachments(enable_input_attachments);
  return MakeSubpass(label, subpass_target, command_buffer, subpass_callback);
}

absl::StatusOr<RenderTarget> ContentContext::MakeSubpass(
    std::string_view label,
    const RenderTarget& subpass_target,
    const std::shared_ptr<CommandBuffer>& command_buffer,
    const SubpassCallback& subpass_callback) const {
  const std::shared_ptr<Context>& context = GetContext();

  auto subpass_texture = subpass_target.GetRenderTargetTexture();
  if (!subpass_texture) {
    return absl::Status(absl::StatusCode::kUnknown, "");
  }

  auto sub_renderpass = command_buffer->CreateRenderPass(subpass_target);
  if (!sub_renderpass) {
    return absl::Status(absl::StatusCode::kUnknown, "");
  }
  sub_renderpass->SetLabel(label);

  if (!subpass_callback(*this, *sub_renderpass)) {
    return absl::Status(absl::StatusCode::kUnknown, "");
  }

  if (!sub_renderpass->EncodeCommands()) {
    return absl::Status(absl::StatusCode::kUnknown, "");
  }

  const std::shared_ptr<Texture>& target_texture =
      subpass_target.GetRenderTargetTexture();
  if (target_texture->GetMipCount() > 1) {
    absl::Status mipmap_status =
        AddMipmapGeneration(command_buffer, context, target_texture);
    if (!mipmap_status.ok()) {
      return mipmap_status;
    }
  }

  return subpass_target;
}

Tessellator& ContentContext::GetTessellator() const {
  return *tessellator_;
}

std::shared_ptr<Context> ContentContext::GetContext() const {
  return context_;
}

const Capabilities& ContentContext::GetDeviceCapabilities() const {
  return *context_->GetCapabilities();
}

PipelineRef ContentContext::GetCachedRuntimeEffectPipeline(
    const std::string& unique_entrypoint_name,
    const ContentContextOptions& options,
    const std::function<std::shared_ptr<Pipeline<PipelineDescriptor>>()>&
        create_callback) const {
  RuntimeEffectPipelineKey key{unique_entrypoint_name, options};
  auto it = runtime_effect_pipelines_.find(key);
  if (it == runtime_effect_pipelines_.end()) {
    it = runtime_effect_pipelines_.insert(it, {key, create_callback()});
  }
  return raw_ptr(it->second);
}

void ContentContext::ClearCachedRuntimeEffectPipeline(
    const std::string& unique_entrypoint_name) const {
#ifdef IMPELLER_DEBUG
  // destroying in-use pipleines is a validation error.
  const auto& idle_waiter = GetContext()->GetIdleWaiter();
  if (idle_waiter) {
    idle_waiter->WaitIdle();
  }
#endif  // IMPELLER_DEBUG
  for (auto it = runtime_effect_pipelines_.begin();
       it != runtime_effect_pipelines_.end();) {
    if (it->first.unique_entrypoint_name == unique_entrypoint_name) {
      it = runtime_effect_pipelines_.erase(it);
    } else {
      it++;
    }
  }
}

void ContentContext::ResetTransientsBuffers() {
  data_host_buffer_->Reset();

  // We should only reset the indexes host buffer if it is actually different
  // from the data host buffer. Otherwise we'll end up resetting the same host
  // buffer twice.
  if (data_host_buffer_ != indexes_host_buffer_) {
    indexes_host_buffer_->Reset();
  }
}

void ContentContext::InitializeCommonlyUsedShadersIfNeeded() const {
  GetContext()->InitializeCommonlyUsedShadersIfNeeded();
}

PipelineRef ContentContext::GetFastGradientPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->fast_gradient, opts);
}

PipelineRef ContentContext::GetLinearGradientFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->linear_gradient_fill, opts);
}

PipelineRef ContentContext::GetLinearGradientUniformFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->linear_gradient_uniform_fill, opts);
}

PipelineRef ContentContext::GetRadialGradientUniformFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->radial_gradient_uniform_fill, opts);
}

PipelineRef ContentContext::GetSweepGradientUniformFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->sweep_gradient_uniform_fill, opts);
}

PipelineRef ContentContext::GetLinearGradientSSBOFillPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsSSBO());
  return GetPipeline(this, pipelines_->linear_gradient_ssbo_fill, opts);
}

PipelineRef ContentContext::GetRadialGradientSSBOFillPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsSSBO());
  return GetPipeline(this, pipelines_->radial_gradient_ssbo_fill, opts);
}

PipelineRef ContentContext::GetConicalGradientUniformFillPipeline(
    ContentContextOptions opts,
    ConicalKind kind) const {
  switch (kind) {
    case ConicalKind::kConical:
      return GetPipeline(this, pipelines_->conical_gradient_uniform_fill, opts);
    case ConicalKind::kRadial:
      return GetPipeline(this, pipelines_->conical_gradient_uniform_fill_radial,
                         opts);
    case ConicalKind::kStrip:
      return GetPipeline(this, pipelines_->conical_gradient_uniform_fill_strip,
                         opts);
    case ConicalKind::kStripAndRadial:
      return GetPipeline(
          this, pipelines_->conical_gradient_uniform_fill_strip_and_radial,
          opts);
  }
}

PipelineRef ContentContext::GetConicalGradientSSBOFillPipeline(
    ContentContextOptions opts,
    ConicalKind kind) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsSSBO());
  switch (kind) {
    case ConicalKind::kConical:
      return GetPipeline(this, pipelines_->conical_gradient_ssbo_fill, opts);
    case ConicalKind::kRadial:
      return GetPipeline(this, pipelines_->conical_gradient_ssbo_fill_radial,
                         opts);
    case ConicalKind::kStrip:
      return GetPipeline(this, pipelines_->conical_gradient_ssbo_fill_strip,
                         opts);
    case ConicalKind::kStripAndRadial:
      return GetPipeline(
          this, pipelines_->conical_gradient_ssbo_fill_strip_and_radial, opts);
  }
}

PipelineRef ContentContext::GetSweepGradientSSBOFillPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsSSBO());
  return GetPipeline(this, pipelines_->sweep_gradient_ssbo_fill, opts);
}

PipelineRef ContentContext::GetRadialGradientFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->radial_gradient_fill, opts);
}

PipelineRef ContentContext::GetConicalGradientFillPipeline(
    ContentContextOptions opts,
    ConicalKind kind) const {
  switch (kind) {
    case ConicalKind::kConical:
      return GetPipeline(this, pipelines_->conical_gradient_fill, opts);
    case ConicalKind::kRadial:
      return GetPipeline(this, pipelines_->conical_gradient_fill_radial, opts);
    case ConicalKind::kStrip:
      return GetPipeline(this, pipelines_->conical_gradient_fill_strip, opts);
    case ConicalKind::kStripAndRadial:
      return GetPipeline(
          this, pipelines_->conical_gradient_fill_strip_and_radial, opts);
  }
}

PipelineRef ContentContext::GetRRectBlurPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->rrect_blur, opts);
}

PipelineRef ContentContext::GetRSuperellipseBlurPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->rsuperellipse_blur, opts);
}

PipelineRef ContentContext::GetSweepGradientFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->sweep_gradient_fill, opts);
}

PipelineRef ContentContext::GetSolidFillPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->solid_fill, opts);
}

PipelineRef ContentContext::GetTexturePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->texture, opts);
}

PipelineRef ContentContext::GetTextureStrictSrcPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->texture_strict_src, opts);
}

PipelineRef ContentContext::GetTiledTexturePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->tiled_texture, opts);
}

PipelineRef ContentContext::GetGaussianBlurPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->gaussian_blur, opts);
}

PipelineRef ContentContext::GetMorphologyFilterPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->morphology_filter, opts);
}

PipelineRef ContentContext::GetColorMatrixColorFilterPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->color_matrix_color_filter, opts);
}

PipelineRef ContentContext::GetLinearToSrgbFilterPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->linear_to_srgb_filter, opts);
}

PipelineRef ContentContext::GetSrgbToLinearFilterPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->srgb_to_linear_filter, opts);
}

PipelineRef ContentContext::GetClipPipeline(ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->clip, opts);
}

PipelineRef ContentContext::GetGlyphAtlasPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->glyph_atlas, opts);
}

PipelineRef ContentContext::GetYUVToRGBFilterPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->yuv_to_rgb_filter, opts);
}

PipelineRef ContentContext::GetUberSDFPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->uber_sdf, opts);
}

PipelineRef ContentContext::GetUberSDFSSBOPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->uber_sdf_ssbo, opts);
}

PipelineRef ContentContext::GetComplexRSEPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->complex_rse, opts);
}

PipelineRef ContentContext::GetPorterDuffBlendPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->porter_duff_blend, opts);
}

PipelineRef ContentContext::GetBlendColorPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_color, opts);
}

PipelineRef ContentContext::GetBlendColorBurnPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_colorburn, opts);
}

PipelineRef ContentContext::GetBlendColorDodgePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_colordodge, opts);
}

PipelineRef ContentContext::GetBlendDarkenPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_darken, opts);
}

PipelineRef ContentContext::GetBlendDifferencePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_difference, opts);
}

PipelineRef ContentContext::GetBlendExclusionPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_exclusion, opts);
}

PipelineRef ContentContext::GetBlendHardLightPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_hardlight, opts);
}

PipelineRef ContentContext::GetBlendHuePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_hue, opts);
}

PipelineRef ContentContext::GetBlendLightenPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_lighten, opts);
}

PipelineRef ContentContext::GetBlendLuminosityPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_luminosity, opts);
}

PipelineRef ContentContext::GetBlendMultiplyPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_multiply, opts);
}

PipelineRef ContentContext::GetBlendOverlayPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_overlay, opts);
}

PipelineRef ContentContext::GetBlendSaturationPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_saturation, opts);
}

PipelineRef ContentContext::GetBlendScreenPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_screen, opts);
}

PipelineRef ContentContext::GetBlendSoftLightPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->blend_softlight, opts);
}

PipelineRef ContentContext::GetDownsamplePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->texture_downsample, opts);
}

PipelineRef ContentContext::GetDownsampleBoundedPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->texture_downsample_bounded, opts);
}

PipelineRef ContentContext::GetFramebufferBlendColorPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_color, opts);
}

PipelineRef ContentContext::GetFramebufferBlendColorBurnPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_colorburn, opts);
}

PipelineRef ContentContext::GetFramebufferBlendColorDodgePipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_colordodge, opts);
}

PipelineRef ContentContext::GetFramebufferBlendDarkenPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_darken, opts);
}

PipelineRef ContentContext::GetFramebufferBlendDifferencePipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_difference, opts);
}

PipelineRef ContentContext::GetFramebufferBlendExclusionPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_exclusion, opts);
}

PipelineRef ContentContext::GetFramebufferBlendHardLightPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_hardlight, opts);
}

PipelineRef ContentContext::GetFramebufferBlendHuePipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_hue, opts);
}

PipelineRef ContentContext::GetFramebufferBlendLightenPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_lighten, opts);
}

PipelineRef ContentContext::GetFramebufferBlendLuminosityPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_luminosity, opts);
}

PipelineRef ContentContext::GetFramebufferBlendMultiplyPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_multiply, opts);
}

PipelineRef ContentContext::GetFramebufferBlendOverlayPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_overlay, opts);
}

PipelineRef ContentContext::GetFramebufferBlendSaturationPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_saturation, opts);
}

PipelineRef ContentContext::GetFramebufferBlendScreenPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_screen, opts);
}

PipelineRef ContentContext::GetFramebufferBlendSoftLightPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetDeviceCapabilities().SupportsFramebufferFetch());
  return GetPipeline(this, pipelines_->framebuffer_blend_softlight, opts);
}

PipelineRef ContentContext::GetDrawShadowVerticesPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->shadow_vertices_, opts);
}

PipelineRef ContentContext::GetDrawVerticesUberPipeline(
    BlendMode blend_mode,
    ContentContextOptions opts) const {
  if (blend_mode <= BlendMode::kHardLight) {
    return GetPipeline(this, pipelines_->vertices_uber_1_, opts);
  } else {
    return GetPipeline(this, pipelines_->vertices_uber_2_, opts);
  }
}

PipelineRef ContentContext::GetCirclePipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->circle, opts);
}

#ifdef IMPELLER_ENABLE_OPENGLES

#if !defined(FML_OS_EMSCRIPTEN)
PipelineRef ContentContext::GetTiledTextureUvExternalPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetContext()->GetBackendType() == Context::BackendType::kOpenGLES);
  return GetPipeline(this, pipelines_->tiled_texture_uv_external, opts);
}

PipelineRef ContentContext::GetTiledTextureExternalPipeline(
    ContentContextOptions opts) const {
  FML_DCHECK(GetContext()->GetBackendType() == Context::BackendType::kOpenGLES);
  return GetPipeline(this, pipelines_->tiled_texture_external, opts);
}
#endif

PipelineRef ContentContext::GetDownsampleTextureGlesPipeline(
    ContentContextOptions opts) const {
  return GetPipeline(this, pipelines_->texture_downsample_gles, opts);
}

#endif  // IMPELLER_ENABLE_OPENGLES

void ContentContext::SetTextureCachingEnabled(bool enabled) {
  is_texture_caching_enabled_ = enabled;
  if (!enabled) {
    texture_cache_.clear();
  }
}

std::shared_ptr<Texture> ContentContext::GetCachedTexture(
    const flutter::DlImage* image) const {
  if (!image) {
    return nullptr;
  }
  if (is_texture_caching_enabled_) {
    auto it = texture_cache_.find(image);
    if (it != texture_cache_.end()) {
      return it->second;
    }
  }
  return nullptr;
}

void ContentContext::SetCachedTexture(
    const flutter::DlImage* image,
    const std::shared_ptr<Texture>& texture) const {
  if (!image || !texture) {
    return;
  }
  if (is_texture_caching_enabled_) {
    texture_cache_[image] = texture;
  }
}

void ContentContext::RemoveCachedTexture(const flutter::DlImage* image) const {
  texture_cache_.erase(image);
}

void ContentContext::ClearCachedTextures() const {
  texture_cache_.clear();
}

void ContentContext::ClearRenderTargetCache() const {
  if (render_target_cache_) {
    render_target_cache_->Clear();
  }
}

}  // namespace impeller
