// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_REGISTRY_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_REGISTRY_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "flutter/display_list/image/dl_image.h"
#include "flutter/fml/build_config.h"
#include "flutter/fml/unique_fd.h"
#include "flutter/shell/platform/android/external_view_embedder/pattern_f_classifier.h"

#if FML_OS_ANDROID
#include <jni.h>
#endif

struct AHardwareBuffer;
struct AImage;
struct AImageReader;
struct ASurfaceControl;
struct ASurfaceTransaction;
struct ASurfaceTransactionStats;

namespace impeller {
class ContextVK;
namespace android {
class SurfaceTransaction;
}
}  // namespace impeller

namespace flutter {

// Ref-counted wrapper around an AImage so the exact same AHardwareBuffer can be
// presented concurrently or sequentially via Sink 1 (ASurfaceControl) and
// Sink 2 (Impeller VkImage), releasing back to AImageReader via
// AImage_deleteAsync only once all consumers have finished.
// Keeps an AImageReader and its listener token alive until every AImage
// acquired from it has been deleted.
struct PatternFReaderHolder;

struct PatternFSharedImage {
  AImage* image = nullptr;
  AHardwareBuffer* ahb = nullptr;
  uint64_t ahb_id = 0;
  int acquire_fence_fd = -1;
  std::shared_ptr<PatternFReaderHolder> reader_holder;
  std::mutex fence_mu;
  int release_fence_fd = -1;

  PatternFSharedImage(AImage* img,
                      AHardwareBuffer* buf,
                      uint64_t id,
                      int acq_fd,
                      std::shared_ptr<PatternFReaderHolder> holder);
  ~PatternFSharedImage();

  // Returns a dup'd acquire fence fd (caller owns), or -1 if none.
  int DupAcquireFence() const;

  // Records a consumer release fence fd (takes ownership).
  void RecordReleaseFence(int fd);

  PatternFSharedImage(const PatternFSharedImage&) = delete;
  PatternFSharedImage& operator=(const PatternFSharedImage&) = delete;
};

struct PatternFInlineFrame {
  sk_sp<DlImage> image;
  std::shared_ptr<PatternFSharedImage> shared;
  fml::UniqueFD acquire_fence;
};

struct PatternFTxOp {
  int64_t view_id = 0;
  bool visible = false;
  int32_t x = 0;
  int32_t y = 0;
  int32_t z = -1000;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  bool has_crop = false;
  int32_t crop_l = 0;
  int32_t crop_t = 0;
  int32_t crop_r = 0;
  int32_t crop_b = 0;
  bool push_buffer = false;
  std::shared_ptr<PatternFSharedImage> buffer_to_push;
};

class PatternFRegistry {
 public:
  static PatternFRegistry& Get();

#if FML_OS_ANDROID
  static bool Register(JNIEnv* env);
#endif

  // Runtime configuration read from system properties:
  //   debug.flutter.pv_pattern_f      = "1" | "dual" | "inline" | "underlay"
  //   debug.flutter.pv_pattern_f_k    = integer HWC plane cap (default 4)
  //   debug.flutter.pv_pattern_f_ubwc = "0" to disable queried usage (default
  //   1)
  PatternFMode GetMode() const;
  bool IsEnabled() const { return GetMode() != PatternFMode::kDisabled; }
  int GetMaxUnderlayPlanes() const;

  // Called once when Impeller ContextVK is created so AImageReader allocations
  // can OR in driver-optimal VkAndroidHardwareBufferUsageANDROID (e.g. UBWC).
  void InitFromVulkanContext(const impeller::ContextVK& context_vk);
  uint64_t GetOptimalDualUsage() const { return optimal_dual_usage_.load(); }

  // Raster-thread hooks called from AndroidExternalViewEmbedder2.
  void SetScheduleFrameCallback(std::function<void()> cb);

  struct ViewStateSnapshot {
    bool registered = false;
    bool has_surface_view = false;
    bool is_opaque_hint = true;
    bool has_buffer = false;
    int32_t width = 0;
    int32_t height = 0;
  };
  ViewStateSnapshot GetSnapshot(int64_t view_id);

  // Pulls the latest AImage from the view's AImageReader (if any) and returns
  // the current SharedImage.
  std::shared_ptr<PatternFSharedImage> AcquireCurrentImage(int64_t view_id,
                                                           bool* out_is_new);

