// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/impeller/toolkit/android/proc_table.h"

#include <dlfcn.h>

#include "flutter/fml/build_config.h"
#include "impeller/base/validation.h"

namespace impeller::android {

namespace {

fml::RefPtr<fml::NativeLibrary> OpenAlreadyLoadedOrLoad(const char* name) {
  // Prefer RTLD_NOLOAD | RTLD_LAZY so already-linked DT_NEEDED system
  // libraries (libandroid.so, libEGL.so) return their handle immediately
  // without eager symbol binding.
  void* handle = ::dlopen(name, RTLD_NOLOAD | RTLD_LAZY);
  if (handle != nullptr) {
    return fml::NativeLibrary::CreateWithHandle(handle,
                                                /*close_handle_when_done=*/true);
  }
  return fml::NativeLibrary::Create(name);
}

}  // namespace

const ProcTable& GetProcTable() {
  static ProcTable gProcTable;
  return gProcTable;
}

// Only used by tests.
ProcTable& GetMutableProcTable() {
  return const_cast<ProcTable&>(GetProcTable());
}

template <class T>
void ResolveAndroidProc(AndroidProc<T>& proc,
                        const fml::RefPtr<fml::NativeLibrary>& lib) {
  if (lib) {
    proc.proc = lib->ResolveFunction<T*>(proc.proc_name).value_or(nullptr);
  }
}

ProcTable::ProcTable() {
  auto lib_android = OpenAlreadyLoadedOrLoad("libandroid.so");
  if (!lib_android) {
    VALIDATION_LOG << "Could not open Android libraries.";
    return;
  }

  libraries_.push_back(lib_android);

#define RESOLVE_PROC(proc, api) ResolveAndroidProc(proc, lib_android);
  FOR_EACH_ANDROID_PROC(RESOLVE_PROC);
#undef RESOLVE_PROC

  // eglGetNativeClientBufferANDROID lives in libEGL.so; resolve via
  // RTLD_DEFAULT first (avoiding a separate dlopen when libEGL.so is already
  // DT_NEEDED) and only open libEGL.so as a fallback.
  if (!eglGetNativeClientBufferANDROID.IsAvailable()) {
    eglGetNativeClientBufferANDROID.proc =
        reinterpret_cast<decltype(eglGetNativeClientBufferANDROID)::
                             AndroidProcType*>(
            ::dlsym(RTLD_DEFAULT, eglGetNativeClientBufferANDROID.proc_name));
  }
  if (!eglGetNativeClientBufferANDROID.IsAvailable()) {
    auto lib_egl = OpenAlreadyLoadedOrLoad("libEGL.so");
    if (lib_egl) {
      ResolveAndroidProc(eglGetNativeClientBufferANDROID, lib_egl);
      libraries_.push_back(std::move(lib_egl));
    }
  }

  if (AChoreographer_postFrameCallback64) {
    AChoreographer_postFrameCallback.Reset();
  }

#if FML_ARCH_CPU_32_BITS
  // On 32-bit platforms, the nanosecond resolution timestamp causes overflow on
  // the argument in the callback. Don't use it on those platforms.
  AChoreographer_postFrameCallback.Reset();
#endif  // FML_ARCH_CPU_32_BITS

  is_valid_ = true;
}

ProcTable::~ProcTable() = default;

bool ProcTable::IsValid() const {
  return is_valid_;
}

bool ProcTable::TraceIsEnabled() const {
  return this->ATrace_isEnabled ? this->ATrace_isEnabled() : false;
}

}  // namespace impeller::android
