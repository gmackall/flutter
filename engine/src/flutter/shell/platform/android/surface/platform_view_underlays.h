// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_PLATFORM_VIEW_UNDERLAYS_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_PLATFORM_VIEW_UNDERLAYS_H_

#include <jni.h>

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

struct ASurfaceControl;
struct ASurfaceTransaction;

namespace flutter {

//------------------------------------------------------------------------------
/// EXPERIMENTAL ("Pattern U" prototype).
///
/// Tracks platform views that are presented as "underlays": each platform view
/// renders into its own SurfaceControl that sits *below* the single Flutter
/// surface. Flutter punches a hole (with the platform view's clip shape and
/// opacity) into its own frame, and moves the platform view's SurfaceControl in
/// the very same `ASurfaceTransaction` that presents that frame. Because both
/// land in one SurfaceFlinger transaction, the hole and the platform view can
/// never be observed out of sync, and no overlay surface and no platform-thread
/// round trip is needed per frame.
///
/// The registry is process-global, which is sufficient for a single-engine
/// prototype only.
///
class PlatformViewUnderlays {
 public:
  struct Placement {
    int64_t view_id = 0;
    float x = 0.0f;
    float y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
  };

  static PlatformViewUnderlays& GetInstance();

  //----------------------------------------------------------------------------
  /// @brief      Whether the prototype is switched on for this process
  ///             (`adb shell setprop debug.flutter.pv_underlay 1`) and the
  ///             required NDK entry points (API 34+) are present.
  ///
  static bool IsEnabled();

  //----------------------------------------------------------------------------
  /// @brief      Registers the `android.view.SurfaceControl` that shows the
  ///             contents of a platform view. Called on the platform thread
  ///             once the platform view has produced its first frame.
  ///
  void Register(JNIEnv* env, int64_t view_id, jobject surface_control);

  void Unregister(int64_t view_id);

  //----------------------------------------------------------------------------
  /// @brief      Whether a platform view can be shown through a hole yet.
  ///
  bool IsReady(int64_t view_id) const;

  //----------------------------------------------------------------------------
  /// @brief      Sets the geometry of all platform views that are visible in
  ///             the frame that is about to be presented. Registered platform
  ///             views that are not mentioned are hidden. Raster thread.
  ///
  void SetFramePlacements(std::vector<Placement> placements);

  //----------------------------------------------------------------------------
  /// @brief      Creates the transaction that must present the current Flutter
  ///             frame, pre-populated with the pending platform view
  ///             geometry. The caller adds the frame buffer and then calls
  ///             `ApplyAndDelete`.
  ///
  ASurfaceTransaction* CreateFrameTransaction();

  static void ApplyAndDelete(ASurfaceTransaction* transaction);

 private:
  struct Entry {
    ASurfaceControl* control = nullptr;
    bool visible = false;
    bool scaled = false;
  };

  PlatformViewUnderlays() = default;

  mutable std::mutex mutex_;
  std::unordered_map<int64_t, Entry> entries_;
  std::vector<Placement> pending_;
  bool has_pending_ = false;
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_SURFACE_PLATFORM_VIEW_UNDERLAYS_H_