  // Resolves (or imports & caches) a DlImageImpeller for `shared` on Sink 2.
  PatternFInlineFrame PrepareInlineImage(
      int64_t view_id,
      const std::shared_ptr<PatternFSharedImage>& shared,
      const std::shared_ptr<impeller::ContextVK>& context_vk);

  // Records last chosen sink & bounds (used for ghost hit-testing & stationary
  // direct push). Returns true if geometry changed since last settled frame.
  bool RecordFramePlacement(int64_t view_id,
                            PatternFSink sink,
                            int32_t x,
                            int32_t y,
                            int32_t w,
                            int32_t h,
                            bool* out_needs_settle_sync);

  // Stages PV transaction ops to be encoded into the next native
  // SurfaceTransaction returned to AHBSwapchainImplVK::Present on this thread.
  void StageFrameTransactionOps(std::vector<PatternFTxOp> ops,
                                bool root_opaque);

#if FML_OS_ANDROID
  // Called by AndroidSurfaceVKImpeller's CreateTransactionCB during
  // frame->Submit() when Pattern F is enabled. Returns an owned native
  // SurfaceTransaction containing all staged PV ops.
  impeller::android::SurfaceTransaction TakeOrCreateFrameTransaction();

  // JNI-facing entrypoints (called from PatternFHostView on UI thread).
  jobject CreateOrResizeReader(JNIEnv* env,
                               int64_t view_id,
                               int32_t width,
                               int32_t height,
                               int32_t max_images);
  void RegisterSurfaceControls(JNIEnv* env,
                               int64_t view_id,
                               jobject container_sc,
                               jobject ui_sc,
                               bool has_surface_view,
                               bool is_opaque_hint);
#endif

  // Clears any unused staged ops if frame->Submit() did not present.
  void ClearStagedTransactionOps();

  void UpdateViewFlags(int64_t view_id,
                       bool has_surface_view,
                       bool is_opaque_hint);
  void UnregisterView(int64_t view_id);
  bool IsPointInVisualBounds(int64_t view_id, float x, float y);

  // Internal callback from AImageReader listener thread.
  void OnImageAvailable(int64_t view_id);

  // Clear cached Vulkan textures when a reader is recreated/unregistered.
  void ClearImageCache(int64_t view_id);

 private:
  PatternFRegistry() = default;
  ~PatternFRegistry() = default;

  struct Entry {
    int64_t view_id = 0;
    std::shared_ptr<PatternFReaderHolder> reader_holder;
    int32_t width = 0;
    int32_t height = 0;
    ASurfaceControl* container_sc = nullptr;
    ASurfaceControl* ui_sc = nullptr;
    bool has_surface_view = false;
    bool is_opaque_hint = true;
    bool image_dirty_for_sink1 = false;
    bool ever_pushed_to_sink1 = false;
    PatternFSink last_sink = PatternFSink::kUnderlaySc;
    int32_t last_x = 0;
    int32_t last_y = 0;
    int32_t last_w = 0;
    int32_t last_h = 0;
    int32_t settled_x = -99999;
    int32_t settled_y = -99999;
    int32_t stationary_frames = 0;
    std::atomic<bool> has_pending_reader_frame{false};
    std::shared_ptr<PatternFSharedImage> current_image;
    // Previous Sink-1 buffer retained on API 34-35 until OnComplete releases.
    std::shared_ptr<PatternFSharedImage> displayed_sink1_image;
    // Small AHB-ID -> DlImage cache for Sink 2 (max 6 entries).
    std::vector<std::pair<uint64_t, sk_sp<DlImage>>> vk_cache;
  };

  void EncodeOpsIntoTransaction(
      ASurfaceTransaction* tx,
      const std::vector<PatternFTxOp>& ops,
      std::vector<std::function<void(ASurfaceTransactionStats*)>>&
          out_on_complete);

  mutable std::mutex mu_;
  std::unordered_map<int64_t, std::shared_ptr<Entry>> entries_;
  std::function<void()> schedule_frame_cb_;
  std::atomic<uint64_t> optimal_dual_usage_{0};
  std::atomic<bool> vk_usage_initialized_{false};
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_EXTERNAL_VIEW_EMBEDDER_PATTERN_F_REGISTRY_H_
