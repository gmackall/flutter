// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/android_context_dynamic_impeller.h"

#include <android/api-level.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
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
#include "flutter/shell/platform/android/android_shell_holder.h"
#include "flutter/shell/version/version.h"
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

static std::shared_ptr<AndroidContextVKImpeller>
GetActualRenderingAPIForImpeller(
    int api_level,
    const AndroidContext::ContextSettings& settings,
    bool* is_deterministic_rejection,
    std::string* icd_fingerprint) {
  *is_deterministic_rejection = false;
  icd_fingerprint->clear();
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
    *is_deterministic_rejection = true;
    return nullptr;
  }

  char property[PROP_VALUE_MAX];
  __system_property_get("ro.com.google.clientidbase", property);
  if (strcmp(property, kAndroidHuawei) == 0) {
    // Avoid using Vulkan on Huawei as AHB imports do not
    // consistently work.
    FML_LOG(INFO) << "Huawei device detected (ro.com.google.clientidbase="
                  << kAndroidHuawei << "), falling back to OpenGLES.";
    *is_deterministic_rejection = true;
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
    *is_deterministic_rejection = true;
    return nullptr;
  }

  __system_property_get("ro.product.board", property);
  if (IsKnownBadSOC(property)) {
    FML_LOG(INFO) << "Known bad SoC encountered (ro.product.board=" << property
                  << "), falling back to OpenGLES.";
    *is_deterministic_rejection = true;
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
    *is_deterministic_rejection = vulkan_backend->IsDeterministicRejection();
    *icd_fingerprint = vulkan_backend->GetVulkanIcdFingerprint();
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

// Reuses the same OS-build-keyed cache file format as Impeller GLES fast-start
// so Vulkan-vs-GLES autoselect probes are skipped on known GLES devices across
// launches and automatically invalidated on any OS/vendor OTA update.
static constexpr const char* kBackendCacheFileName =
    "flutter.impeller.backend.cache";

struct CachedBackendChoice {
  bool use_vulkan = false;
  std::optional<impeller::RuntimeStageBackend> runtime_stage_backend;
};

static void AppendSanitizedField(std::string* out, std::string_view value) {
  for (char c : value) {
    if (c == '|' || c == '\n' || c == '\r') {
      out->push_back('_');
    } else {
      out->push_back(c);
    }
  }
  out->push_back('|');
}

static void AppendSystemPropField(std::string* out, const char* prop_name) {
  char value[PROP_VALUE_MAX] = {};
  const int len = __system_property_get(prop_name, value);
  AppendSanitizedField(
      out, len > 0 ? std::string_view(value, static_cast<size_t>(len))
                   : std::string_view());
}

static std::string BuildBackendCacheKey(
    int api_level,
    const AndroidContext::ContextSettings& settings) {
  std::string key = "v2|";
  const char* engine_version = GetFlutterEngineVersion();
  AppendSanitizedField(&key, engine_version ? engine_version : "");
  AppendSystemPropField(&key, "ro.build.fingerprint");
  AppendSystemPropField(&key, "ro.vendor.build.fingerprint");
  AppendSystemPropField(&key, "ro.gfx.driver.0");
  AppendSystemPropField(&key, "ro.gfx.driver.1");
  key += std::to_string(api_level);
  key += settings.impeller_flags.use_sdfs ? "|1" : "|0";
  key += settings.enable_surface_control ? "|1" : "|0";
#if FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG
  key += settings.enable_validation ? "|1|" : "|0|";
#else
  key += "|0|";
#endif
  return key;
}

template <typename IntT>
static bool ParseExactInt(std::string_view sv, IntT* out) {
  if (sv.empty()) {
    return false;
  }
  const char* begin = sv.data();
  const char* end = begin + sv.size();
  auto [ptr, ec] = std::from_chars(begin, end, *out);
  return ec == std::errc() && ptr == end;
}

static bool VerifyIcdLine(std::string_view line) {
  constexpr std::string_view kPrefix = "icd|";
  if (line.size() <= kPrefix.size() ||
      line.compare(0, kPrefix.size(), kPrefix) != 0) {
    return false;
  }
  line.remove_prefix(kPrefix.size());
  std::string_view parts[5];
  for (int i = 0; i < 4; ++i) {
    const size_t sep = line.find('|');
    if (sep == std::string_view::npos) {
      return false;
    }
    parts[i] = line.substr(0, sep);
    line.remove_prefix(sep + 1);
  }
  if (line.find('|') != std::string_view::npos) {
    return false;
  }
  parts[4] = line;
  if (parts[0].empty() || parts[0].front() != '/') {
    return false;
  }
  uint64_t expected_ino = 0;
  uint64_t expected_size = 0;
  int64_t expected_sec = 0;
  int64_t expected_nsec = 0;
  if (!ParseExactInt(parts[1], &expected_ino) ||
      !ParseExactInt(parts[2], &expected_size) ||
      !ParseExactInt(parts[3], &expected_sec) ||
      !ParseExactInt(parts[4], &expected_nsec)) {
    return false;
  }
  std::string path(parts[0]);
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) {
    return false;
  }
  return static_cast<uint64_t>(st.st_ino) == expected_ino &&
         static_cast<uint64_t>(st.st_size) == expected_size &&
         static_cast<int64_t>(st.st_mtim.tv_sec) == expected_sec &&
         static_cast<int64_t>(st.st_mtim.tv_nsec) == expected_nsec;
}

