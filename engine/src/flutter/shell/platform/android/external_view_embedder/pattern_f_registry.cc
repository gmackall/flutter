// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/pattern_f_registry.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "flutter/fml/logging.h"
#include "flutter/fml/native_library.h"
#include "flutter/fml/trace_event.h"

#if FML_OS_ANDROID
#include <android/api-level.h>
#include <android/hardware_buffer.h>
#include <android/native_window_jni.h>
#include <android/rect.h>
#include <android/surface_control.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <sys/system_properties.h>
#include <unistd.h>
#endif

#include "flutter/impeller/display_list/dl_image_impeller.h"
#include "flutter/impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/context_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/texture_vk.h"
#if FML_OS_ANDROID
#include "flutter/impeller/renderer/backend/vulkan/android/ahb_texture_source_vk.h"
#include "flutter/impeller/toolkit/android/hardware_buffer.h"
#include "flutter/impeller/toolkit/android/proc_table.h"
#include "flutter/impeller/toolkit/android/surface_transaction.h"
#include "flutter/impeller/toolkit/android/surface_transaction_stats.h"
#endif

namespace flutter {

namespace {

#if FML_OS_ANDROID
using PFN_OnBufferRelease = void (*)(void*, int);
using PFN_SetBufferWithRelease = void (*)(ASurfaceTransaction*,
                                          ASurfaceControl*,
                                          AHardwareBuffer*,
                                          int,
                                          void*,
                                          PFN_OnBufferRelease);
using PFN_ASurfaceControl_fromJava = ASurfaceControl* (*)(JNIEnv*, jobject);
using PFN_ASurfaceControl_acquire = void (*)(ASurfaceControl*);
using PFN_ASurfaceControl_release = void (*)(ASurfaceControl*);
using PFN_SetPosition = void (*)(ASurfaceTransaction*,
                                 ASurfaceControl*,
                                 int32_t,
                                 int32_t);
using PFN_SetScale = void (*)(ASurfaceTransaction*,
                              ASurfaceControl*,
                              float,
                              float);
using PFN_SetCrop = void (*)(ASurfaceTransaction*,
                             ASurfaceControl*,
                             const ARect&);
using PFN_SetVisibility = void (*)(ASurfaceTransaction*,
                                   ASurfaceControl*,
                                   enum ASurfaceTransactionVisibility);
using PFN_SetZOrder = void (*)(ASurfaceTransaction*, ASurfaceControl*, int32_t);
using PFN_SetBuffer = void (*)(ASurfaceTransaction*,
                               ASurfaceControl*,
                               AHardwareBuffer*,
                               int);
using PFN_SetBufferTransparency =
    void (*)(ASurfaceTransaction*,
             ASurfaceControl*,
             enum ASurfaceTransactionTransparency);
using PFN_TxCreate = ASurfaceTransaction* (*)();
using PFN_TxApply = void (*)(ASurfaceTransaction*);
using PFN_TxDelete = void (*)(ASurfaceTransaction*);
using PFN_TxSetOnComplete = void (*)(ASurfaceTransaction*,
                                     void*,
                                     ASurfaceTransaction_OnComplete);

using PFN_AIR_newWithUsage = media_status_t (*)(int32_t,
                                                int32_t,
                                                int32_t,
                                                uint64_t,
                                                int32_t,
                                                AImageReader**);
using PFN_AIR_setListener = media_status_t (*)(AImageReader*,
                                               AImageReader_ImageListener*);
using PFN_AIR_getWindow = media_status_t (*)(AImageReader*, ANativeWindow**);
using PFN_AIR_acquireNextAsync = media_status_t (*)(AImageReader*,
                                                    AImage**,
                                                    int*);
using PFN_AIR_delete = void (*)(AImageReader*);
using PFN_AI_getAhb = media_status_t (*)(const AImage*, AHardwareBuffer**);
using PFN_AI_deleteAsync = void (*)(AImage*, int);
using PFN_AI_delete = void (*)(AImage*);

struct PatternFProcs {
  bool ok = false;
  fml::RefPtr<fml::NativeLibrary> lib_android;
  fml::RefPtr<fml::NativeLibrary> lib_media;
  PFN_ASurfaceControl_fromJava sc_from_java = nullptr;
  PFN_ASurfaceControl_acquire sc_acquire = nullptr;
  PFN_ASurfaceControl_release sc_release = nullptr;
  PFN_SetPosition set_pos = nullptr;
  PFN_SetScale set_scale = nullptr;
  PFN_SetCrop set_crop = nullptr;
  PFN_SetVisibility set_vis = nullptr;
  PFN_SetZOrder set_z = nullptr;
  PFN_SetBuffer set_buf = nullptr;
  PFN_SetBufferWithRelease set_buf_rel = nullptr;
  PFN_SetBufferTransparency set_trans = nullptr;
  PFN_TxCreate tx_create = nullptr;
  PFN_TxApply tx_apply = nullptr;
  PFN_TxDelete tx_delete = nullptr;
  PFN_TxSetOnComplete tx_on_complete = nullptr;

