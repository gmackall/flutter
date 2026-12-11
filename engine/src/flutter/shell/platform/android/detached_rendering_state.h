// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_DETACHED_RENDERING_STATE_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_DETACHED_RENDERING_STATE_H_

#include <atomic>

namespace flutter {

//------------------------------------------------------------------------------
/// @brief      The state of the frames that are rendered before the native
///             window of a `PlatformViewAndroid` exists. Shared by the
///             platform view and its external view embedder.
///
///             See `PlatformViewAndroid::PrewarmSurface`.
///
struct DetachedRenderingState {
  /// Whether frames are currently rendered without a native window to show
  /// them in.
  std::atomic<bool> detached = false;

  /// Whether a frame that was rendered without a native window was dropped
  /// because it could not be composited without one. The frame that was
  /// rendered before it is stale, and must not be shown.
  std::atomic<bool> dropped_frame = false;
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_DETACHED_RENDERING_STATE_H_