static std::optional<CachedBackendChoice> ReadCachedBackendChoice(
    const std::string& cache_key) {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (!cache_dir.is_valid()) {
    return std::nullopt;
  }
  auto mapping =
      fml::FileMapping::CreateReadOnly(cache_dir, kBackendCacheFileName);
  if (!mapping || !mapping->IsValid() || mapping->GetSize() > 4096u) {
    return std::nullopt;
  }
  std::string_view content(reinterpret_cast<const char*>(mapping->GetMapping()),
                           mapping->GetSize());
  const size_t nl = content.find('\n');
  if (nl == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view header = content.substr(0, nl);
  std::string_view rest = content.substr(nl + 1);
  if (header == (cache_key + "VK")) {
    return rest.empty()
               ? std::optional<CachedBackendChoice>(CachedBackendChoice{
                     true, impeller::RuntimeStageBackend::kVulkan})
               : std::nullopt;
  }
  CachedBackendChoice choice{false, std::nullopt};
  if (header == (cache_key + "GLES3")) {
    choice.runtime_stage_backend = impeller::RuntimeStageBackend::kOpenGLES3;
  } else if (header == (cache_key + "GLES2")) {
    choice.runtime_stage_backend = impeller::RuntimeStageBackend::kOpenGLES;
  } else if (header != (cache_key + "GLES")) {
    return std::nullopt;
  }
  size_t icd_count = 0;
  constexpr size_t kMaxIcdEntries = 4u;
  while (!rest.empty()) {
    const size_t next_nl = rest.find('\n');
    if (next_nl == std::string_view::npos || ++icd_count > kMaxIcdEntries) {
      return std::nullopt;
    }
    if (!VerifyIcdLine(rest.substr(0, next_nl))) {
      return std::nullopt;
    }
    rest.remove_prefix(next_nl + 1);
  }
  return choice;
}

static void RemoveBackendCacheChoice() {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (cache_dir.is_valid()) {
    ::unlinkat(cache_dir.get(), kBackendCacheFileName, 0);
  }
}

static void WriteBackendCacheChoice(const std::string& cache_key,
                                    impeller::RuntimeStageBackend backend,
                                    const std::string& icd_fingerprint) {
  auto cache_dir = fml::paths::GetCachesDirectory();
  if (!cache_dir.is_valid()) {
    return;
  }
  const char* suffix = nullptr;
  bool is_vulkan = false;
  switch (backend) {
    case impeller::RuntimeStageBackend::kVulkan:
      suffix = "VK\n";
      is_vulkan = true;
      break;
    case impeller::RuntimeStageBackend::kOpenGLES3:
      suffix = "GLES3\n";
      break;
    case impeller::RuntimeStageBackend::kOpenGLES:
      suffix = "GLES2\n";
      break;
    default:
      return;
  }
  // Write via temp file + atomic rename WITHOUT fsync(). This file is a tiny
  // regenerable backend hint; calling fml::WriteAtomically() triggers an f2fs
  // checkpoint (::fsync) that stalls cold startup by 15-25 ms.
  std::string payload = cache_key + suffix;
  if (!is_vulkan) {
    payload += icd_fingerprint;
  }
  static std::atomic<uint64_t> tmp_counter{0};
  const std::string tmp_name =
      std::string(kBackendCacheFileName) + ".tmp." +
      std::to_string(::getpid()) + "." +
      std::to_string(tmp_counter.fetch_add(1, std::memory_order_relaxed));
  const int dir_fd = cache_dir.get();
  const int fd = ::openat(dir_fd, tmp_name.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    return;
  }
  const char* data = payload.data();
  size_t remaining = payload.size();
  bool ok = true;
  while (remaining > 0) {
    const ssize_t written = ::write(fd, data, remaining);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      ok = false;
      break;
    }
    data += written;
    remaining -= static_cast<size_t>(written);
  }
  if (::close(fd) != 0) {
    ok = false;
  }
  if (ok) {
    if (::renameat(dir_fd, tmp_name.c_str(), dir_fd, kBackendCacheFileName) !=
        0) {
      ::unlinkat(dir_fd, tmp_name.c_str(), 0);
    }
  } else {
    ::unlinkat(dir_fd, tmp_name.c_str(), 0);
  }
}

