// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/toolkit/egl/surface.h"

namespace impeller {
namespace egl {

Surface::Surface(EGLDisplay display, EGLSurface surface)
    : display_(display), surface_(surface) {}

Surface::~Surface() {
  if (surface_ != EGL_NO_SURFACE) {
    if (::eglDestroySurface(display_, surface_) != EGL_TRUE) {
      IMPELLER_LOG_EGL_ERROR;
    }
  }
}

const EGLSurface& Surface::GetHandle() const {
  return surface_;
}

bool Surface::IsValid() const {
  return surface_ != EGL_NO_SURFACE;
}

std::pair<int32_t, int32_t> Surface::GetSize() const {
  if (display_ == EGL_NO_DISPLAY || surface_ == EGL_NO_SURFACE) {
    return {0, 0};
  }
  EGLint width = 0;
  EGLint height = 0;
  if (::eglQuerySurface(display_, surface_, EGL_WIDTH, &width) != EGL_TRUE ||
      ::eglQuerySurface(display_, surface_, EGL_HEIGHT, &height) != EGL_TRUE) {
    IMPELLER_LOG_EGL_ERROR;
    return {0, 0};
  }
  return {static_cast<int32_t>(width), static_cast<int32_t>(height)};
}

bool Surface::Present() const {
  const auto result = ::eglSwapBuffers(display_, surface_) == EGL_TRUE;
  if (!result) {
    IMPELLER_LOG_EGL_ERROR;
  }
  return result;
}

}  // namespace egl
}  // namespace impeller
