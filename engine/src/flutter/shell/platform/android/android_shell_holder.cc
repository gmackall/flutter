// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#define FML_USED_ON_EMBEDDER

#include <pthread.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "common/settings.h"
#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/message_loop.h"
#include "flutter/fml/synchronization/waitable_event.h"
#include "flutter/fml/trace_event.h"
#include "flutter/lib/ui/painting/image_generator_registry.h"
#include "flutter/shell/common/rasterizer.h"
#include "flutter/shell/common/run_configuration.h"
#include "flutter/shell/common/thread_host.h"
#include "flutter/shell/platform/android/android_display.h"
#include "flutter/shell/platform/android/android_image_generator.h"
#include "flutter/shell/platform/android/android_rendering_selector.h"
#include "flutter/shell/platform/android/android_shell_holder.h"
#include "flutter/shell/platform/android/context/android_context.h"
#include "flutter/shell/platform/android/platform_view_android.h"

namespace flutter {

/// Inheriting ThreadConfigurer and use Android platform thread API to configure
/// the thread priorities
static void AndroidPlatformThreadConfigSetter(
    const fml::Thread::ThreadConfig& config) {
  // set thread name
  fml::Thread::SetCurrentThreadName(config);
  // set thread priority
  switch (config.priority) {
    case fml::Thread::ThreadPriority::kBackground: {
      fml::RequestAffinity(fml::CpuAffinity::kEfficiency);
      if (::setpriority(PRIO_PROCESS, 0, 10) != 0) {
        FML_LOG(ERROR) << "Failed to set IO task runner priority";
      }
      break;
    }
    case fml::Thread::ThreadPriority::kDisplay: {
      // On 2+N topologies (e.g. 2 prime + 6 performance or 2 big + 6 little),
      // hard-pinning 1.ui onto just 2 cores alongside main, RenderThread, and
      // 1.raster starves 1.ui during Shell::CreateWithSnapshot and cold-start
      // Dart init. Only hard-pin 1.ui to kNotEfficiency when >2 non-efficiency
      // cores exist; otherwise let Android EAS place 1.ui at
      // THREAD_PRIORITY_DISPLAY (-4) across all cores.
      const auto eff_count = fml::EfficiencyCoreCount();
      const auto total_cpus = std::thread::hardware_concurrency();
      if (!eff_count.has_value() || total_cpus <= eff_count.value() ||
          (total_cpus - eff_count.value()) > 2u) {
        fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
      }
      // Android defines THREAD_PRIORITY_DISPLAY as -4, strictly below kRaster
      // (-5) and RenderThread (-10) so 1.ui never preempts raster mid-frame
      // while avoiding priority inversion behind -1/0 worker threads.
      if (::setpriority(PRIO_PROCESS, 0, -4) != 0) {
        if (::setpriority(PRIO_PROCESS, 0, -1) != 0) {
          FML_LOG(ERROR) << "Failed to set UI task runner priority";
        }
      }
      break;
    }
    case fml::Thread::ThreadPriority::kRaster: {
      fml::RequestAffinity(fml::CpuAffinity::kNotEfficiency);
      // Android describes -8 as "most important display threads, for
      // compositing the screen and retrieving input events". Conservatively
      // set the raster thread to slightly lower priority than it.
      if (::setpriority(PRIO_PROCESS, 0, -5) != 0) {
        // Defensive fallback. Depending on the OEM, it may not be possible
        // to set priority to -5.
        if (::setpriority(PRIO_PROCESS, 0, -2) != 0) {
          FML_LOG(ERROR) << "Failed to set raster task runner priority";
        }
      }
      break;
    }
    default:
      fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
      if (::setpriority(PRIO_PROCESS, 0, 0) != 0) {
        FML_LOG(ERROR) << "Failed to set priority";
      }
  }
}
static PlatformData GetDefaultPlatformData() {
  PlatformData platform_data;
  platform_data.lifecycle_state = "AppLifecycleState.detached";
  return platform_data;
}

namespace {

struct PrewarmedThreadHostState {
  std::mutex mutex;
  bool reserved = false;
  bool started = false;
  bool initialized = false;
  bool consumed_or_discarded = false;
  uint64_t mask = 0;
  fml::ManualResetWaitableEvent ready;
  std::shared_ptr<ThreadHost> thread_host;
};

PrewarmedThreadHostState& GetPrewarmedThreadHostState() {
  static PrewarmedThreadHostState* state = new PrewarmedThreadHostState();
  return *state;
}

flutter::ThreadHost::ThreadHostConfig MakeAndroidThreadHostConfig(
    const std::string& thread_label,
    uint64_t mask) {
  flutter::ThreadHost::ThreadHostConfig host_config(
      thread_label, mask, AndroidPlatformThreadConfigSetter);
  host_config.ui_config = fml::Thread::ThreadConfig(
      flutter::ThreadHost::ThreadHostConfig::MakeThreadName(
          flutter::ThreadHost::Type::kUi, thread_label),
      fml::Thread::ThreadPriority::kDisplay);
  host_config.raster_config = fml::Thread::ThreadConfig(
      flutter::ThreadHost::ThreadHostConfig::MakeThreadName(
          flutter::ThreadHost::Type::kRaster, thread_label),
      fml::Thread::ThreadPriority::kRaster);
  host_config.io_config = fml::Thread::ThreadConfig(
      flutter::ThreadHost::ThreadHostConfig::MakeThreadName(
          flutter::ThreadHost::Type::kIo, thread_label),
      fml::Thread::ThreadPriority::kNormal);
  return host_config;
}

std::shared_ptr<ThreadHost> ConsumePrewarmedThreadHost(
    const std::string& thread_label,
    uint64_t mask) {
  PrewarmedThreadHostState& state = GetPrewarmedThreadHostState();
  bool should_wait = false;
  {
    std::scoped_lock lock(state.mutex);
    if ((state.reserved || state.started) && !state.consumed_or_discarded &&
        thread_label == "1" && mask == state.mask) {
      should_wait = true;
    } else if (!state.consumed_or_discarded && thread_label == "1") {
      state.consumed_or_discarded = true;
      state.reserved = false;
      state.thread_host.reset();
      state.ready.Signal();
    }
  }
  if (!should_wait) {
    return nullptr;
  }
  state.ready.Wait();
  std::scoped_lock lock(state.mutex);
  if (state.consumed_or_discarded) {
    return nullptr;
  }
  state.consumed_or_discarded = true;
  return std::move(state.thread_host);
}

}  // namespace

void AndroidShellHolder::ReservePrewarmedThreadHost(uint64_t mask) {
  PrewarmedThreadHostState& state = GetPrewarmedThreadHostState();
  std::scoped_lock lock(state.mutex);
  if (state.consumed_or_discarded || state.reserved || state.started) {
    return;
  }
  state.reserved = true;
  state.mask = mask;
}

std::shared_ptr<ThreadHost> AndroidShellHolder::PrewarmThreadHost(
    uint64_t mask) {
  PrewarmedThreadHostState& state = GetPrewarmedThreadHostState();
  {
    std::scoped_lock lock(state.mutex);
    if (state.consumed_or_discarded) {
      return nullptr;
    }
    if (state.started) {
      return state.initialized ? state.thread_host : nullptr;
    }
    state.reserved = false;
    state.started = true;
    state.mask = mask;
  }

  TRACE_EVENT0("flutter", "AndroidShellHolder::PrewarmThreadHost");
  auto host =
      std::make_shared<ThreadHost>(MakeAndroidThreadHostConfig("1", mask));

  std::shared_ptr<ThreadHost> result;
  {
    std::scoped_lock lock(state.mutex);
    state.initialized = true;
    if (!state.consumed_or_discarded) {
      state.thread_host = host;
      result = host;
    }
  }
  state.ready.Signal();
  return result;
}

void AndroidShellHolder::DiscardPrewarmedThreadHost() {
  PrewarmedThreadHostState& state = GetPrewarmedThreadHostState();
  std::shared_ptr<ThreadHost> to_destroy;
  {
    std::scoped_lock lock(state.mutex);
    if (state.consumed_or_discarded) {
      return;
    }
    state.consumed_or_discarded = true;
    state.reserved = false;
    to_destroy = std::move(state.thread_host);
  }
  state.ready.Signal();
  to_destroy.reset();
}

AndroidShellHolder::AndroidShellHolder(
    const flutter::Settings& settings,
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    AndroidRenderingAPI android_rendering_api)
    : settings_(settings),
      jni_facade_(jni_facade),
      android_rendering_api_(android_rendering_api) {
  static size_t thread_host_count = 1;
  auto thread_label = std::to_string(thread_host_count++);

  // Limit kMergeAfterLaunch to the first cold-start engine when leak_vm is
  // enabled and a prewarmed ThreadHost is actually available; secondary engines
  // (FlutterEngineGroup, add-to-app cached engines, background callbacks) and
  // non-prewarmed launches stay on kEnabled so they never spawn an extra UI
  // thread.
  if (settings_.merged_platform_ui_thread ==
          Settings::MergedPlatformUIThread::kMergeAfterLaunch &&
      (thread_label != "1" || !settings_.leak_vm)) {
    settings_.merged_platform_ui_thread =
        Settings::MergedPlatformUIThread::kEnabled;
  }

  auto mask = ThreadHost::Type::kRaster | ThreadHost::Type::kIo;
  if (settings_.merged_platform_ui_thread !=
      Settings::MergedPlatformUIThread::kEnabled) {
    mask |= ThreadHost::Type::kUi;
  }

  thread_host_ = ConsumePrewarmedThreadHost(thread_label, mask);
  if (!thread_host_) {
    if (settings_.merged_platform_ui_thread ==
        Settings::MergedPlatformUIThread::kMergeAfterLaunch) {
      settings_.merged_platform_ui_thread =
          Settings::MergedPlatformUIThread::kEnabled;
      mask &= ~ThreadHost::Type::kUi;
    }
    thread_host_ = std::make_shared<ThreadHost>(
        MakeAndroidThreadHostConfig(thread_label, mask));
  }

  fml::WeakPtr<PlatformViewAndroid> weak_platform_view;
  AndroidRenderingAPI rendering_api = android_rendering_api_;
  Shell::CreateCallback<PlatformView> on_create_platform_view =
      [&jni_facade, &weak_platform_view, rendering_api](Shell& shell) {
        std::unique_ptr<PlatformViewAndroid> platform_view_android;
        platform_view_android = std::make_unique<PlatformViewAndroid>(
            shell,                   // delegate
            shell.GetTaskRunners(),  // task runners
            jni_facade,              // JNI interop
            rendering_api            // rendering API
        );
        weak_platform_view = platform_view_android->GetWeakPtr();
        return platform_view_android;
      };

  Shell::CreateCallback<Rasterizer> on_create_rasterizer = [](Shell& shell) {
    return std::make_unique<Rasterizer>(shell);
  };

  // The current thread will be used as the platform thread. Ensure that the
  // message loop is initialized.
  fml::MessageLoop::EnsureInitializedForCurrentThread();
  fml::RefPtr<fml::TaskRunner> raster_runner;
  fml::RefPtr<fml::TaskRunner> ui_runner;
  fml::RefPtr<fml::TaskRunner> io_runner;
  fml::RefPtr<fml::TaskRunner> platform_runner =
      fml::MessageLoop::GetCurrent().GetTaskRunner();
  raster_runner = thread_host_->raster_thread->GetTaskRunner();
  if (settings_.merged_platform_ui_thread ==
      Settings::MergedPlatformUIThread::kEnabled) {
    ui_runner = platform_runner;
  } else {
    ui_runner = thread_host_->ui_thread->GetTaskRunner();
  }
  io_runner = thread_host_->io_thread->GetTaskRunner();

  flutter::TaskRunners task_runners(thread_label,     // label
                                    platform_runner,  // platform
                                    raster_runner,    // raster
                                    ui_runner,        // ui
                                    io_runner         // io
  );

  shell_ =
      Shell::Create(GetDefaultPlatformData(),  // window data
                    task_runners,              // task runners
                    settings_,                 // settings
                    on_create_platform_view,   // platform view create callback
                    on_create_rasterizer       // rasterizer create callback
      );

  if (shell_) {
    shell_->GetDartVM()->GetConcurrentMessageLoop()->PostTaskToAllWorkers([]() {
      if (::setpriority(PRIO_PROCESS, gettid(), 1) != 0) {
        FML_LOG(ERROR) << "Failed to set Workers task runner priority";
      }
    });

    shell_->RegisterImageDecoder(
        [runner = task_runners.GetIOTaskRunner()](sk_sp<SkData> buffer) {
          return AndroidImageGenerator::MakeFromData(std::move(buffer), runner);
        },
        -1);
    FML_DLOG(INFO) << "Registered Android SDK image decoder (API level 28+)";
  }

  platform_view_ = weak_platform_view;
  FML_DCHECK(platform_view_);
  is_valid_ = shell_ != nullptr;
}

AndroidShellHolder::AndroidShellHolder(
    const Settings& settings,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    const std::shared_ptr<ThreadHost>& thread_host,
    std::unique_ptr<Shell> shell,
    std::unique_ptr<APKAssetProvider> apk_asset_provider,
    const fml::WeakPtr<PlatformViewAndroid>& platform_view,
    AndroidRenderingAPI rendering_api)
    : settings_(settings),
      jni_facade_(jni_facade),
      platform_view_(platform_view),
      thread_host_(thread_host),
      shell_(std::move(shell)),
      apk_asset_provider_(std::move(apk_asset_provider)),
      android_rendering_api_(rendering_api) {
  FML_DCHECK(jni_facade);
  FML_DCHECK(shell_);
  FML_DCHECK(shell_->IsSetup());
  FML_DCHECK(platform_view_);
  FML_DCHECK(thread_host_);
  is_valid_ = shell_ != nullptr;
}

AndroidShellHolder::~AndroidShellHolder() {
  shell_.reset();
  thread_host_.reset();
}

bool AndroidShellHolder::IsValid() const {
  return is_valid_;
}

const flutter::Settings& AndroidShellHolder::GetSettings() const {
  return settings_;
}

std::unique_ptr<AndroidShellHolder> AndroidShellHolder::Spawn(
    std::shared_ptr<PlatformViewAndroidJNI> jni_facade,
    const std::string& entrypoint,
    const std::string& libraryUrl,
    const std::string& initial_route,
    const std::vector<std::string>& entrypoint_args,
    int64_t engine_id) const {
  FML_DCHECK(shell_ && shell_->IsSetup())
      << "A new Shell can only be spawned "
         "if the current Shell is properly constructed";

  // Pull out the new PlatformViewAndroid from the new Shell to feed to it to
  // the new AndroidShellHolder.
  //
  // It's a weak pointer because it's owned by the Shell (which we're also)
  // making below. And the AndroidShellHolder then owns the Shell.
  fml::WeakPtr<PlatformViewAndroid> weak_platform_view;

  // Take out the old AndroidContext to reuse inside the PlatformViewAndroid
  // of the new Shell.
  PlatformViewAndroid* android_platform_view = platform_view_.get();
  // There's some indirection with platform_view_ being a weak pointer but
  // we just checked that the shell_ exists above and a valid shell is the
  // owner of the platform view so this weak pointer always exists.
  FML_DCHECK(android_platform_view);
  std::shared_ptr<flutter::AndroidContext> android_context =
      android_platform_view->GetAndroidContext();
  FML_DCHECK(android_context);

  // This is a synchronous call, so the captures don't have race checks.
  Shell::CreateCallback<PlatformView> on_create_platform_view =
      [&jni_facade, android_context, &weak_platform_view](Shell& shell) {
        std::unique_ptr<PlatformViewAndroid> platform_view_android;
        platform_view_android = std::make_unique<PlatformViewAndroid>(
            shell,                   // delegate
            shell.GetTaskRunners(),  // task runners
            jni_facade,              // JNI interop
            android_context          // Android context
        );
        weak_platform_view = platform_view_android->GetWeakPtr();
        return platform_view_android;
      };

  Shell::CreateCallback<Rasterizer> on_create_rasterizer = [](Shell& shell) {
    return std::make_unique<Rasterizer>(shell);
  };

  auto config = BuildRunConfiguration(entrypoint, libraryUrl, entrypoint_args);
  if (!config) {
    // If the RunConfiguration was null, the kernel blob wasn't readable.
    // Fail the whole thing.
    return nullptr;
  }
  config->SetEngineId(engine_id);

  std::unique_ptr<flutter::Shell> shell =
      shell_->Spawn(std::move(config.value()), initial_route,
                    on_create_platform_view, on_create_rasterizer);

  return std::unique_ptr<AndroidShellHolder>(new AndroidShellHolder(
      GetSettings(), jni_facade, thread_host_, std::move(shell),
      apk_asset_provider_->Clone(), weak_platform_view,
      android_context->RenderingApi()));
}

void AndroidShellHolder::Launch(
    std::unique_ptr<APKAssetProvider> apk_asset_provider,
    const std::string& entrypoint,
    const std::string& libraryUrl,
    const std::vector<std::string>& entrypoint_args,
    int64_t engine_id) {
  if (!IsValid()) {
    return;
  }

  apk_asset_provider_ = std::move(apk_asset_provider);
  auto config = BuildRunConfiguration(entrypoint, libraryUrl, entrypoint_args);
  if (!config) {
    return;
  }
  config->SetEngineId(engine_id);
  UpdateDisplayMetrics();
  shell_->RunEngine(std::move(config.value()));
}

Rasterizer::Screenshot AndroidShellHolder::Screenshot(
    Rasterizer::ScreenshotType type,
    bool base64_encode) {
  if (!IsValid()) {
    return {nullptr, DlISize(), "", Rasterizer::ScreenshotFormat::kUnknown};
  }
  return shell_->Screenshot(type, base64_encode);
}

fml::WeakPtr<PlatformViewAndroid> AndroidShellHolder::GetPlatformView() {
  FML_DCHECK(platform_view_);
  return platform_view_;
}

void AndroidShellHolder::NotifyLowMemoryWarning() {
  FML_DCHECK(shell_);
  shell_->NotifyLowMemoryWarning();
}

std::optional<RunConfiguration> AndroidShellHolder::BuildRunConfiguration(
    const std::string& entrypoint,
    const std::string& libraryUrl,
    const std::vector<std::string>& entrypoint_args) const {
  std::unique_ptr<IsolateConfiguration> isolate_configuration;
  if (flutter::DartVM::IsRunningPrecompiledCode()) {
    isolate_configuration = IsolateConfiguration::CreateForAppSnapshot();
  } else {
    std::unique_ptr<fml::Mapping> kernel_blob =
        fml::FileMapping::CreateReadOnly(
            GetSettings().application_kernel_asset);
    if (!kernel_blob) {
      FML_DLOG(ERROR) << "Unable to load the kernel blob asset.";
      return std::nullopt;
    }
    isolate_configuration =
        IsolateConfiguration::CreateForKernel(std::move(kernel_blob));
  }

  RunConfiguration config(std::move(isolate_configuration));
  config.AddAssetResolver(apk_asset_provider_->Clone());

  {
    if (!entrypoint.empty() && !libraryUrl.empty()) {
      config.SetEntrypointAndLibrary(entrypoint, libraryUrl);
    } else if (!entrypoint.empty()) {
      config.SetEntrypoint(entrypoint);
    }
    if (!entrypoint_args.empty()) {
      config.SetEntrypointArgs(entrypoint_args);
    }
  }
  return config;
}

void AndroidShellHolder::UpdateDisplayMetrics() {
  std::vector<std::unique_ptr<Display>> displays;
  displays.push_back(std::make_unique<AndroidDisplay>(jni_facade_));
  shell_->OnDisplayUpdates(std::move(displays));
}

int AndroidShellHolder::EnsureFrameSubmitted() {
  if (!IsValid() || !shell_ || !platform_view_) {
    return kEnsureFrameNotEligible;
  }
  bool eligible_for_platform_drain = false;
  const bool submitted = platform_view_->EnsureFrameSubmitted(
      []() {
        if (fml::MessageLoop::IsInitializedForCurrentThread()) {
          fml::MessageLoop::GetCurrent().RunExpiredTasksNow();
        }
      },
      &eligible_for_platform_drain);
  if (submitted) {
    return kEnsureFrameSubmitted;
  }
  return eligible_for_platform_drain ? kEnsureFrameAwaiting
                                     : kEnsureFrameNotEligible;
}

bool AndroidShellHolder::IsSurfaceControlEnabled() {
  return GetPlatformView()->IsSurfaceControlEnabled();
}

}  // namespace flutter