  PFN_AIR_newWithUsage air_new = nullptr;
  PFN_AIR_setListener air_set_listener = nullptr;
  PFN_AIR_getWindow air_get_window = nullptr;
  PFN_AIR_acquireNextAsync air_acquire_next_async = nullptr;
  PFN_AIR_delete air_delete = nullptr;
  PFN_AI_getAhb ai_get_ahb = nullptr;
  PFN_AI_deleteAsync ai_delete_async = nullptr;
  PFN_AI_delete ai_delete = nullptr;

  PatternFProcs() {
    lib_android = fml::NativeLibrary::Create("libandroid.so");
    lib_media = fml::NativeLibrary::Create("libmediandk.so");
    if (!lib_android || !lib_media) {
      return;
    }
    auto res_a = [&](auto& fn, const char* name) {
      using T = std::remove_reference_t<decltype(fn)>;
      fn = lib_android->ResolveFunction<T>(name).value_or(nullptr);
    };
    auto res_m = [&](auto& fn, const char* name) {
      using T = std::remove_reference_t<decltype(fn)>;
      fn = lib_media->ResolveFunction<T>(name).value_or(nullptr);
    };
    res_a(sc_from_java, "ASurfaceControl_fromJava");
    res_a(sc_acquire, "ASurfaceControl_acquire");
    res_a(sc_release, "ASurfaceControl_release");
    res_a(set_pos, "ASurfaceTransaction_setPosition");
    res_a(set_scale, "ASurfaceTransaction_setScale");
    res_a(set_crop, "ASurfaceTransaction_setCrop");
    res_a(set_vis, "ASurfaceTransaction_setVisibility");
    res_a(set_z, "ASurfaceTransaction_setZOrder");
    res_a(set_buf, "ASurfaceTransaction_setBuffer");
    res_a(set_buf_rel, "ASurfaceTransaction_setBufferWithRelease");
    res_a(set_trans, "ASurfaceTransaction_setBufferTransparency");
    res_a(tx_create, "ASurfaceTransaction_create");
    res_a(tx_apply, "ASurfaceTransaction_apply");
    res_a(tx_delete, "ASurfaceTransaction_delete");
    res_a(tx_on_complete, "ASurfaceTransaction_setOnComplete");

    res_m(air_new, "AImageReader_newWithUsage");
    res_m(air_set_listener, "AImageReader_setImageListener");
    res_m(air_get_window, "AImageReader_getWindow");
    res_m(air_acquire_next_async, "AImageReader_acquireNextImageAsync");
    res_m(air_delete, "AImageReader_delete");
    res_m(ai_get_ahb, "AImage_getHardwareBuffer");
    res_m(ai_delete_async, "AImage_deleteAsync");
    res_m(ai_delete, "AImage_delete");

    ok = sc_from_java && sc_acquire && sc_release && set_pos && set_scale &&
         set_crop && set_vis && set_z && set_buf && tx_create && tx_apply &&
         tx_delete && air_new && air_set_listener && air_get_window &&
         air_acquire_next_async && air_delete && ai_get_ahb &&
         ai_delete_async && ai_delete;
  }
};

const PatternFProcs& Procs() {
  static PatternFProcs g_procs;
  return g_procs;
}

// Drain queued buffers via AImageReader_acquireNextImageAsync rather than
// AImageReader_acquireLatestImageAsync. In AOSP
// frameworks/av/media/ndk/NdkImageReader.cpp:625-645, acquireLatestImage
// reuses the same `int* acquireFenceFd` pointer across loop iterations,
// leaking the earlier fd and passing the *newer* image's fd into
// prevImage->close(*acquireFenceFd) (double-close / fdsan abort).
media_status_t AcquireLatestSafe(AImageReader* reader,
                                 AImage** out_image,
                                 int* out_fence_fd) {
  *out_image = nullptr;
  *out_fence_fd = -1;
  AImage* latest = nullptr;
  int latest_fd = -1;
  media_status_t last_st = AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE;
  while (true) {
    AImage* next = nullptr;
    int next_fd = -1;
    media_status_t st = Procs().air_acquire_next_async(reader, &next, &next_fd);
    if (st != AMEDIA_OK || next == nullptr) {
      if (next_fd >= 0) {
        close(next_fd);
      }
      last_st = st;
      break;
    }
    if (latest != nullptr) {
      if (latest_fd >= 0) {
        Procs().ai_delete_async(latest, latest_fd);
      } else {
        Procs().ai_delete(latest);
      }
    }
    latest = next;
    latest_fd = next_fd;
  }
  if (latest != nullptr) {
    *out_image = latest;
    *out_fence_fd = latest_fd;
    return AMEDIA_OK;
  }
  return last_st;
}

struct StagedFrameTx {
  bool active = false;
  bool root_opaque = true;
  std::vector<PatternFTxOp> ops;
};
thread_local StagedFrameTx g_staged_tx;

struct ListenerCtx {
  int64_t view_id;
  std::atomic<bool> alive{true};
};

void OnAImageAvailableThunk(void* ctx, AImageReader*) {
  auto* lctx = reinterpret_cast<ListenerCtx*>(ctx);
  if (lctx && lctx->alive.load(std::memory_order_acquire)) {
    PatternFRegistry::Get().OnImageAvailable(lctx->view_id);
  }
}

uint64_t BaseDualUsage() {
  return AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
         AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
         AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
}

// JNI glue methods for PatternFHostView.
jboolean JniIsEnabled(JNIEnv*, jclass) {
  return PatternFRegistry::Get().IsEnabled() ? JNI_TRUE : JNI_FALSE;
}

jobject JniCreateOrResizeReader(JNIEnv* env,
                                jclass,
                                jlong view_id,
                                jint width,
                                jint height,
                                jint max_images) {
  return PatternFRegistry::Get().CreateOrResizeReader(env, view_id, width,
                                                      height, max_images);
}

void JniRegisterSurfaceControls(JNIEnv* env,
                                jclass,
                                jlong view_id,
                                jobject container_sc,
                                jobject ui_sc,
                                jboolean has_sv,
                                jboolean is_opaque) {
  PatternFRegistry::Get().RegisterSurfaceControls(env, view_id, container_sc,
                                                  ui_sc, has_sv == JNI_TRUE,
                                                  is_opaque == JNI_TRUE);
}

void JniUpdateViewFlags(JNIEnv*,
                        jclass,
                        jlong view_id,
                        jboolean has_sv,
                        jboolean is_opaque) {
  PatternFRegistry::Get().UpdateViewFlags(view_id, has_sv == JNI_TRUE,
                                          is_opaque == JNI_TRUE);
}

void JniUnregisterView(JNIEnv*, jclass, jlong view_id) {
  PatternFRegistry::Get().UnregisterView(view_id);
}

jboolean JniIsPointInVisualBounds(JNIEnv*,
                                  jclass,
                                  jlong view_id,
                                  jfloat x,
                                  jfloat y) {
  return PatternFRegistry::Get().IsPointInVisualBounds(view_id, x, y)
             ? JNI_TRUE
             : JNI_FALSE;
}

jint JniGetModeCode(JNIEnv*, jclass) {
  return static_cast<jint>(PatternFRegistry::Get().GetMode());
}
#endif  // FML_OS_ANDROID

constexpr size_t kMaxVkCacheEntries = 6;
constexpr int32_t kSettleFramesThreshold = 2;

}  // namespace

struct PatternFReaderHolder {
  AImageReader* reader = nullptr;
#if FML_OS_ANDROID
  std::shared_ptr<ListenerCtx> listener_ctx;
#endif