// Bridges prewarmed AndroidContextGLImpeller's IO task runner to Shell's real
// shutdown-safe IO task runner upon adoption, and cancels cleanly if the
// prewarmed context is discarded without ever attaching to a Shell.
class SwappableBasicTaskRunner final : public fml::BasicTaskRunner {
 public:
  explicit SwappableBasicTaskRunner(fml::RefPtr<fml::TaskRunner> initial_runner)
      : initial_runner_(std::move(initial_runner)) {}

  void PostTask(const fml::closure& task) override {
    std::shared_ptr<fml::BasicTaskRunner> delegate;
    fml::RefPtr<fml::TaskRunner> initial;
    {
      std::scoped_lock lock(mutex_);
      if (cancelled_) {
        return;
      }
      delegate = delegate_;
      if (!delegate) {
        initial = initial_runner_;
      }
    }
    if (delegate) {
      delegate->PostTask(task);
    } else if (initial) {
      initial->PostTask(task);
    }
  }

  void SetDelegate(std::shared_ptr<fml::BasicTaskRunner> delegate) {
    std::scoped_lock lock(mutex_);
    delegate_ = std::move(delegate);
    initial_runner_ = nullptr;
  }

  void Cancel() {
    std::scoped_lock lock(mutex_);
    cancelled_ = true;
    delegate_.reset();
    initial_runner_ = nullptr;
  }

 private:
  std::mutex mutex_;
  bool cancelled_ = false;
  fml::RefPtr<fml::TaskRunner> initial_runner_;
  std::shared_ptr<fml::BasicTaskRunner> delegate_;
};

struct PrewarmState {
  std::mutex mutex;
  bool started = false;
  bool consumed_or_discarded = false;
  int api_level = 0;
  AndroidContext::ContextSettings settings;
  fml::ManualResetWaitableEvent ready;
  fml::ManualResetWaitableEvent done_with_slot;
  std::shared_ptr<AndroidContextVKImpeller> vk_context;
  std::shared_ptr<AndroidContextGLImpeller> gl_context;
  std::unique_ptr<impeller::egl::Display> egl_display;
  std::shared_ptr<SwappableBasicTaskRunner> swappable_io_runner;
  // Persists across consumption so early RuntimeStageBackend queries succeed
  // without blocking even for secondary shells with identical settings.
  bool has_early_backend = false;
  impeller::RuntimeStageBackend early_backend =
      impeller::RuntimeStageBackend::kVulkan;
  AndroidContext::ContextSettings early_backend_settings;
};

PrewarmState& GetPrewarmState() {
  static PrewarmState* state = new PrewarmState();
  return *state;
}

void PublishEarlyBackend(const AndroidContext::ContextSettings& settings,
                         impeller::RuntimeStageBackend backend) {
  PrewarmState& state = GetPrewarmState();
  std::scoped_lock lock(state.mutex);
  state.has_early_backend = true;
  state.early_backend = backend;
  state.early_backend_settings = settings;
}

}  // namespace

