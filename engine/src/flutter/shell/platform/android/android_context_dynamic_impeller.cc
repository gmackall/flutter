// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_context_dynamic_impeller.h"

#include <android/api-level.h>
#include <sys/resource.h>
#include <sys/system_properties.h>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/file.h"
#include "flutter/fml/mapping.h"
#include "flutter/fml/paths.h"
#include "flutter/fml/thread.h"
#include "flutter/fml/trace_event.h"
#include "flutter/impeller/base/validation.h"
#include "flutter/impeller/entity/contents/content_context.h"
#include "shell/platform/android/android_rendering_selector.h"

namespace fs = std::filesystem;

namespace flutter {

namespace {

static const constexpr char* kAndroidHuawei = "android-huawei";

static constexpr const char* kBadSocs[] = {
    // Most Exynos Series SoC. These are SoCs that crash when using AHB imports.
    "exynos7870",  //
    "exynos7880",  //
    "exynos7872",  //
    "exynos7884",  //
    "exynos7885",  //
    "exynos7904",  //
    // Mongoose line.
    "exynos8890",  //
    "exynos8895",  //
    "exynos9609",  //
    "exynos9610",  //
    "exynos9611",  //
    "exynos9810",  //
    // `exynos9820` and `exynos9825` have graphical errors:
    // https://github.com/flutter/flutter/issues/171992.
    "exynos9820",  //
    "exynos9825",  //
    "rk30sdk"      // https://github.com/flutter/flutter/issues/183510
};

static bool IsDeviceEmulator() {
  char property[PROP_VALUE_MAX];

  __system_property_get("ro.hardware", property);
  std::string_view hardware_prop(property);
  if (hardware_prop == "goldfish" || hardware_prop == "ranchu" ||
      hardware_prop == "qemu") {
    return true;
  }

  __system_property_get("ro.product.model", property);
  std::string_view model_prop(property);
  if (model_prop.find("gphone") != std::string::npos) {
    return true;
  }

  if (::access("/dev/qemu_pipe", F_OK) == 0) {
    return true;
  }

  return false;
}

static bool IsKnownBadSOC(std::string_view hardware) {
  // TODO(jonahwilliams): if the list gets too long (> 16), convert
  // to a hash map first.
  for (const auto& board : kBadSocs) {
    if (strcmp(board, hardware.data()) == 0) {
      return true;
    }
  }
  return false;
}

static constexpr const char* kBackendCacheFileName =
    "flutter.impeller.backend.cache";

static std::string BuildBackendCacheKey(
    int api_level,
    const AndroidContext::ContextSettings& settings) {
  char build_fp[PROP_VALUE_MAX] = {};
  char vendor_fp[PROP_VALUE_MAX] = {};
  __system_property_get("ro.build.fingerprint", build_fp);
  __system_property_get("ro.vendor.build.fingerprint", vendor_fp);
  return std::string("v1|") + build_fp + "|" + vendor_fp + "|" +
         std::to_string(api_level) + "|" +
         (settings.impeller_flags.use_sdfs ? "1" : "0") + "|" +
         (settings.enable_surface_control ? "1" : "0") + "|";
}

// Returns std::nullopt on cache miss/mismatch, true if Vulkan was cached,
// false if OpenGLES fallback was cached.
static std::optional<bool> ReadCachedBackendChoice(
    const std::string& cache_key) {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (!cache_dir.is_valid()) {
    return std::nullopt;
  }
  auto mapping =
      fml::FileMapping::CreateReadOnly(cache_dir, kBackendCacheFileName);
  if (!mapping || !mapping->IsValid()) {
    return std::nullopt;
  }
  std::string_view content(reinterpret_cast<const char*>(mapping->GetMapping()),
                           mapping->GetSize());
  if (content == (cache_key + "GLES")) {
    return false;
  }
  if (content == (cache_key + "VK")) {
    return true;
  }
  return std::nullopt;
}

static void WriteBackendCacheChoice(const std::string& cache_key,
                                    bool use_vulkan) {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (!cache_dir.is_valid()) {
    return;
  }
  std::string payload = cache_key + (use_vulkan ? "VK" : "GLES");
  fml::DataMapping mapping(payload);
  fml::WriteAtomically(cache_dir, kBackendCacheFileName, mapping);
}

static std::shared_ptr<AndroidContextVKImpeller>
GetActualRenderingAPIForImpeller(
    int api_level,
    const AndroidContext::ContextSettings& settings) {
  // Compared against the vendor partition's API level. Devices rarely rebuild
  // their vendor partition, so MediaTek devices that launched on API 31 keep
  // reporting it after OS updates. Many of those work with Vulkan, see
  // https://github.com/flutter/flutter/issues/193148. SoCs with known Vulkan
  // defects at this level are blocked by GPU in
  // |impeller::DriverInfoVK::IsKnownBadDriver|.
  constexpr int kMinimumAndroidApiLevelForMediaTekVulkan = 31;

  // have requisite features to support platform views.
  //
  // Even if this check returns true, Impeller may determine it cannot use
  // Vulkan for some other reason, such as a missing required extension or
  // feature. In these cases it will use OpenGLES.
  if (IsDeviceEmulator()) {
    // Avoid using Vulkan on known emulators.
    FML_LOG(INFO) << "Emulator detected, falling back to OpenGLES.";
    return nullptr;
  }

  char property[PROP_VALUE_MAX];
  __system_property_get("ro.com.google.clientidbase", property);
  if (strcmp(property, kAndroidHuawei) == 0) {
    // Avoid using Vulkan on Huawei as AHB imports do not
    // consistently work.
    FML_LOG(INFO) << "Huawei device detected (ro.com.google.clientidbase="
                  << kAndroidHuawei << "), falling back to OpenGLES.";
    return nullptr;
  }

  int vendor_api_level = api_level;
  if (__system_property_get("ro.vendor.build.version.sdk", property) > 0) {
    vendor_api_level = std::atoi(property);
  }

  if (vendor_api_level < kMinimumAndroidApiLevelForMediaTekVulkan &&
      __system_property_find("ro.vendor.mediatek.platform") != nullptr) {
    // Probably MediaTek. Avoid Vulkan if older than
    // kMinimumAndroidApiLevelForMediaTekVulkan to work around crashes when
    // importing AHB.
    __system_property_get("ro.vendor.mediatek.platform", property);
    FML_LOG(INFO) << "MediaTek vendor API level " << vendor_api_level
                  << " is below " << kMinimumAndroidApiLevelForMediaTekVulkan
                  << " (ro.vendor.mediatek.platform=" << property
                  << "), falling back to OpenGLES.";
    return nullptr;
  }

  __system_property_get("ro.product.board", property);
  if (IsKnownBadSOC(property)) {
    FML_LOG(INFO) << "Known bad SoC encountered (ro.product.board=" << property
                  << "), falling back to OpenGLES.";
    return nullptr;
  }

  // Determine if Vulkan is supported by creating a Vulkan context and
  // checking if it is valid.
  impeller::ScopedValidationDisable disable_validation;
  auto vulkan_backend = std::make_shared<AndroidContextVKImpeller>(
      AndroidContext::ContextSettings{
#if FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG
          .enable_validation = settings.enable_validation,
#else
          .enable_validation = false,
#endif  // FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG
          .enable_gpu_tracing = settings.enable_gpu_tracing,
          .enable_surface_control = settings.enable_surface_control,
          .impeller_flags = settings.impeller_flags,
      });
  if (!vulkan_backend->IsValid()) {
    FML_LOG(INFO)
        << "Could not create a Vulkan context, falling back to OpenGLES.";
    return nullptr;
  }
  return vulkan_backend;
}

bool ContextSettingsEqual(const AndroidContext::ContextSettings& a,
                          const AndroidContext::ContextSettings& b) {
  return a.enable_validation == b.enable_validation &&
         a.enable_gpu_tracing == b.enable_gpu_tracing &&
         a.enable_surface_control == b.enable_surface_control &&
         a.impeller_flags.use_sdfs == b.impeller_flags.use_sdfs;
}

struct PrewarmState {
  std::mutex mutex;
  bool started = false;
  bool consumed_or_discarded = false;
  int api_level = 0;
  AndroidContext::ContextSettings settings;
  fml::ManualResetWaitableEvent ready;
  fml::ManualResetWaitableEvent done_with_slot;
  std::shared_ptr<AndroidContextVKImpeller> vk_context;
  std::unique_ptr<impeller::egl::Display> egl_display;
};

PrewarmState& GetPrewarmState() {
  static PrewarmState* state = new PrewarmState();
  return *state;
}

}  // namespace

void AndroidContextDynamicImpeller::PrewarmImpellerContext(
    int api_level,
    const AndroidContext::ContextSettings& settings) {
  PrewarmState& state = GetPrewarmState();
  {
    std::scoped_lock lock(state.mutex);
    if (state.started || state.consumed_or_discarded) {
      return;
    }
    state.started = true;
    state.api_level = api_level;
    state.settings = settings;
  }

  std::thread([api_level, settings]() {
    fml::Thread::SetCurrentThreadName(fml::Thread::ThreadConfig(
        "impeller-prewarm", fml::Thread::ThreadPriority::kRaster));
    fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
    ::setpriority(PRIO_PROCESS, 0, -2);

    TRACE_EVENT0("flutter", "PrewarmImpellerContext");
    const std::string cache_key = BuildBackendCacheKey(api_level, settings);
    const std::optional<bool> cached_vk = ReadCachedBackendChoice(cache_key);
    std::shared_ptr<AndroidContextVKImpeller> vk_ctx;
    if (!cached_vk.has_value() || *cached_vk) {
      vk_ctx = GetActualRenderingAPIForImpeller(api_level, settings);
      const bool use_vulkan = vk_ctx != nullptr;
      if (!cached_vk.has_value() || *cached_vk != use_vulkan) {
        WriteBackendCacheChoice(cache_key, use_vulkan);
      }
      if (vk_ctx && vk_ctx->GetImpellerContext()) {
        auto impeller_ctx = vk_ctx->GetImpellerContext();
        impeller_ctx->InitializeCommonlyUsedShadersAsync();
        impeller::ContentContext::WarmStartupManifestPipelines(*impeller_ctx);
      }
    }
    std::unique_ptr<impeller::egl::Display> egl_disp;
    if (!vk_ctx) {
      TRACE_EVENT0("flutter", "PrewarmEGLDisplay");
      egl_disp = std::make_unique<impeller::egl::Display>();
    }

    PrewarmState& s = GetPrewarmState();
    {
      std::scoped_lock lock(s.mutex);
      if (!s.consumed_or_discarded) {
        s.vk_context = std::move(vk_ctx);
        s.egl_display = std::move(egl_disp);
      }
    }
    s.ready.Signal();

    // Auto-reclaim prewarmed GPU resources if the process was started in the
    // background (e.g. BroadcastReceiver/WorkManager) and never creates a
    // FlutterEngine within 5 seconds.
    if (s.done_with_slot.WaitWithTimeout(fml::TimeDelta::FromSeconds(5))) {
      std::scoped_lock lock(s.mutex);
      if (!s.consumed_or_discarded) {
        s.consumed_or_discarded = true;
        s.vk_context.reset();
        s.egl_display.reset();
      }
    }
  }).detach();
}

void AndroidContextDynamicImpeller::DiscardPrewarmedImpellerContext() {
  PrewarmState& state = GetPrewarmState();
  {
    std::scoped_lock lock(state.mutex);
    state.consumed_or_discarded = true;
    state.vk_context.reset();
    state.egl_display.reset();
  }
  state.done_with_slot.Signal();
}

AndroidContextDynamicImpeller::AndroidContextDynamicImpeller(
    const AndroidContext::ContextSettings& settings,
    std::shared_ptr<fml::BasicTaskRunner> io_task_runner)
    : AndroidContext(AndroidRenderingAPI::kImpellerVulkan),
      settings_(settings),
      io_task_runner_(std::move(io_task_runner)) {}

AndroidContextDynamicImpeller::~AndroidContextDynamicImpeller() = default;

AndroidRenderingAPI AndroidContextDynamicImpeller::RenderingApi() const {
  // Block until the raster thread has chosen a backend. Without this, callers
  // on the platform thread can observe kImpellerAutoselect during startup.
  WaitForSetup();
  if (vk_context_) {
    return AndroidRenderingAPI::kImpellerVulkan;
  }
  if (gl_context_) {
    return AndroidRenderingAPI::kImpellerOpenGLES;
  }
  return AndroidRenderingAPI::kImpellerAutoselect;
}

std::shared_ptr<impeller::Context>
AndroidContextDynamicImpeller::GetImpellerContext() const {
  if (vk_context_) {
    return vk_context_->GetImpellerContext();
  }
  if (gl_context_) {
    return gl_context_->GetImpellerContext();
  }
  return nullptr;
}

std::shared_ptr<AndroidContextGLImpeller>
AndroidContextDynamicImpeller::GetGLContext() const {
  return gl_context_;
}

std::shared_ptr<AndroidContextVKImpeller>
AndroidContextDynamicImpeller::GetVKContext() const {
  return vk_context_;
}

void AndroidContextDynamicImpeller::SetupImpellerContext() {
  if (vk_context_ || gl_context_) {
    return;
  }
  // Recorded before the probe below, which is the slow part and therefore the
  // window in which a re-entrant |WaitForSetup| would deadlock. Wrapped in a
  // DCHECK so this bookkeeping compiles out of release builds along with the
  // assert that consumes it. The store always evaluates to true.
#ifdef FML_DCHECK_IS_ON
  setup_thread_id_.store(std::this_thread::get_id(), std::memory_order_relaxed);
#endif
  std::unique_ptr<impeller::egl::Display> prewarmed_egl_display;
  {
    PrewarmState& state = GetPrewarmState();
    bool should_wait = false;
    {
      std::scoped_lock lock(state.mutex);
      if (state.started && !state.consumed_or_discarded &&
          ContextSettingsEqual(state.settings, settings_)) {
        should_wait = true;
      }
    }
    if (should_wait) {
      TRACE_EVENT0("flutter", "WaitForPrewarmedImpellerContext");
      state.ready.Wait();
      std::scoped_lock lock(state.mutex);
      if (!state.consumed_or_discarded &&
          ContextSettingsEqual(state.settings, settings_)) {
        state.consumed_or_discarded = true;
        vk_context_ = std::move(state.vk_context);
        prewarmed_egl_display = std::move(state.egl_display);
        state.done_with_slot.Signal();
      }
    }
  }

  if (!vk_context_ && !prewarmed_egl_display) {
    const int api_level = android_get_device_api_level();
    const std::string cache_key = BuildBackendCacheKey(api_level, settings_);
    const std::optional<bool> cached_vk = ReadCachedBackendChoice(cache_key);
    if (!cached_vk.has_value() || *cached_vk) {
      vk_context_ = GetActualRenderingAPIForImpeller(api_level, settings_);
      const bool use_vulkan = vk_context_ != nullptr;
      if (!cached_vk.has_value() || *cached_vk != use_vulkan) {
        WriteBackendCacheChoice(cache_key, use_vulkan);
      }
    }
  }
  if (!vk_context_) {
    gl_context_ = std::make_shared<AndroidContextGLImpeller>(
        prewarmed_egl_display ? std::move(prewarmed_egl_display)
                              : std::make_unique<impeller::egl::Display>(),
        settings_.enable_gpu_tracing, settings_.impeller_flags,
        io_task_runner_);
  }
  // The id is only meaningful while setup is in flight. Cleared before the
  // signal so a waiter can never observe a completed setup alongside a stale
  // id and trip the assert in |WaitForSetup| spuriously. After this point the
  // raster thread may freely call |RenderingApi|, which no longer blocks.
#ifdef FML_DCHECK_IS_ON
  setup_thread_id_.store(std::thread::id(), std::memory_order_relaxed);
#endif
  // Publish the backend selection to any thread blocked in |WaitForSetup|.
  setup_complete_.Signal();
}

void AndroidContextDynamicImpeller::StartWarmingDefaultPipelines(
    const fml::RefPtr<fml::TaskRunner>& raster_task_runner) {
  if (gl_context_) {
    gl_context_->StartWarmingDefaultPipelines(raster_task_runner);
  }
}

void AndroidContextDynamicImpeller::WaitForSetup() const {
  // The thread performing setup cannot wait for setup to finish. Compiled out
  // of release builds.
#ifdef FML_DCHECK_IS_ON
  FML_DCHECK(setup_thread_id_.load(std::memory_order_relaxed) !=
             std::this_thread::get_id())
      << "Deadlock: the thread running SetupImpellerContext() called "
         "RenderingApi(), which waits on that same setup. Read GetGLContext() "
         "or GetVKContext() directly from the raster thread instead.";
#endif
  setup_complete_.Wait();
}

}  // namespace flutter