  ~PatternFReaderHolder() {
#if FML_OS_ANDROID
    if (listener_ctx) {
      listener_ctx->alive.store(false, std::memory_order_release);
    }
    if (reader != nullptr) {
      Procs().air_set_listener(reader, nullptr);
      Procs().air_delete(reader);
      reader = nullptr;
    }
#endif
  }
};

PatternFSharedImage::PatternFSharedImage(
    AImage* img,
    AHardwareBuffer* buf,
    uint64_t id,
    int acq_fd,
    std::shared_ptr<PatternFReaderHolder> holder)
    : image(img),
      ahb(buf),
      ahb_id(id),
      acquire_fence_fd(acq_fd),
      reader_holder(std::move(holder)) {}

PatternFSharedImage::~PatternFSharedImage() {
#if FML_OS_ANDROID
  if (image != nullptr) {
    int rel_fd = release_fence_fd;
    release_fence_fd = -1;
    if (rel_fd < 0 && acquire_fence_fd >= 0) {
      // Never presented/released by a consumer; hand the acquire fence back so
      // AImageReader waits for the producer before recycling this buffer slot.
      rel_fd = acquire_fence_fd;
      acquire_fence_fd = -1;
    }
    if (rel_fd >= 0) {
      Procs().ai_delete_async(image, rel_fd);
    } else {
      Procs().ai_delete(image);
    }
    image = nullptr;
  }
  if (acquire_fence_fd >= 0) {
    close(acquire_fence_fd);
    acquire_fence_fd = -1;
  }
  if (release_fence_fd >= 0) {
    close(release_fence_fd);
    release_fence_fd = -1;
  }
#endif
}

int PatternFSharedImage::DupAcquireFence() const {
#if FML_OS_ANDROID
  if (acquire_fence_fd < 0) {
    return -1;
  }
  return dup(acquire_fence_fd);
#else
  return -1;
#endif
}

void PatternFSharedImage::RecordReleaseFence(int fd) {
#if FML_OS_ANDROID
  if (fd < 0) {
    return;
  }
  std::lock_guard<std::mutex> lk(fence_mu);
  if (release_fence_fd >= 0) {
    // Only keep the most recent SF release fence; close prior fd.
    close(release_fence_fd);
  }
  release_fence_fd = fd;
#endif
}

PatternFRegistry& PatternFRegistry::Get() {
  static PatternFRegistry g_instance;
  return g_instance;
}

#if FML_OS_ANDROID
bool PatternFRegistry::Register(JNIEnv* env) {
  jclass clazz = env->FindClass("io/flutter/plugin/platform/PatternFHostView");
  if (clazz == nullptr) {
    env->ExceptionClear();
    return false;
  }
  static const JNINativeMethod kMethods[] = {
      {"nativeIsEnabled", "()Z", reinterpret_cast<void*>(&JniIsEnabled)},
      {"nativeGetModeCode", "()I", reinterpret_cast<void*>(&JniGetModeCode)},
      {"nativeCreateOrResizeReader", "(JIII)Landroid/view/Surface;",
       reinterpret_cast<void*>(&JniCreateOrResizeReader)},
      {"nativeRegisterSurfaceControls",
       "(JLandroid/view/SurfaceControl;Landroid/view/SurfaceControl;ZZ)V",
       reinterpret_cast<void*>(&JniRegisterSurfaceControls)},
      {"nativeUpdateViewFlags", "(JZZ)V",
       reinterpret_cast<void*>(&JniUpdateViewFlags)},
      {"nativeUnregisterView", "(J)V",
       reinterpret_cast<void*>(&JniUnregisterView)},
      {"nativeIsPointInVisualBounds", "(JFF)Z",
       reinterpret_cast<void*>(&JniIsPointInVisualBounds)},
  };
  return env->RegisterNatives(clazz, kMethods, std::size(kMethods)) == 0;
}
#endif

PatternFMode PatternFRegistry::GetMode() const {
#if FML_OS_ANDROID
  if (android_get_device_api_level() < 34 || !Procs().ok) {
    return PatternFMode::kDisabled;
  }
  char val[PROP_VALUE_MAX] = {};
  int len = __system_property_get("debug.flutter.pv_pattern_f", val);
  if (len <= 0 || val[0] == '0') {
    return PatternFMode::kDisabled;
  }
  if (strcmp(val, "inline") == 0 || strcmp(val, "2") == 0) {
    return PatternFMode::kForceInline;
  }
  if (strcmp(val, "underlay") == 0 || strcmp(val, "3") == 0) {
    return PatternFMode::kForceUnderlay;
  }
  return PatternFMode::kDual;
#else
  return PatternFMode::kDisabled;
#endif
}

int PatternFRegistry::GetMaxUnderlayPlanes() const {
#if FML_OS_ANDROID
  char val[PROP_VALUE_MAX] = {};
  int len = __system_property_get("debug.flutter.pv_pattern_f_k", val);
  if (len > 0) {
    return std::atoi(val);
  }
#endif
  return 4;
}

void PatternFRegistry::InitFromVulkanContext(
    const impeller::ContextVK& context_vk) {
#if FML_OS_ANDROID
  if (vk_usage_initialized_.exchange(true)) {
    return;
  }
  uint64_t usage = BaseDualUsage();
  char prop[PROP_VALUE_MAX] = {};
  bool allow_opt =
      __system_property_get("debug.flutter.pv_pattern_f_ubwc", prop) <= 0 ||
      prop[0] != '0';
  if (allow_opt) {
    namespace vk = impeller::vk;
    vk::PhysicalDeviceExternalImageFormatInfo ext_info;
    ext_info.handleType =
        vk::ExternalMemoryHandleTypeFlagBits::eAndroidHardwareBufferANDROID;
    vk::PhysicalDeviceImageFormatInfo2 info;
    info.pNext = &ext_info;
    info.format = vk::Format::eR8G8B8A8Unorm;
    info.type = vk::ImageType::e2D;
    info.tiling = vk::ImageTiling::eOptimal;
    info.usage = vk::ImageUsageFlagBits::eColorAttachment |
                 vk::ImageUsageFlagBits::eSampled |
                 vk::ImageUsageFlagBits::eTransferSrc;
    vk::AndroidHardwareBufferUsageANDROID ahb_usage;
    vk::ExternalImageFormatProperties ext_props;
    ext_props.pNext = &ahb_usage;
    vk::ImageFormatProperties2 out;
    out.pNext = &ext_props;
    if (context_vk.GetPhysicalDevice().getImageFormatProperties2(&info, &out) ==
        vk::Result::eSuccess) {
      uint64_t candidate = usage | ahb_usage.androidHardwareBufferUsage;
      AHardwareBuffer_Desc test_desc{};
      test_desc.width = 64;
      test_desc.height = 64;
      test_desc.layers = 1;
      test_desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
      test_desc.usage = candidate;
      const auto& pt = impeller::android::GetProcTable();
      if (pt.AHardwareBuffer_isSupported &&
          pt.AHardwareBuffer_isSupported(&test_desc)) {
        usage = candidate;
      }
    }
  }
  optimal_dual_usage_.store(usage);
  FML_LOG(IMPORTANT) << "PatternF optimal_dual_usage=0x" << std::hex << usage
                     << std::dec;
#endif
}

void PatternFRegistry::SetScheduleFrameCallback(std::function<void()> cb) {
  std::lock_guard<std::mutex> lk(mu_);
  schedule_frame_cb_ = std::move(cb);
}

PatternFRegistry::ViewStateSnapshot PatternFRegistry::GetSnapshot(
    int64_t view_id) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it == entries_.end()) {
    return {};
  }
  const auto& e = it->second;
  return {
      .registered = (e->container_sc != nullptr),
      .has_surface_view = e->has_surface_view,
      .is_opaque_hint = e->is_opaque_hint,
      .has_buffer =
          (e->current_image != nullptr || e->has_pending_reader_frame.load()),
      .width = e->width,
      .height = e->height,
  };
}

