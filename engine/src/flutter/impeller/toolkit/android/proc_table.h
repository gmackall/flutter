// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_TOOLKIT_ANDROID_PROC_TABLE_H_
#define FLUTTER_IMPELLER_TOOLKIT_ANDROID_PROC_TABLE_H_

#include <EGL/egl.h>
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/eglext.h>
#include <android/api-level.h>
#include <android/choreographer.h>
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <android/native_window.h>
#include <android/surface_control.h>
#include <android/surface_control_jni.h>
#include <android/trace.h>

#include <atomic>
#include <functional>
#include <utility>

#include "flutter/fml/logging.h"

namespace impeller::android {

//------------------------------------------------------------------------------
/// @brief      The Android libandroid.so procs along with the device API level
///             on which these will be available. With
///             `__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__`, symbols introduced
///             above minSdkVersion are weak-imported and bound directly by
///             bionic when loading libflutter.so (resolving to nullptr on older
///             devices), avoiding runtime dlopen/dlsym and g_dl_mutex stalls.
///
///             Take care to explicitly check for the availability of these APIs
///             at runtime before invoking them.
///
///             Typically, you'll never have to deal with the proc. table
///             directly. Instead, rely on the handle wrappers (`Choreographer`,
///             `HardwareBuffer`, etc..).
///
// clang-format off
#define FOR_EACH_ANDROID_LIB_PROC(INVOKE)                          \
  INVOKE(AChoreographer_getInstance, 24)                           \
  _Pragma("GCC diagnostic push")                                   \
  _Pragma("GCC diagnostic ignored \"-Wdeprecated-declarations\"")  \
  INVOKE(AChoreographer_postFrameCallback, 24)                     \
  _Pragma("GCC diagnostic pop")                                    \
  INVOKE(AChoreographer_postFrameCallback64, 29)                   \
  INVOKE(AHardwareBuffer_acquire, 26)                              \
  INVOKE(AHardwareBuffer_allocate, 26)                             \
  INVOKE(AHardwareBuffer_describe, 26)                             \
  INVOKE(AHardwareBuffer_fromHardwareBuffer, 26)                   \
  INVOKE(AHardwareBuffer_getId, 31)                                \
  INVOKE(AHardwareBuffer_isSupported, 29)                          \
  INVOKE(AHardwareBuffer_lock, 26)                                 \
  INVOKE(AHardwareBuffer_release, 26)                              \
  INVOKE(AHardwareBuffer_unlock, 26)                               \
  INVOKE(ANativeWindow_acquire, 0)                                 \
  INVOKE(ANativeWindow_getHeight, 0)                               \
  INVOKE(ANativeWindow_getWidth, 0)                                \
  INVOKE(ANativeWindow_release, 0)                                 \
  INVOKE(ASurfaceControl_createFromWindow, 29)                     \
  INVOKE(ASurfaceControl_release, 29)                              \
  INVOKE(ASurfaceTransaction_apply, 29)                            \
  INVOKE(ASurfaceTransaction_create, 29)                           \
  INVOKE(ASurfaceTransaction_delete, 29)                           \
  INVOKE(ASurfaceTransaction_reparent, 29)                         \
  INVOKE(ASurfaceTransaction_setBuffer, 29)                        \
  INVOKE(ASurfaceTransaction_setColor, 29)                         \
  INVOKE(ASurfaceTransaction_setOnComplete, 29)                    \
  INVOKE(ASurfaceTransactionStats_getPreviousReleaseFenceFd, 29)   \
  INVOKE(ASurfaceTransaction_fromJava, 34)                         \
  INVOKE(ATrace_isEnabled, 23)
// clang-format on

template <class T>
struct AndroidProc {
  using AndroidProcType = T;

  const char* proc_name = nullptr;

  AndroidProcType* proc = nullptr;

  constexpr bool IsAvailable() const { return proc != nullptr; }

  explicit constexpr operator bool() const { return IsAvailable(); }

  template <class... Args>
  auto operator()(Args&&... args) const {
    FML_DCHECK(IsAvailable())
        << "Android method " << proc_name
        << " is not available on this device. Missing check.";
    return proc(std::forward<Args>(args)...);
  }

  void Reset() { proc = nullptr; }
};

// Lazily resolves an EGL extension proc via eglGetProcAddress on first use so
// Vulkan-only launches never initialize libEGL.so or take bionic's g_dl_mutex.
template <class T>
struct LazyAndroidEGLProc {
  using AndroidProcType = T;

  const char* proc_name = nullptr;

  mutable std::atomic<AndroidProcType*> proc{nullptr};
  mutable std::atomic<bool> resolved{false};

  AndroidProcType* Resolve() const {
    if (!resolved.load(std::memory_order_acquire)) {
      auto* fn = reinterpret_cast<AndroidProcType*>(
          ::eglGetProcAddress(proc_name));
      proc.store(fn, std::memory_order_relaxed);
      resolved.store(true, std::memory_order_release);
      return fn;
    }
    return proc.load(std::memory_order_relaxed);
  }

  bool IsAvailable() const { return Resolve() != nullptr; }

  explicit operator bool() const { return IsAvailable(); }

  template <class... Args>
  auto operator()(Args&&... args) const {
    AndroidProcType* fn = Resolve();
    FML_DCHECK(fn != nullptr)
        << "Android EGL method " << proc_name
        << " is not available on this device. Missing check.";
    return fn(std::forward<Args>(args)...);
  }

  void Reset() {
    proc.store(nullptr, std::memory_order_relaxed);
    resolved.store(true, std::memory_order_release);
  }
};

//------------------------------------------------------------------------------
/// @brief      The table of Android procs resolved via weak ELF imports
///             (libandroid.so) and lazy eglGetProcAddress (libEGL.so).
///             Trivially destructible to avoid __cxa_atexit registration.
///
struct ProcTable {
  ProcTable();

  ~ProcTable() = default;

  ProcTable(const ProcTable&) = delete;

  ProcTable& operator=(const ProcTable&) = delete;

  //----------------------------------------------------------------------------
  /// @brief      If a valid proc table could be setup. This may fail in case of
  ///             setup on non-Android platforms.
  ///
  /// @return     `true` if valid.
  ///
  bool IsValid() const;

  //----------------------------------------------------------------------------
  /// @brief      Check if tracing in enabled in the process. This call can be
  ///             made at any API level.
  ///
  /// @return     If tracing is enabled.
  ///
  bool TraceIsEnabled() const;

#define DEFINE_PROC(name, api) \
  AndroidProc<decltype(::name)> name = {.proc_name = #name};
  FOR_EACH_ANDROID_LIB_PROC(DEFINE_PROC);
#undef DEFINE_PROC

  LazyAndroidEGLProc<decltype(::eglGetNativeClientBufferANDROID)>
      eglGetNativeClientBufferANDROID = {
          .proc_name = "eglGetNativeClientBufferANDROID"};

 private:
  bool is_valid_ = false;
};

const ProcTable& GetProcTable();

#ifdef TESTING
ProcTable& GetMutableProcTable();
#endif

}  // namespace impeller::android

#endif  // FLUTTER_IMPELLER_TOOLKIT_ANDROID_PROC_TABLE_H_
