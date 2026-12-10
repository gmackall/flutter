// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/toolkit/egl/egl.h"

#include "flutter/fml/build_config.h"
#include "flutter/fml/logging.h"

#if FML_OS_ANDROID
#include <dlfcn.h>
#endif

namespace impeller {
namespace egl {

std::function<void*(const char*)> CreateProcAddressResolver() {
#if FML_OS_ANDROID
  // libflutter.so links libGLESv2.so directly (DT_NEEDED). Resolving core
  // GLES 2.0/3.0 symbols from libGLESv2.so via dlsym() avoids ~150 redundant
  // eglGetProcAddress() calls (which trigger vendor open() + double dlsym()
  // overhead per symbol on Android) while preserving eglGetProcAddress()
  // fallback for extension entry points.
  static void* gles_handle = []() -> void* {
    void* handle = ::dlopen("libGLESv2.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!handle) {
      handle = ::dlopen("libGLESv2.so", RTLD_LAZY | RTLD_LOCAL);
    }
    return handle;
  }();
  return [](const char* name) -> void* {
    if (gles_handle) {
      if (void* sym = ::dlsym(gles_handle, name)) {
        return sym;
      }
    }
    return reinterpret_cast<void*>(::eglGetProcAddress(name));
  };
#else
  return [](const char* name) -> void* {
    return reinterpret_cast<void*>(::eglGetProcAddress(name));
  };
#endif
}

static const char* EGLErrorToString(EGLint error) {
  switch (error) {
    case EGL_SUCCESS:
      return "Success";
    case EGL_NOT_INITIALIZED:
      return "Not Initialized";
    case EGL_BAD_ACCESS:
      return "Bad Access";
    case EGL_BAD_ALLOC:
      return "Bad Alloc";
    case EGL_BAD_ATTRIBUTE:
      return "Bad Attribute";
    case EGL_BAD_CONTEXT:
      return "Bad Context";
    case EGL_BAD_CONFIG:
      return "Bad Config";
    case EGL_BAD_CURRENT_SURFACE:
      return "Bad Current Surface";
    case EGL_BAD_DISPLAY:
      return "Bad Display";
    case EGL_BAD_SURFACE:
      return "Bad Surface";
    case EGL_BAD_MATCH:
      return "Bad Match";
    case EGL_BAD_PARAMETER:
      return "Bad Parameter";
    case EGL_BAD_NATIVE_PIXMAP:
      return "Bad Native Pixmap";
    case EGL_BAD_NATIVE_WINDOW:
      return "Bad Native Window";
    case EGL_CONTEXT_LOST:
      return "Context Lost";
  }
  return "Unknown";
}

void LogEGLError(const char* file, int line) {
  const auto error = ::eglGetError();
  FML_LOG(ERROR) << "EGL Error: " << EGLErrorToString(error) << " (" << error
                 << ") in " << file << ":" << line;
}

}  // namespace egl
}  // namespace impeller
