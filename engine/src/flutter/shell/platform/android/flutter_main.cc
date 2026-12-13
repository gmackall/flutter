// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <android/log.h>
#include <android/trace.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/system_properties.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "common/settings.h"
#include "flutter/fml/command_line.h"
#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/file.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/platform/android/jni_util.h"
#include "flutter/fml/platform/android/paths_android.h"
#include "flutter/fml/trace_event.h"
#include "flutter/lib/ui/plugins/callback_cache.h"
#include "flutter/runtime/dart_isolate.h"
#include "flutter/runtime/dart_snapshot.h"
#include "flutter/runtime/dart_vm.h"
#include "flutter/runtime/dart_vm_lifecycle.h"
#include "flutter/shell/common/shell.h"
#include "flutter/shell/common/switches.h"
#include "flutter/shell/platform/android/android_context_dynamic_impeller.h"
#include "flutter/shell/platform/android/android_context_vk_impeller.h"
#include "flutter/shell/platform/android/android_rendering_selector.h"
#include "flutter/shell/platform/android/android_shell_holder.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/flutter_main.h"
#include "flutter/shell/platform/android/platform_view_android.h"
#include "impeller/base/validation.h"
#include "impeller/toolkit/android/proc_table.h"
#include "txt/platform.h"

namespace flutter {

constexpr int kMinimumAndroidApiLevelForImpeller = 29;

extern "C" {
#if FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG
// Used for debugging dart:* sources.
extern const uint8_t kPlatformStrongDill[];
extern const intptr_t kPlatformStrongDillSize;
#endif
}

namespace {

#if !FLUTTER_RELEASE
fml::jni::ScopedJavaGlobalRef<jclass>* g_flutter_jni_class = nullptr;
#endif

// Workaround for crashes in Vivante GL driver on Android.
//
// See:
//   * https://github.com/flutter/flutter/issues/167850
//   * http://crbug.com/141785
#ifdef FML_OS_ANDROID
bool IsVivante() {
  char product_model[PROP_VALUE_MAX];
  __system_property_get("ro.hardware.egl", product_model);
  return strcmp(product_model, "VIVANTE") == 0;
}
#else
bool IsVivante() {
  return false;
}
#endif  // FML_OS_ANDROID

}  // anonymous namespace

FlutterMain::FlutterMain(const flutter::Settings& settings,
                         flutter::AndroidRenderingAPI android_rendering_api)
    : settings_(settings), android_rendering_api_(android_rendering_api) {}

FlutterMain::~FlutterMain() = default;

static std::mutex g_flutter_main_mutex;
static std::unique_ptr<FlutterMain> g_flutter_main;

FlutterMain& FlutterMain::Get() {
  std::scoped_lock lock(g_flutter_main_mutex);
  FML_CHECK(g_flutter_main) << "ensureInitializationComplete must have already "
                               "been called.";
  return *g_flutter_main;
}

const flutter::Settings& FlutterMain::GetSettings() const {
  return settings_;
}

flutter::AndroidRenderingAPI FlutterMain::GetAndroidRenderingAPI() {
  return android_rendering_api_;
}

void FlutterMain::Init(JNIEnv* env,
                       jclass clazz,
                       jobject context,
                       jobjectArray jargs,
                       jstring kernelPath,
                       jstring appStoragePath,
                       jstring engineCachesPath,
                       jlong initTimeMillis,
                       jint api_level) {
  std::vector<std::string> args;
  args.push_back("flutter");
  for (auto& arg : fml::jni::StringArrayToVector(env, jargs)) {
    args.push_back(std::move(arg));
  }
  auto command_line = fml::CommandLineFromIterators(args.begin(), args.end());

  auto settings = SettingsFromCommandLine(command_line, true);

  // Overlap Dart isolate creation and initial setup with Android Activity/View
  // creation on 1.ui, then merge onto the platform thread before main() runs
  // so all user Dart/FFI/JNI code remains platform-thread affine.
  if (!command_line.HasOption(
          FlagForSwitch(Switch::kMergedPlatformUiThread)) &&
      !command_line.HasOption(
          FlagForSwitch(Switch::kDisableMergedPlatformUiThread))) {
    settings.merged_platform_ui_thread =
        Settings::MergedPlatformUIThread::kMergeAfterLaunch;
  }

  // Turn systracing on if ATrace_isEnabled is true and the user did not already
  // request systracing. Call ::ATrace_isEnabled() directly via libandroid.so
  // (API 23+, minSdk >= 24) rather than waking impeller::android::GetProcTable().
  if (!settings.trace_systrace) {
    settings.trace_systrace = ::ATrace_isEnabled();
    if (settings.trace_systrace) {
      __android_log_print(
          ANDROID_LOG_INFO, "Flutter",
          "ATrace was enabled at startup. Flutter and Dart "
          "tracing will be forwarded to systrace and will not show up in "
          "Dart DevTools.");
    }
  }
  // The API level must be provided from java, as the NDK function
  // android_get_device_api_level() is only available on API 24 and greater, and
  // Flutter still supports 21, 22, and 23.

  AndroidRenderingAPI android_rendering_api =
      SelectedRenderingAPI(settings, api_level);

  settings.warn_on_impeller_opt_out = true;
#if !SLIMPELLER
  switch (android_rendering_api) {
    case AndroidRenderingAPI::kSoftware:
    case AndroidRenderingAPI::kSkiaOpenGLES:
      settings.enable_impeller = false;
      break;
    case AndroidRenderingAPI::kImpellerOpenGLES:
    case AndroidRenderingAPI::kImpellerVulkan:
    case AndroidRenderingAPI::kImpellerAutoselect:
      settings.enable_impeller = true;
      break;
  }
#endif  // !SLIMPELLER

#if FLUTTER_RELEASE
  // On most platforms the timeline is always disabled in release mode.
  // On Android, enable it in release mode only when using systrace.
  settings.enable_timeline_event_handler = settings.trace_systrace;
#endif  // FLUTTER_RELEASE

  // Restore the callback cache.
  // TODO(chinmaygarde): Route all cache file access through FML and remove this
  // setter.
  flutter::DartCallbackCache::SetCachePath(
      fml::jni::JavaStringToString(env, appStoragePath));

  fml::paths::InitializeAndroidCachesPath(
      fml::jni::JavaStringToString(env, engineCachesPath));
  // DartCallbackCache loads lazily on first lookup and is warmed off-main in
  // FlutterMain::PrewarmEngine().

  if (!flutter::DartVM::IsRunningPrecompiledCode() && kernelPath) {
    // Check to see if the appropriate kernel files are present and configure
    // settings accordingly.
    auto application_kernel_path =
        fml::jni::JavaStringToString(env, kernelPath);

    if (fml::IsFile(application_kernel_path)) {
      settings.application_kernel_asset = application_kernel_path;
    }
  }

  settings.task_observer_add = [](intptr_t key, const fml::closure& callback) {
    fml::TaskQueueId queue_id = fml::MessageLoop::GetCurrentTaskQueueId();
    fml::MessageLoopTaskQueues::GetInstance()->AddTaskObserver(queue_id, key,
                                                               callback);
    return queue_id;
  };

  settings.task_observer_remove = [](fml::TaskQueueId queue_id, intptr_t key) {
    fml::MessageLoopTaskQueues::GetInstance()->RemoveTaskObserver(queue_id,
                                                                  key);
  };

  settings.log_message_callback = [](const std::string& tag,
                                     const std::string& message) {
    __android_log_print(ANDROID_LOG_INFO, tag.c_str(), "%.*s",
                        static_cast<int>(message.size()), message.c_str());
  };

  settings.enable_platform_isolates = true;

#if FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG
  // There are no ownership concerns here as all mappings are owned by the
  // embedder and not the engine.
  auto make_mapping_callback = [](const uint8_t* mapping, size_t size) {
    return [mapping, size]() {
      return std::make_unique<fml::NonOwnedMapping>(mapping, size);
    };
  };

  settings.dart_library_sources_kernel =
      make_mapping_callback(kPlatformStrongDill, kPlatformStrongDillSize);
#endif  // FLUTTER_RUNTIME_MODE == FLUTTER_RUNTIME_MODE_DEBUG

  {
    std::scoped_lock lock(g_flutter_main_mutex);
    if (g_flutter_main) {
      // Re-initialization (e.g. non-default CLI args arrived after background
      // init): invalidate any prewarmed GPU context or ThreadHost built for
      // earlier flags.
      AndroidContextDynamicImpeller::DiscardPrewarmedImpellerContext();
      AndroidShellHolder::DiscardPrewarmedThreadHost();
    }
    g_flutter_main.reset(new FlutterMain(settings, android_rendering_api));
#if !FLUTTER_RELEASE
    g_flutter_main->SetupDartVMServiceUriCallback(env);
#endif
  }
}

void FlutterMain::PrewarmEngine(JNIEnv* env, jclass clazz, jint api_level) {
  static std::atomic<bool> prewarm_started{false};
  if (prewarm_started.exchange(true)) {
    return;
  }

  flutter::Settings settings;
  flutter::AndroidRenderingAPI rendering_api;
  {
    std::scoped_lock lock(g_flutter_main_mutex);
    if (!g_flutter_main) {
      return;
    }
    settings = g_flutter_main->GetSettings();
    rendering_api = g_flutter_main->GetAndroidRenderingAPI();
  }

  // Reserve the ThreadHost slot synchronously before returning to Java
  // initTask so AndroidShellHolder on the main thread cannot race ahead and
  // silently downgrade kMergeAfterLaunch -> kEnabled while the prewarm thread
  // is still starting.
  uint64_t thread_mask = ThreadHost::Type::kRaster | ThreadHost::Type::kIo;
  if (settings.merged_platform_ui_thread !=
      Settings::MergedPlatformUIThread::kEnabled) {
    thread_mask |= ThreadHost::Type::kUi;
  }
  AndroidShellHolder::ReservePrewarmedThreadHost(thread_mask);

  struct PrewarmArgs {
    flutter::Settings settings;
    flutter::AndroidRenderingAPI rendering_api;
    uint64_t thread_mask;
    jint api_level;
  };
  auto* args = new PrewarmArgs{
      std::move(settings),
      rendering_api,
      thread_mask,
      api_level,
  };

  pthread_t thread;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  int rc = pthread_create(
      &thread, &attr,
      [](void* raw) -> void* {
        std::unique_ptr<PrewarmArgs> args(static_cast<PrewarmArgs*>(raw));
        ::pthread_setname_np(::pthread_self(), "flutter-prewarm");
        ::setpriority(PRIO_PROCESS, 0, -8);

        TRACE_EVENT0("flutter", "FlutterMain::PrewarmEngine");

        // 1. Pre-create ThreadHost first before GPU driver dlopen() contention.
        fml::RefPtr<fml::TaskRunner> prewarm_io_runner;
        auto prewarmed_host =
            AndroidShellHolder::PrewarmThreadHost(args->thread_mask);
        if (prewarmed_host && prewarmed_host->io_thread) {
          prewarm_io_runner = prewarmed_host->io_thread->GetTaskRunner();
        }

        // 2. Resolve AOT snapshots (single-flight cached dlopen of libapp.so)
        //    before Vulkan/EGL driver loading to avoid g_dl_mutex contention.
        auto [vm_snapshot, isolate_snapshot] =
            DartSnapshot::VMAndIsolateSnapshotsFromSettings(args->settings);

        // 3. Kick off Impeller context pre-creation while holding
        //    urgent-display priority, then lower this thread to nice -1 so
        //    main (-10), impeller-prewarm (-5), and 1.ui (-4) retain priority.
        if (args->rendering_api == AndroidRenderingAPI::kImpellerAutoselect) {
          AndroidContextDynamicImpeller::PrewarmImpellerContext(
              args->api_level,
              PlatformViewAndroid::CreateContextSettings(args->settings,
                                                         args->api_level),
              std::move(prewarm_io_runner));
        }
        ::setpriority(PRIO_PROCESS, 0, -1);

        // 4. Overlap SkGraphics/SkCodecs/ICU init, DartVM creation, and AOT
        //    root isolate deserialization with GPU init and Activity setup.
        Shell::PrewarmGlobalInitialization(args->settings);

        std::optional<DartVMRef> vm;
        if (args->settings.leak_vm) {
          vm.emplace(DartVMRef::Create(args->settings, std::move(vm_snapshot),
                                       std::move(isolate_snapshot)));
        }

#if FLUTTER_RELEASE
        if (vm.has_value() && *vm &&
            flutter::DartVM::IsRunningPrecompiledCode()) {
          // Only pin away from efficiency cores when >2 faster cores exist so
          // 2+6 SoCs (e.g. SM6375) avoid starving main, RenderThread, and GPU.
          const auto eff_count = fml::EfficiencyCoreCount();
          const auto total_cpus = std::thread::hardware_concurrency();
          if (!eff_count.has_value() || total_cpus <= eff_count.value() ||
              (total_cpus - eff_count.value()) > 2u) {
            fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
          }
          DartIsolate::PrewarmRootIsolate(std::move(*vm));
        }
#endif

        ::setpriority(PRIO_PROCESS, 0, 10);
        flutter::DartCallbackCache::LoadCacheFromDisk();
        return nullptr;
      },
      args);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    delete args;
    AndroidShellHolder::DiscardPrewarmedThreadHost();
  }
}