std::shared_ptr<PatternFSharedImage> PatternFRegistry::AcquireCurrentImage(
    int64_t view_id,
    bool* out_is_new) {
  if (out_is_new) {
    *out_is_new = false;
  }
#if FML_OS_ANDROID
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it == entries_.end()) {
    return nullptr;
  }
  auto& e = it->second;
  if (e->reader_holder != nullptr && e->reader_holder->reader != nullptr &&
      e->has_pending_reader_frame.exchange(false, std::memory_order_acq_rel)) {
    AImage* img = nullptr;
    int acq_fd = -1;
    media_status_t st =
        AcquireLatestSafe(e->reader_holder->reader, &img, &acq_fd);
    if (st == AMEDIA_OK && img != nullptr) {
      AHardwareBuffer* ahb = nullptr;
      if (Procs().ai_get_ahb(img, &ahb) == AMEDIA_OK && ahb != nullptr) {
        uint64_t id =
            impeller::android::HardwareBuffer::GetSystemUniqueID(ahb).value_or(
                reinterpret_cast<uint64_t>(ahb));
        e->current_image = std::make_shared<PatternFSharedImage>(
            img, ahb, id, acq_fd, e->reader_holder);
        e->image_dirty_for_sink1 = true;
        if (out_is_new) {
          *out_is_new = true;
        }
      } else {
        if (acq_fd >= 0) {
          close(acq_fd);
        }
        Procs().ai_delete(img);
      }
    }
  }
  return e->current_image;
