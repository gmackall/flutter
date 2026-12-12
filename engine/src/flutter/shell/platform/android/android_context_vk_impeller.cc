// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_context_vk_impeller.h"

#include <link.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "flutter/fml/logging.h"
#include "flutter/fml/paths.h"
#include "flutter/impeller/entity/vk/entity_shaders_vk.h"
#include "flutter/impeller/entity/vk/framebuffer_blend_shaders_vk.h"
#include "flutter/impeller/entity/vk/modern_shaders_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/command_pool_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/context_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/descriptor_pool_vk.h"
#include "shell/platform/android/android_rendering_selector.h"
#include "shell/platform/android/context/android_context.h"

namespace flutter {

static bool IsVulkanIcdPath(std::string_view path) {
  if (path.empty() || path.front() != '/' ||
      path.find('|') != std::string_view::npos ||
      path.find('\n') != std::string_view::npos) {
    return false;
  }
  const size_t slash = path.rfind('/');
  const std::string_view base = path.substr(slash + 1);
  constexpr std::string_view kPrefix = "vulkan.";
  constexpr std::string_view kSuffix = ".so";
  return base.size() > kPrefix.size() + kSuffix.size() &&
         base.compare(0, kPrefix.size(), kPrefix) == 0 &&
         base.compare(base.size() - kSuffix.size(), kSuffix.size(), kSuffix) ==
             0;
}

// Captures stat() identity for any currently loaded Vulkan ICD shared library
// (e.g. /vendor/lib64/hw/vulkan.adreno.so) so Play/APEX/in-place driver updates
// invalidate the cached backend decision without loading libvulkan.so.
static bool CaptureVulkanIcdFingerprint(std::string* out) {
  out->clear();
  std::vector<std::string> paths;
  dl_iterate_phdr(
      [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
        if (info && info->dlpi_name && info->dlpi_name[0] != '\0') {
          std::string_view p(info->dlpi_name);
          if (IsVulkanIcdPath(p)) {
            static_cast<std::vector<std::string>*>(data)->emplace_back(p);
          }
        }
        return 0;
      },
      &paths);
  std::sort(paths.begin(), paths.end());
  paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
  constexpr size_t kMaxIcdEntries = 4u;
  if (paths.empty() || paths.size() > kMaxIcdEntries) {
    return false;
  }
  for (const std::string& path : paths) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
      out->clear();
      return false;
    }
    *out += "icd|" + path + "|" +
            std::to_string(static_cast<uint64_t>(st.st_ino)) + "|" +
            std::to_string(static_cast<uint64_t>(st.st_size)) + "|" +
            std::to_string(static_cast<int64_t>(st.st_mtim.tv_sec)) + "|" +
            std::to_string(static_cast<int64_t>(st.st_mtim.tv_nsec)) + "\n";
  }
  return true;
}