void FlutterMain::SetupDartVMServiceUriCallback(JNIEnv* env) {
#if !FLUTTER_RELEASE
  g_flutter_jni_class = new fml::jni::ScopedJavaGlobalRef<jclass>(
      env, env->FindClass("io/flutter/embedding/engine/FlutterJNI"));
  if (g_flutter_jni_class->is_null()) {
    return;
  }
  jfieldID uri_field = env->GetStaticFieldID(
      g_flutter_jni_class->obj(), "vmServiceUri", "Ljava/lang/String;");
  if (uri_field == nullptr) {
    return;
  }

  auto set_uri = [env, uri_field](const std::string& uri) {
    fml::jni::ScopedJavaLocalRef<jstring> java_uri =
        fml::jni::StringToJavaString(env, uri);
    env->SetStaticObjectField(g_flutter_jni_class->obj(), uri_field,
                              java_uri.obj());
  };

  fml::MessageLoop::EnsureInitializedForCurrentThread();
  fml::RefPtr<fml::TaskRunner> platform_runner =
      fml::MessageLoop::GetCurrent().GetTaskRunner();

  vm_service_uri_callback_ = DartServiceIsolate::AddServerStatusCallback(
      [platform_runner, set_uri](const std::string& uri) {
        platform_runner->PostTask([uri, set_uri] { set_uri(uri); });
      });
#endif  // !FLUTTER_RELEASE
}