#else
  return nullptr;
#endif
}

PatternFInlineFrame PatternFRegistry::PrepareInlineImage(
    int64_t view_id,
    const std::shared_ptr<PatternFSharedImage>& shared,
    const std::shared_ptr<impeller::ContextVK>& context_vk) {
  PatternFInlineFrame out;
#if FML_OS_ANDROID
  if (!shared || !shared->ahb || !context_vk) {
    return out;
  }
  sk_sp<DlImage> cached;
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(view_id);
    if (it != entries_.end()) {
      for (const auto& [id, img] : it->second->vk_cache) {
        if (id == shared->ahb_id) {
          cached = img;
          break;
        }
      }
    }
  }
  if (!cached) {
    auto hb_desc = impeller::android::HardwareBuffer::Describe(shared->ahb);
    if (!hb_desc.has_value()) {
      return out;
    }
    auto source = std::make_shared<impeller::AHBTextureSourceVK>(
        context_vk, shared->ahb, hb_desc.value());
    if (!source->IsValid()) {
      return out;
    }
    auto texture = std::make_shared<impeller::TextureVK>(context_vk, source);
    auto cmd_buf = context_vk->CreateCommandBuffer();
    if (cmd_buf) {
      auto& cmd_vk = impeller::CommandBufferVK::Cast(*cmd_buf);
      impeller::BarrierVK barrier;
      barrier.cmd_buffer = cmd_vk.GetCommandBuffer();
      barrier.src_access = impeller::vk::AccessFlagBits::eColorAttachmentWrite |
                           impeller::vk::AccessFlagBits::eTransferWrite;
      barrier.src_stage =
          impeller::vk::PipelineStageFlagBits::eColorAttachmentOutput |
          impeller::vk::PipelineStageFlagBits::eTransfer;
      barrier.dst_access = impeller::vk::AccessFlagBits::eShaderRead;
      barrier.dst_stage = impeller::vk::PipelineStageFlagBits::eFragmentShader;
      barrier.new_layout = impeller::vk::ImageLayout::eShaderReadOnlyOptimal;
      if (texture->SetLayout(barrier)) {
        (void)context_vk->GetCommandQueue()->Submit({cmd_buf});
      }
    }
    cached = impeller::DlImageImpeller::Make(texture);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(view_id);
    if (it != entries_.end()) {
      auto& cache = it->second->vk_cache;
      if (cache.size() >= kMaxVkCacheEntries) {
        cache.erase(cache.begin());
      }
      cache.emplace_back(shared->ahb_id, cached);
    }
  }
  out.image = std::move(cached);
  out.shared = shared;
  int fd = shared->DupAcquireFence();
  if (fd >= 0) {
    out.acquire_fence = fml::UniqueFD(fd);
  }
#endif
  return out;
}