static std::shared_ptr<impeller::Context> CreateImpellerContext(
    const fml::RefPtr<fml::NativeLibrary>& vulkan_dylib,
    const AndroidContext::ContextSettings& p_settings,
    bool* is_deterministic_rejection,
    std::string* icd_fingerprint) {
  *is_deterministic_rejection = false;
  icd_fingerprint->clear();
  if (!vulkan_dylib) {
    VALIDATION_LOG << "Could not open the Vulkan dylib.";
    return nullptr;
  }

  std::vector<std::shared_ptr<fml::Mapping>> shader_mappings = {
      std::make_shared<fml::NonOwnedMapping>(impeller_entity_shaders_vk_data,
                                             impeller_entity_shaders_vk_length),
      std::make_shared<fml::NonOwnedMapping>(
          impeller_framebuffer_blend_shaders_vk_data,
          impeller_framebuffer_blend_shaders_vk_length),
      std::make_shared<fml::NonOwnedMapping>(impeller_modern_shaders_vk_data,
                                             impeller_modern_shaders_vk_length),
  };

  auto instance_proc_addr =
      vulkan_dylib->ResolveFunction<PFN_vkGetInstanceProcAddr>(
          "vkGetInstanceProcAddr");

  if (!instance_proc_addr.has_value()) {
    VALIDATION_LOG << "Could not setup Vulkan proc table.";
    return nullptr;
  }

  impeller::ContextVK::Settings settings;
  settings.proc_address_callback = instance_proc_addr.value();
  settings.shader_libraries_data = std::move(shader_mappings);
  settings.cache_directory = fml::paths::GetCachesDirectory();
  settings.enable_validation = p_settings.enable_validation;
  settings.enable_gpu_tracing = p_settings.enable_gpu_tracing;
  settings.enable_surface_control = p_settings.enable_surface_control;
  settings.flags = p_settings.impeller_flags;
  // Android can fall back to OpenGLES, so drivers that are known to have
  // issues with Vulkan are rejected as soon as the physical device is
  // identified, before the (expensive) remainder of Vulkan setup runs.
  auto selection = impeller::ContextVK::SelectDevice(std::move(settings));
  if (!selection.ok()) {
    FML_LOG(INFO) << "Could not select a Vulkan device: "
                  << selection.status().message();
    *is_deterministic_rejection = CaptureVulkanIcdFingerprint(icd_fingerprint);
    return nullptr;
  }
  if (selection->driver_info->IsKnownBadDriver()) {
    FML_LOG(INFO) << "Known bad Vulkan driver encountered.";
    selection->driver_info->DumpToLog();
    *is_deterministic_rejection = CaptureVulkanIcdFingerprint(icd_fingerprint);
    return nullptr;
  }

  auto context = selection->CreateContext();
  if (!context) {
    FML_LOG(INFO)
        << "Could not set up the Vulkan context on the selected device.";
    return nullptr;
  }

  // Pre-warm initial Vulkan descriptor and command pools off-thread while
  // Dart startup runs so early frames avoid synchronous driver pool creation.
  if (auto descriptor_pool_recycler = context->GetDescriptorPoolRecycler()) {
    descriptor_pool_recycler->PrewarmAsync(/*count=*/2u);
  }
  if (auto command_pool_recycler = context->GetCommandPoolRecycler()) {
    command_pool_recycler->PrewarmAsync(
        /*pool_count=*/1u,
        /*buffers_per_pool=*/impeller::CommandPoolVK::kPrewarmCommandBufferCount);
  }

  if (!p_settings.quiet) {
    const char* backend_name =
        p_settings.impeller_flags.use_sdfs ? "VulkanSDF" : "Vulkan";
    if (impeller::CapabilitiesVK::Cast(*context->GetCapabilities())
            .AreValidationsEnabled()) {
      FML_LOG(IMPORTANT) << "Using the Impeller rendering backend ("
                         << backend_name << " with Validation Layers).";
    } else {
      FML_LOG(IMPORTANT) << "Using the Impeller rendering backend ("
                         << backend_name << ").";
    }
  }

  return context;
}

AndroidContextVKImpeller::AndroidContextVKImpeller(
    const AndroidContext::ContextSettings& settings)
    : AndroidContext(AndroidRenderingAPI::kImpellerVulkan),
      vulkan_dylib_(fml::NativeLibrary::Create("libvulkan.so")) {
  auto impeller_context = CreateImpellerContext(
      vulkan_dylib_, settings, &is_deterministic_rejection_,
      &vulkan_icd_fingerprint_);
  is_valid_ = !!impeller_context;
  SetImpellerContext(impeller_context);
}

AndroidContextVKImpeller::~AndroidContextVKImpeller() = default;

bool AndroidContextVKImpeller::IsValid() const {
  return is_valid_;
}

bool AndroidContextVKImpeller::IsDeterministicRejection() const {
  return is_deterministic_rejection_;
}

const std::string& AndroidContextVKImpeller::GetVulkanIcdFingerprint() const {
  return vulkan_icd_fingerprint_;
}

AndroidRenderingAPI AndroidContextVKImpeller::RenderingApi() const {
  return AndroidRenderingAPI::kImpellerVulkan;
}

}  // namespace flutter