static void PrefetchDefaultFontManager(JNIEnv* env, jclass jcaller) {
  // Initialize a singleton owned by Skia.
  txt::GetDefaultFontManager();
}

bool FlutterMain::Register(JNIEnv* env) {
  static const JNINativeMethod methods[] = {
      {
          .name = "nativeInit",
          .signature = "(Landroid/content/Context;[Ljava/lang/String;Ljava/"
                       "lang/String;Ljava/lang/String;Ljava/lang/String;JI)V",
          .fnPtr = reinterpret_cast<void*>(&Init),
      },
      {
          .name = "nativePrefetchDefaultFontManager",
          .signature = "()V",
          .fnPtr = reinterpret_cast<void*>(&PrefetchDefaultFontManager),
      },
      {
          .name = "nativePrewarmEngine",
          .signature = "(I)V",
          .fnPtr = reinterpret_cast<void*>(&PrewarmEngine),
      },
  };

  jclass clazz = env->FindClass("io/flutter/embedding/engine/FlutterJNI");

  if (clazz == nullptr) {
    return false;
  }

  return env->RegisterNatives(clazz, methods, std::size(methods)) == 0;
}

// static
AndroidRenderingAPI FlutterMain::SelectedRenderingAPI(
    const flutter::Settings& settings,
    int api_level) {
#if !SLIMPELLER
  if (settings.enable_software_rendering) {
    if (settings.enable_impeller) {
      FML_CHECK(!settings.enable_impeller)
          << "Impeller does not support software rendering. Either disable "
             "software rendering or disable impeller.";
    }
    return AndroidRenderingAPI::kSoftware;
  }

  // Debug/Profile only functionality for testing a specific
  // backend configuration.
#ifndef FLUTTER_RELEASE
  if (settings.requested_rendering_backend == "opengles" &&
      settings.enable_impeller) {
    return AndroidRenderingAPI::kImpellerOpenGLES;
  }
  if (settings.requested_rendering_backend == "vulkan" &&
      settings.enable_impeller) {
    return AndroidRenderingAPI::kImpellerVulkan;
  }
#endif

  if (settings.enable_impeller &&
      api_level >= kMinimumAndroidApiLevelForImpeller && !IsVivante()) {
    return AndroidRenderingAPI::kImpellerAutoselect;
  }

  return AndroidRenderingAPI::kSkiaOpenGLES;
#else
  return AndroidRenderingAPI::kImpellerAutoselect;
#endif  // !SLIMPELLER
}

}  // namespace flutter