bool PatternFRegistry::RecordFramePlacement(int64_t view_id,
                                            PatternFSink sink,
                                            int32_t x,
                                            int32_t y,
                                            int32_t w,
                                            int32_t h,
                                            bool* out_needs_settle_sync) {
  if (out_needs_settle_sync) {
    *out_needs_settle_sync = false;
  }
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it == entries_.end()) {
    return false;
  }
  auto& e = it->second;
  const bool sink_changed = (e->last_sink != sink);
  if (sink_changed) {
    FML_LOG(IMPORTANT) << "PatternF view=" << view_id << " sink="
                       << (sink == PatternFSink::kUnderlaySc ? "underlay"
                                                             : "inline");
  }
  bool moved = (e->last_x != x || e->last_y != y || e->last_w != w ||
                e->last_h != h || sink_changed);
  e->last_sink = sink;
  e->last_x = x;
  e->last_y = y;
  e->last_w = w;
  e->last_h = h;
  if (moved) {
    e->stationary_frames = 0;
  } else {
    e->stationary_frames++;
    if (e->stationary_frames == kSettleFramesThreshold &&
        (e->settled_x != x || e->settled_y != y)) {
      e->settled_x = x;
      e->settled_y = y;
      if (out_needs_settle_sync) {
        *out_needs_settle_sync = true;
      }
    }
  }
  return moved;
}

void PatternFRegistry::StageFrameTransactionOps(std::vector<PatternFTxOp> ops,
                                                bool root_opaque) {
#if FML_OS_ANDROID
  g_staged_tx.active = true;
  g_staged_tx.root_opaque = root_opaque;
  g_staged_tx.ops = std::move(ops);
#endif
}

void PatternFRegistry::ClearStagedTransactionOps() {
#if FML_OS_ANDROID
  g_staged_tx.active = false;
  g_staged_tx.ops.clear();
#endif
}