std::optional<impeller::RuntimeStageBackend>
AndroidContextDynamicImpeller::TryGetEarlyRuntimeStageBackend(
    const AndroidContext::ContextSettings& settings) {
  PrewarmState& state = GetPrewarmState();
  {
    std::scoped_lock lock(state.mutex);
    if (state.has_early_backend &&
        ContextSettingsEqual(state.early_backend_settings, settings)) {
      return state.early_backend;
    }
  }
  const int api_level = android_get_device_api_level();
  const std::string cache_key = BuildBackendCacheKey(api_level, settings);
  if (auto cached = ReadCachedBackendChoice(cache_key);
      cached.has_value() && cached->runtime_stage_backend.has_value()) {
    PublishEarlyBackend(settings, *cached->runtime_stage_backend);
    return *cached->runtime_stage_backend;
  }
  return std::nullopt;
}

void AndroidContextDynamicImpeller::PrewarmImpellerContext(
    int api_level,
    const AndroidContext::ContextSettings& settings,
    fml::RefPtr<fml::TaskRunner> prewarm_io_task_runner,
    std::function<fml::RefPtr<fml::TaskRunner>()>
        lazy_io_task_runner_provider) {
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

  std::thread([api_level, settings,
               prewarm_io_task_runner = std::move(prewarm_io_task_runner),
               lazy_io_task_runner_provider =
                   std::move(lazy_io_task_runner_provider)]() mutable {
    fml::Thread::SetCurrentThreadName(fml::Thread::ThreadConfig(
        "impeller-prewarm", fml::Thread::ThreadPriority::kRaster));
    fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
    if (::setpriority(PRIO_PROCESS, 0, -5) != 0) {
      ::setpriority(PRIO_PROCESS, 0, -2);
    }

    TRACE_EVENT0("flutter", "PrewarmImpellerContext");
    const std::string cache_key = BuildBackendCacheKey(api_level, settings);
    const auto cached = ReadCachedBackendChoice(cache_key);
    if (cached.has_value() && cached->runtime_stage_backend.has_value()) {
      PublishEarlyBackend(settings, *cached->runtime_stage_backend);
    }

    std::optional<impeller::RuntimeStageBackend> backend_to_cache;
    bool deterministic_vk_rejection = false;
    bool cached_gles_failed = false;
    std::string icd_fingerprint;
    std::shared_ptr<AndroidContextVKImpeller> vk_ctx;
    auto probe_vulkan = [&]() {
      vk_ctx = GetActualRenderingAPIForImpeller(
          api_level, settings, &deterministic_vk_rejection, &icd_fingerprint);
      if (vk_ctx) {
        PublishEarlyBackend(settings, impeller::RuntimeStageBackend::kVulkan);
        if (!cached.has_value() || !cached->use_vulkan || cached_gles_failed) {
          backend_to_cache = impeller::RuntimeStageBackend::kVulkan;
        }
      }
    };
    const bool used_cached_gles = cached.has_value() && !cached->use_vulkan;
    if (!used_cached_gles) {
      probe_vulkan();
    }

    std::shared_ptr<AndroidContextGLImpeller> gl_ctx;
    std::unique_ptr<impeller::egl::Display> egl_disp;
    std::shared_ptr<SwappableBasicTaskRunner> swappable_io_runner;
    auto try_prewarm_gl = [&]() {
      TRACE_EVENT0("flutter", "PrewarmGLImpellerContext");
      auto display = std::make_unique<impeller::egl::Display>();
      if (display && display->IsValid() && !prewarm_io_task_runner &&
          lazy_io_task_runner_provider) {
        prewarm_io_task_runner = lazy_io_task_runner_provider();
      }
      if (display && display->IsValid() && prewarm_io_task_runner) {
        swappable_io_runner =
            std::make_shared<SwappableBasicTaskRunner>(prewarm_io_task_runner);
        auto candidate_gl = std::make_shared<AndroidContextGLImpeller>(
            std::move(display), settings.enable_gpu_tracing,
            settings.impeller_flags, swappable_io_runner);
        if (candidate_gl && candidate_gl->IsValid() &&
            candidate_gl->GetImpellerContext()) {
          const auto actual_backend =
              candidate_gl->GetImpellerContext()->GetRuntimeStageBackend();
          PublishEarlyBackend(settings, actual_backend);
          if (deterministic_vk_rejection && !cached_gles_failed) {
            backend_to_cache = actual_backend;
          }
          gl_ctx = std::move(candidate_gl);
        } else {
          swappable_io_runner->Cancel();
          swappable_io_runner.reset();
        }
      } else {
        egl_disp = std::move(display);
      }
    };
    if (!vk_ctx) {
      try_prewarm_gl();
      if (used_cached_gles && !gl_ctx && (!egl_disp || !egl_disp->IsValid())) {
        // Self-heal stale/broken cached GLES selection via live probe.
        cached_gles_failed = true;
        RemoveBackendCacheChoice();
        egl_disp.reset();
        probe_vulkan();
        if (!vk_ctx) {
          try_prewarm_gl();
        }
      }
    }

    std::shared_ptr<AndroidContextVKImpeller> vk_ctx_to_warm;
    std::shared_ptr<impeller::Context> impeller_ctx_to_warm;
    PrewarmState& s = GetPrewarmState();
    {
      std::scoped_lock lock(s.mutex);
      if (!s.consumed_or_discarded) {
        if (vk_ctx) {
          vk_ctx_to_warm = vk_ctx;
          impeller_ctx_to_warm = vk_ctx->GetImpellerContext();
        }
        s.vk_context = std::move(vk_ctx);
        s.gl_context = std::move(gl_ctx);
        s.egl_display = std::move(egl_disp);
        s.swappable_io_runner = std::move(swappable_io_runner);
      } else if (swappable_io_runner) {
        swappable_io_runner->Cancel();
      }
    }
    s.ready.Signal();

    if (impeller_ctx_to_warm) {
      impeller_ctx_to_warm->InitializeCommonlyUsedShadersAsync();
      impeller::ContentContext::WarmStartupManifestPipelines(
          *impeller_ctx_to_warm);
      impeller_ctx_to_warm.reset();
    }
    vk_ctx_to_warm.reset();

    if (backend_to_cache.has_value()) {
      fml::RequestAffinity(fml::CpuAffinity::kEfficiency);
      ::setpriority(PRIO_PROCESS, 0, 10);
      WriteBackendCacheChoice(cache_key, *backend_to_cache, icd_fingerprint);
    }

    // Auto-reclaim prewarmed GPU resources & ThreadHost if the process was
    // started in the background (e.g. BroadcastReceiver/WorkManager) and never
    // creates a FlutterEngine within 5 seconds.
    if (s.done_with_slot.WaitWithTimeout(fml::TimeDelta::FromSeconds(5))) {
      std::shared_ptr<AndroidContextVKImpeller> reclaim_vk;
      std::shared_ptr<AndroidContextGLImpeller> reclaim_gl;
      std::unique_ptr<impeller::egl::Display> reclaim_egl;
      std::shared_ptr<SwappableBasicTaskRunner> reclaim_runner;
      {
        std::scoped_lock lock(s.mutex);
        if (!s.consumed_or_discarded) {
          s.consumed_or_discarded = true;
          reclaim_vk = std::move(s.vk_context);
          reclaim_gl = std::move(s.gl_context);
          reclaim_egl = std::move(s.egl_display);
          reclaim_runner = std::move(s.swappable_io_runner);
        }
      }
      if (reclaim_runner) {
        reclaim_runner->Cancel();
      }
      reclaim_vk.reset();
      reclaim_gl.reset();
      reclaim_egl.reset();
      AndroidShellHolder::DiscardPrewarmedThreadHost();
    }
  }).detach();
}

