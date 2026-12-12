// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/impeller/toolkit/android/proc_table.h"

#include "flutter/fml/build_config.h"

namespace impeller::android {

const ProcTable& GetProcTable() {
  static ProcTable gProcTable;
  return gProcTable;
}

// Only used by tests.
ProcTable& GetMutableProcTable() {
  return const_cast<ProcTable&>(GetProcTable());
}

ProcTable::ProcTable() {
#if defined(__ANDROID__)
  // Bind libandroid.so symbols directly via strong (<= minSdkVersion) and weak
  // (> minSdkVersion, via __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__) ELF
  // imports. Bionic resolves them once during dlopen("libflutter.so"),
  // eliminating runtime dlopen/dlsym calls and bionic g_dl_mutex stalls.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wunguarded-availability"
#define BIND_PROC(name, api) name.proc = &::name;
  FOR_EACH_ANDROID_LIB_PROC(BIND_PROC);
#undef BIND_PROC
#pragma clang diagnostic pop

  if (AChoreographer_postFrameCallback64) {
    AChoreographer_postFrameCallback.Reset();
  }

#if FML_ARCH_CPU_32_BITS
  // On 32-bit platforms, the nanosecond resolution timestamp causes overflow on
  // the argument in the callback. Don't use it on those platforms.
  AChoreographer_postFrameCallback.Reset();
#endif  // FML_ARCH_CPU_32_BITS

  is_valid_ = true;
#endif  // defined(__ANDROID__)
}

bool ProcTable::IsValid() const {
  return is_valid_;
}

bool ProcTable::TraceIsEnabled() const {
  return this->ATrace_isEnabled ? this->ATrace_isEnabled() : false;
}

}  // namespace impeller::android