void PatternFRegistry::EncodeOpsIntoTransaction(
    ASurfaceTransaction* tx,
    const std::vector<PatternFTxOp>& ops,
    std::vector<std::function<void(ASurfaceTransactionStats*)>>&
        out_on_complete) {
#if FML_OS_ANDROID
  const auto& p = Procs();
  std::lock_guard<std::mutex> lk(mu_);
  for (const PatternFTxOp& op : ops) {
    auto it = entries_.find(op.view_id);
    if (it == entries_.end()) {
      continue;
    }
    auto& e = it->second;
    if (!e->container_sc) {
      continue;
    }
    if (!op.visible) {
      p.set_vis(tx, e->container_sc, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
      continue;
    }
    p.set_pos(tx, e->container_sc, op.x, op.y);
    p.set_scale(tx, e->container_sc, op.scale_x, op.scale_y);
    p.set_z(tx, e->container_sc, op.z);
    if (op.has_crop && op.crop_r >= op.crop_l && op.crop_b >= op.crop_t) {
      ARect r{op.crop_l, op.crop_t, op.crop_r, op.crop_b};
      p.set_crop(tx, e->container_sc, r);
    } else {
      // ASurfaceTransaction_setCrop aborts on invalid rects (right < left) via
      // CHECK_VALID_RECT (surface_control.cpp:493). Reset to full local bounds.
      int32_t w = e->width > 0 ? e->width : std::max<int32_t>(1, e->last_w);
      int32_t h = e->height > 0 ? e->height : std::max<int32_t>(1, e->last_h);
      ARect full{0, 0, w, h};
      p.set_crop(tx, e->container_sc, full);
    }
    if (op.push_buffer && op.buffer_to_push && op.buffer_to_push->ahb &&
        e->ui_sc && (e->image_dirty_for_sink1 || !e->ever_pushed_to_sink1)) {
      int acq_fd = op.buffer_to_push->DupAcquireFence();
      if (p.set_buf_rel != nullptr) {
        auto* holder =
            new std::shared_ptr<PatternFSharedImage>(op.buffer_to_push);
        p.set_buf_rel(
            tx, e->ui_sc, op.buffer_to_push->ahb, acq_fd, holder,
            [](void* ctx, int rel_fd) {
              auto* h =
                  reinterpret_cast<std::shared_ptr<PatternFSharedImage>*>(ctx);
              if (*h) {
                (*h)->RecordReleaseFence(rel_fd);
              } else if (rel_fd >= 0) {
                close(rel_fd);
              }
              delete h;
            });
      } else {
        p.set_buf(tx, e->ui_sc, op.buffer_to_push->ahb, acq_fd);
        auto prev = std::move(e->displayed_sink1_image);
        e->displayed_sink1_image = op.buffer_to_push;
        if (prev) {
          ASurfaceControl* ui_sc_raw = e->ui_sc;
          p.sc_acquire(ui_sc_raw);
          out_on_complete.push_back(
              [prev, ui_sc_raw](ASurfaceTransactionStats* stats) mutable {
                if (stats != nullptr) {
                  const auto& pt = impeller::android::GetProcTable();
                  if (pt.ASurfaceTransactionStats_getPreviousReleaseFenceFd) {
                    int rfd =
                        pt.ASurfaceTransactionStats_getPreviousReleaseFenceFd(
                            stats, ui_sc_raw);
                    prev->RecordReleaseFence(rfd);
                  }
                }
                Procs().sc_release(ui_sc_raw);
                prev.reset();
              });
        }
      }
      e->image_dirty_for_sink1 = false;
      e->ever_pushed_to_sink1 = true;
    }
    p.set_vis(tx, e->container_sc, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
  }
#endif
}

#if FML_OS_ANDROID
impeller::android::SurfaceTransaction
PatternFRegistry::TakeOrCreateFrameTransaction() {
  impeller::android::SurfaceTransaction tx;
  if (!g_staged_tx.active || !tx.IsValid()) {
    return tx;
  }
  auto ops = std::move(g_staged_tx.ops);
  bool root_opaque = g_staged_tx.root_opaque;
  g_staged_tx.active = false;
  g_staged_tx.ops.clear();

  tx.SetNextContentsTransparency(root_opaque);
  std::vector<std::function<void(ASurfaceTransactionStats*)>> cbs;
  ASurfaceTransaction* raw_tx = tx.GetNativeHandle();
  if (raw_tx != nullptr) {
    EncodeOpsIntoTransaction(raw_tx, ops, cbs);
  }
  for (auto& cb : cbs) {
    tx.AddOnCompleteCallback(std::move(cb));
  }
  return tx;
}

jobject PatternFRegistry::CreateOrResizeReader(JNIEnv* env,
                                               int64_t view_id,
                                               int32_t width,
                                               int32_t height,
                                               int32_t max_images) {
  if (!Procs().ok || width <= 0 || height <= 0) {
    return nullptr;
  }
  uint64_t usage = optimal_dual_usage_.load();
  if (usage == 0) {
    usage = BaseDualUsage();
  }
  AImageReader* new_reader = nullptr;
  media_status_t st = Procs().air_new(width, height, AIMAGE_FORMAT_RGBA_8888,
                                      usage, max_images, &new_reader);
  if (st != AMEDIA_OK || !new_reader) {
    // Fallback to base usage if driver-optimal usage is rejected.
    st = Procs().air_new(width, height, AIMAGE_FORMAT_RGBA_8888,
                         BaseDualUsage(), max_images, &new_reader);
    if (st != AMEDIA_OK || !new_reader) {
      FML_LOG(ERROR) << "PatternF AImageReader_newWithUsage failed: " << st;
      return nullptr;
    }
  }
  auto holder = std::make_shared<PatternFReaderHolder>();
  holder->reader = new_reader;
  holder->listener_ctx = std::make_shared<ListenerCtx>();
  holder->listener_ctx->view_id = view_id;
  AImageReader_ImageListener listener{holder->listener_ctx.get(),
                                      &OnAImageAvailableThunk};
  Procs().air_set_listener(new_reader, &listener);

  ANativeWindow* window = nullptr;
  if (Procs().air_get_window(new_reader, &window) != AMEDIA_OK || !window) {
    return nullptr;
  }
  jobject surface = ANativeWindow_toSurface(env, window);

  std::shared_ptr<PatternFReaderHolder> old_holder;
  std::shared_ptr<PatternFSharedImage> old_current;
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto& e = entries_[view_id];
    if (!e) {
      e = std::make_shared<Entry>();
      e->view_id = view_id;
    }
    old_holder = std::move(e->reader_holder);
    old_current = std::move(e->current_image);
    if (old_holder && old_holder->listener_ctx) {
      old_holder->listener_ctx->alive.store(false, std::memory_order_release);
    }
    e->reader_holder = std::move(holder);
    e->width = width;
    e->height = height;
    e->vk_cache.clear();
    e->has_pending_reader_frame.store(false);
    e->image_dirty_for_sink1 = false;
  }
  // Destroy outside mutex; if SF/Impeller still hold an older AImage, its
  // shared_ptr keeps old_holder alive until released.
  old_current.reset();
  old_holder.reset();
  return surface;
}

void PatternFRegistry::RegisterSurfaceControls(JNIEnv* env,
                                               int64_t view_id,
                                               jobject container_sc_obj,
                                               jobject ui_sc_obj,
                                               bool has_surface_view,
                                               bool is_opaque_hint) {
  if (!Procs().ok) {
    return;
  }
  // ASurfaceControl_fromJava returns a newly owned reference (API 34+).
  ASurfaceControl* c_sc =
      container_sc_obj ? Procs().sc_from_java(env, container_sc_obj) : nullptr;
  ASurfaceControl* u_sc =
      ui_sc_obj ? Procs().sc_from_java(env, ui_sc_obj) : nullptr;
  std::function<void()> sched;
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto& e = entries_[view_id];
    if (!e) {
      e = std::make_shared<Entry>();
      e->view_id = view_id;
    }
    if (e->container_sc) {
      Procs().sc_release(e->container_sc);
    }
    if (e->ui_sc) {
      Procs().sc_release(e->ui_sc);
    }
    e->container_sc = c_sc;
    e->ui_sc = u_sc;
    e->has_surface_view = has_surface_view;
    e->is_opaque_hint = is_opaque_hint;
    e->ever_pushed_to_sink1 = false;
    sched = schedule_frame_cb_;
  }
  if (sched) {
    sched();
  }
}
#endif