void AndroidContextDynamicImpeller::DiscardPrewarmedImpellerContext() {
  PrewarmState& state = GetPrewarmState();
  std::shared_ptr<SwappableBasicTaskRunner> runner;
  {
    std::scoped_lock lock(state.mutex);
    state.consumed_or_discarded = true;
    state.vk_context.reset();
    state.gl_context.reset();
    state.egl_display.reset();
    runner = std::move(state.swappable_io_runner);
  }
  if (runner) {
    runner->Cancel();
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
    std::shared_ptr<AndroidContextVKImpeller> discard_vk;
    std::shared_ptr<AndroidContextGLImpeller> discard_gl;
    std::unique_ptr<impeller::egl::Display> discard_egl;
    std::shared_ptr<SwappableBasicTaskRunner> discard_runner;
    {
      std::scoped_lock lock(state.mutex);
      if (state.started && !state.consumed_or_discarded &&
          ContextSettingsEqual(state.settings, settings_)) {
        should_wait = true;
      } else if (!state.consumed_or_discarded) {
        // Claim the one-shot slot even when SetupImpellerContext() arrives
        // before PrewarmImpellerContext() starts (or with mismatched settings),
        // preventing a late ghost duplicate GPU context from racing 1.raster.
        state.consumed_or_discarded = true;
        discard_vk = std::move(state.vk_context);
        discard_gl = std::move(state.gl_context);
        discard_egl = std::move(state.egl_display);
        discard_runner = std::move(state.swappable_io_runner);
        state.done_with_slot.Signal();
      }
    }
    if (discard_runner) {
      discard_runner->Cancel();
    }
    discard_vk.reset();
    discard_gl.reset();
    discard_egl.reset();
    if (should_wait) {
      TRACE_EVENT0("flutter", "WaitForPrewarmedImpellerContext");
      state.ready.Wait();
      std::shared_ptr<SwappableBasicTaskRunner> swappable_runner;
      {
        std::scoped_lock lock(state.mutex);
        if (!state.consumed_or_discarded &&
            ContextSettingsEqual(state.settings, settings_)) {
          state.consumed_or_discarded = true;
          vk_context_ = std::move(state.vk_context);
          gl_context_ = std::move(state.gl_context);
          prewarmed_egl_display = std::move(state.egl_display);
          swappable_runner = std::move(state.swappable_io_runner);
          state.done_with_slot.Signal();
        }
      }
      if (swappable_runner) {
        swappable_runner->SetDelegate(io_task_runner_);
      }
    }
  }

  bool deterministic_vk_rejection = false;
  bool cached_gles_failed = false;
  std::string icd_fingerprint;
  if (!vk_context_ && !gl_context_ && !prewarmed_egl_display) {
    const int api_level = android_get_device_api_level();
    const std::string cache_key = BuildBackendCacheKey(api_level, settings_);
    const auto cached = ReadCachedBackendChoice(cache_key);
    auto run_live_probe = [&]() {
      vk_context_ = GetActualRenderingAPIForImpeller(
          api_level, settings_, &deterministic_vk_rejection, &icd_fingerprint);
      if (vk_context_) {
        PublishEarlyBackend(settings_, impeller::RuntimeStageBackend::kVulkan);
        if (!cached.has_value() || !cached->use_vulkan || cached_gles_failed) {
          WriteBackendCacheChoice(cache_key,
                                  impeller::RuntimeStageBackend::kVulkan, "");
        }
      }
    };
    if (cached.has_value() && !cached->use_vulkan) {
      gl_context_ = std::make_shared<AndroidContextGLImpeller>(
          std::make_unique<impeller::egl::Display>(),
          settings_.enable_gpu_tracing, settings_.impeller_flags,
          io_task_runner_);
      if (gl_context_ && gl_context_->IsValid() &&
          gl_context_->GetImpellerContext()) {
        PublishEarlyBackend(
            settings_,
            gl_context_->GetImpellerContext()->GetRuntimeStageBackend());
      } else {
        // Self-heal stale/broken cached GLES selection via live probe.
        cached_gles_failed = true;
        RemoveBackendCacheChoice();
        gl_context_.reset();
        run_live_probe();
      }
    } else {
      run_live_probe();
    }
  }
  if (!vk_context_ && !gl_context_) {
    gl_context_ = std::make_shared<AndroidContextGLImpeller>(
        prewarmed_egl_display ? std::move(prewarmed_egl_display)
                              : std::make_unique<impeller::egl::Display>(),
        settings_.enable_gpu_tracing, settings_.impeller_flags,
        io_task_runner_);
    if (gl_context_ && gl_context_->IsValid() &&
        gl_context_->GetImpellerContext()) {
      const int api_level = android_get_device_api_level();
      const auto actual_backend =
          gl_context_->GetImpellerContext()->GetRuntimeStageBackend();
      PublishEarlyBackend(settings_, actual_backend);
      if (deterministic_vk_rejection && !cached_gles_failed) {
        WriteBackendCacheChoice(BuildBackendCacheKey(api_level, settings_),
                                actual_backend, icd_fingerprint);
      }
    }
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