void PatternFRegistry::UpdateViewFlags(int64_t view_id,
                                       bool has_surface_view,
                                       bool is_opaque_hint) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it != entries_.end()) {
    it->second->has_surface_view = has_surface_view;
    it->second->is_opaque_hint = is_opaque_hint;
  }
}

void PatternFRegistry::UnregisterView(int64_t view_id) {
#if FML_OS_ANDROID
  std::shared_ptr<Entry> removed;
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(view_id);
    if (it == entries_.end()) {
      return;
    }
    removed = std::move(it->second);
    entries_.erase(it);
  }
  if (removed->reader_holder && removed->reader_holder->listener_ctx) {
    removed->reader_holder->listener_ctx->alive.store(
        false, std::memory_order_release);
  }
  removed->current_image.reset();
  removed->displayed_sink1_image.reset();
  removed->vk_cache.clear();
  removed->reader_holder.reset();
  if (removed->container_sc) {
    Procs().sc_release(removed->container_sc);
    removed->container_sc = nullptr;
  }
  if (removed->ui_sc) {
    Procs().sc_release(removed->ui_sc);
    removed->ui_sc = nullptr;
  }
#endif
}

bool PatternFRegistry::IsPointInVisualBounds(int64_t view_id,
                                             float x,
                                             float y) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it == entries_.end()) {
    return true;
  }
  const auto& e = it->second;
  return x >= e->last_x && x <= e->last_x + e->last_w && y >= e->last_y &&
         y <= e->last_y + e->last_h;
}

void PatternFRegistry::OnImageAvailable(int64_t view_id) {
#if FML_OS_ANDROID
  TRACE_EVENT0("flutter", "PatternF::OnImageAvailable");
  std::function<void()> sched;
  bool pushed_directly = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(view_id);
    if (it == entries_.end()) {
      return;
    }
    auto& e = it->second;
    e->has_pending_reader_frame.store(true, std::memory_order_release);

    // Stationary Sink-1 pixel-only fast path: push directly to pvUiSc via
    // ASurfaceTransaction without waking Dart, Impeller, or ViewRootImpl!
    if (e->last_sink == PatternFSink::kUnderlaySc && e->ever_pushed_to_sink1 &&
        !e->has_surface_view &&
        e->stationary_frames >= kSettleFramesThreshold && e->ui_sc != nullptr &&
        e->reader_holder != nullptr && e->reader_holder->reader != nullptr &&
        Procs().set_buf_rel != nullptr) {
      AImage* img = nullptr;
      int acq_fd = -1;
      if (AcquireLatestSafe(e->reader_holder->reader, &img, &acq_fd) ==
              AMEDIA_OK &&
          img != nullptr) {
        AHardwareBuffer* ahb = nullptr;
        if (Procs().ai_get_ahb(img, &ahb) == AMEDIA_OK && ahb != nullptr) {
          uint64_t id =
              impeller::android::HardwareBuffer::GetSystemUniqueID(ahb)
                  .value_or(reinterpret_cast<uint64_t>(ahb));
          auto shared = std::make_shared<PatternFSharedImage>(
              img, ahb, id, acq_fd, e->reader_holder);
          e->current_image = shared;
          e->has_pending_reader_frame.store(false, std::memory_order_release);
          e->image_dirty_for_sink1 = false;

          int dup_fd = shared->DupAcquireFence();
          auto* holder = new std::shared_ptr<PatternFSharedImage>(shared);
          ASurfaceTransaction* tx = Procs().tx_create();
          Procs().set_buf_rel(
              tx, e->ui_sc, ahb, dup_fd, holder, [](void* ctx, int rel_fd) {
                auto* h =
                    reinterpret_cast<std::shared_ptr<PatternFSharedImage>*>(
                        ctx);
                if (*h) {
                  (*h)->RecordReleaseFence(rel_fd);
                } else if (rel_fd >= 0) {
                  close(rel_fd);
                }
                delete h;
              });
          Procs().tx_apply(tx);
          Procs().tx_delete(tx);
          pushed_directly = true;
        } else {
          if (acq_fd >= 0) {
            close(acq_fd);
          }
          Procs().ai_delete(img);
        }
      }
    }
    if (!pushed_directly) {
      sched = schedule_frame_cb_;
    }
  }
  if (sched) {
    sched();
  }
#endif
}

void PatternFRegistry::ClearImageCache(int64_t view_id) {
  std::lock_guard<std::mutex> lk(mu_);
  auto it = entries_.find(view_id);
  if (it != entries_.end()) {
    it->second->vk_cache.clear();
  }
}

}  // namespace flutter
