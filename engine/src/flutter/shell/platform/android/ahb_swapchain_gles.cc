// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/ahb_swapchain_gles.h"

#include <android/api-level.h>

#include <array>
#include <atomic>
#include <deque>
#include <optional>
#include <string_view>
#include <utility>

#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"
#include "flutter/fml/unique_fd.h"
#include "flutter/impeller/base/thread.h"
#include "flutter/impeller/base/validation.h"
#include "flutter/impeller/core/formats.h"
#include "flutter/impeller/core/texture_descriptor.h"
#include "flutter/impeller/renderer/backend/gles/context_gles.h"
#include "flutter/impeller/renderer/backend/gles/gles.h"
#include "flutter/impeller/renderer/backend/gles/proc_table_gles.h"
#include "flutter/impeller/renderer/backend/gles/reactor_gles.h"
#include "flutter/impeller/renderer/backend/gles/surface_gles.h"
#include "flutter/impeller/renderer/backend/gles/texture_gles.h"
#include "flutter/impeller/renderer/render_target.h"
#include "flutter/impeller/toolkit/android/hardware_buffer.h"
#include "flutter/impeller/toolkit/android/native_window.h"
#include "flutter/impeller/toolkit/android/proc_table.h"
#include "flutter/impeller/toolkit/android/surface_transaction.h"
#include "flutter/impeller/toolkit/android/surface_transaction_stats.h"
#include "flutter/impeller/toolkit/egl/egl.h"

namespace flutter {

namespace {

// Minimum Android SDK version for the SurfaceControl + AHB GLES swapchain,
// matching Vulkan's SurfaceControl swapchain gating.
constexpr int kMinApiLevelForAHBGlesSwapchain = 34;

// Maximum number of frames in flight on the GPU before CPU backpressure.
constexpr size_t kMaxFramesInFlight = 2u;

// Maximum number of presented frames still awaiting transaction completion
// before new frames are skipped (e.g., while the display is off).
constexpr uint64_t kMaxOutstandingPresents = 10u;

// Maximum number of idle hardware buffers kept in the recycling pool.
constexpr size_t kMaxPoolSize = 4u;

bool HasToken(const char* list, std::string_view token) {
  if (!list || token.empty()) {
    return false;
  }
  std::string_view view(list);
  size_t pos = 0;
  while (pos < view.size()) {
    while (pos < view.size() && view[pos] == ' ') {
      ++pos;
    }
    size_t end = view.find(' ', pos);
    if (end == std::string_view::npos) {
      end = view.size();
    }
    if (view.substr(pos, end - pos) == token) {
      return true;
    }
    pos = end;
  }
  return false;
}

struct EGLAHBProcs {
  PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
  PFNEGLCREATESYNCKHRPROC create_sync = nullptr;
  PFNEGLDESTROYSYNCKHRPROC destroy_sync = nullptr;
  PFNEGLWAITSYNCKHRPROC wait_sync = nullptr;
  PFNEGLCLIENTWAITSYNCKHRPROC client_wait_sync = nullptr;
  PFNEGLDUPNATIVEFENCEFDANDROIDPROC dup_native_fence_fd = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC egl_image_target_texture_2d = nullptr;
  bool valid = false;
};

EGLAHBProcs ResolveEGLAHBProcs(EGLDisplay display) {
  EGLAHBProcs procs;
  if (display == EGL_NO_DISPLAY) {
    return procs;
  }
  const char* egl_exts = ::eglQueryString(display, EGL_EXTENSIONS);
  if (!HasToken(egl_exts, "EGL_KHR_image_base") ||
      !HasToken(egl_exts, "EGL_ANDROID_image_native_buffer") ||
      !HasToken(egl_exts, "EGL_ANDROID_native_fence_sync")) {
    return procs;
  }

  procs.create_image = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(
      ::eglGetProcAddress("eglCreateImageKHR"));
  procs.destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
      ::eglGetProcAddress("eglDestroyImageKHR"));
  procs.create_sync = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(
      ::eglGetProcAddress("eglCreateSyncKHR"));
  procs.destroy_sync = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(
      ::eglGetProcAddress("eglDestroySyncKHR"));
  if (HasToken(egl_exts, "EGL_KHR_wait_sync")) {
    procs.wait_sync = reinterpret_cast<PFNEGLWAITSYNCKHRPROC>(
        ::eglGetProcAddress("eglWaitSyncKHR"));
  }
  procs.client_wait_sync = reinterpret_cast<PFNEGLCLIENTWAITSYNCKHRPROC>(
      ::eglGetProcAddress("eglClientWaitSyncKHR"));
  procs.dup_native_fence_fd =
      reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
          ::eglGetProcAddress("eglDupNativeFenceFDANDROID"));
  procs.egl_image_target_texture_2d =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
          ::eglGetProcAddress("glEGLImageTargetTexture2DOES"));

  procs.valid = procs.create_image != nullptr &&
                procs.destroy_image != nullptr &&
                procs.create_sync != nullptr && procs.destroy_sync != nullptr &&
                procs.client_wait_sync != nullptr &&
                procs.dup_native_fence_fd != nullptr &&
                procs.egl_image_target_texture_2d != nullptr;
  return procs;
}

class AHBTextureSourceGLES {
 public:
  AHBTextureSourceGLES(
      std::shared_ptr<AndroidContextGLImpeller> android_context,
      const EGLAHBProcs& procs,
      const impeller::android::HardwareBufferDescriptor& desc,
      const std::shared_ptr<impeller::TextureGLES>& depth_stencil)
      : android_context_(std::move(android_context)),
        display_(android_context_->GetEGLDisplayHandle()),
        destroy_image_proc_(procs.destroy_image) {
    TRACE_EVENT0("impeller", "AHBTextureSourceGLES::Create");
    auto impeller_ctx = android_context_->GetImpellerContext();
    if (!impeller_ctx || !procs.valid || display_ == EGL_NO_DISPLAY) {
      return;
    }

    backing_store_ = std::make_shared<impeller::android::HardwareBuffer>(desc);
    if (!backing_store_->IsValid()) {
      return;
    }

    EGLClientBuffer client_buffer =
        impeller::android::GetProcTable().eglGetNativeClientBufferANDROID(
            backing_store_->GetHandle());
    if (!client_buffer) {
      VALIDATION_LOG << "Could not get EGLClientBuffer from AHardwareBuffer.";
      return;
    }

    egl_image_ = procs.create_image(display_,                   //
                                    EGL_NO_CONTEXT,             //
                                    EGL_NATIVE_BUFFER_ANDROID,  //
                                    client_buffer,              //
                                    nullptr                     //
    );
    if (egl_image_ == EGL_NO_IMAGE_KHR) {
      impeller::egl::LogEGLError(__FILE__, __LINE__);
      return;
    }

    const auto& gl_context = impeller::ContextGLES::Cast(*impeller_ctx);
    const auto& reactor = gl_context.GetReactor();
    if (!reactor || !reactor->CanReactOnCurrentThread()) {
      return;
    }

    impeller::TextureDescriptor tex_desc;
    tex_desc.storage_mode = impeller::StorageMode::kDevicePrivate;
    tex_desc.type = impeller::TextureType::kTexture2DMultisample;
    tex_desc.sample_count = impeller::SampleCount::kCount4;
    tex_desc.format = impeller::PixelFormat::kR8G8B8A8UNormInt;
    tex_desc.size = desc.size;
    tex_desc.usage = impeller::TextureUsage::kRenderTarget;
    tex_desc.mip_count = 1u;

    texture_ = std::make_shared<impeller::TextureGLES>(reactor, tex_desc,
                                                       /*threadsafe=*/true);
    if (!texture_->IsValid()) {
      return;
    }
    texture_->MarkContentsInitialized();

    const std::optional<GLuint> gl_tex = texture_->GetGLHandle();
    if (!gl_tex.has_value()) {
      return;
    }

    const auto& gl = reactor->GetProcTable();
    gl.BindTexture(GL_TEXTURE_2D, gl_tex.value());
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    procs.egl_image_target_texture_2d(GL_TEXTURE_2D,
                                      static_cast<GLeglImageOES>(egl_image_));
    gl.BindTexture(GL_TEXTURE_2D, 0);

    // Pre-build and validate the cached FBO with 4x implicit-resolving MSAA.
    // If the driver does not support EXT_multisampled_render_to_texture on an
    // EGLImage-backed 2D texture, fail cleanly so the caller falls back to an
    // EGL window surface.
    const impeller::HandleGLES fbo_handle =
        reactor->CreateUntrackedHandle(impeller::HandleType::kFrameBuffer);
    texture_->SetCachedFBO(fbo_handle);
    const std::optional<GLuint> gl_fbo = reactor->GetGLHandle(fbo_handle);
    if (!gl_fbo.has_value()) {
      return;
    }

    gl.BindFramebuffer(GL_FRAMEBUFFER, gl_fbo.value());
    bool attached =
        texture_->SetAsFramebufferAttachment(
            GL_FRAMEBUFFER, impeller::TextureGLES::AttachmentType::kColor0, 0,
            0) &&
        depth_stencil->SetAsFramebufferAttachment(
            GL_FRAMEBUFFER, impeller::TextureGLES::AttachmentType::kDepth, 0,
            0) &&
        depth_stencil->SetAsFramebufferAttachment(
            GL_FRAMEBUFFER, impeller::TextureGLES::AttachmentType::kStencil, 0,
            0);
    const GLenum status =
        attached ? gl.CheckFramebufferStatus(GL_FRAMEBUFFER) : 0;
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);

    if (!attached || status != GL_FRAMEBUFFER_COMPLETE) {
      FML_LOG(WARNING)
          << "AHB GLES MSAA FBO incomplete (status=" << status
          << "), falling back to EGL window surface.";
      return;
    }

    texture_->SetCachedFBOSubresource(0, 0);
    is_valid_ = true;
  }

  ~AHBTextureSourceGLES() {
    // Schedule GL texture & FBO collection before destroying the EGLImageKHR
    // and releasing the AHardwareBuffer. |android_context_| stays alive until
    // the end of destruction so |display_| remains valid.
    texture_.reset();
    if (egl_image_ != EGL_NO_IMAGE_KHR && display_ != EGL_NO_DISPLAY &&
        destroy_image_proc_ != nullptr) {
      destroy_image_proc_(display_, egl_image_);
      egl_image_ = EGL_NO_IMAGE_KHR;
    }
  }

  bool IsValid() const { return is_valid_; }

  const impeller::android::HardwareBuffer* GetBackingStore() const {
    return backing_store_.get();
  }

  const std::shared_ptr<impeller::TextureGLES>& GetTexture() const {
    return texture_;
  }

 private:
  // Order matters: |texture_| is destroyed first, then |egl_image_|, then
  // |backing_store_|, and |android_context_| (owning EGLDisplay) last.
  std::shared_ptr<AndroidContextGLImpeller> android_context_;
  std::shared_ptr<impeller::android::HardwareBuffer> backing_store_;
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLImageKHR egl_image_ = EGL_NO_IMAGE_KHR;
  PFNEGLDESTROYIMAGEKHRPROC destroy_image_proc_ = nullptr;
  std::shared_ptr<impeller::TextureGLES> texture_;
  bool is_valid_ = false;

  FML_DISALLOW_COPY_AND_ASSIGN(AHBTextureSourceGLES);
};

class AHBTexturePoolGLES {
 public:
  struct PoolEntry {
    std::shared_ptr<AHBTextureSourceGLES> texture;
    fml::UniqueFD render_ready_fence;

    PoolEntry() = default;
    PoolEntry(std::shared_ptr<AHBTextureSourceGLES> tex, fml::UniqueFD fence)
        : texture(std::move(tex)), render_ready_fence(std::move(fence)) {}

    bool IsValid() const { return texture != nullptr; }
  };

  AHBTexturePoolGLES(
      std::shared_ptr<AndroidContextGLImpeller> android_context,
      EGLAHBProcs procs,
      impeller::android::HardwareBufferDescriptor desc,
      std::shared_ptr<impeller::TextureGLES> depth_stencil)
      : android_context_(std::move(android_context)),
        procs_(procs),
        desc_(desc),
        depth_stencil_(std::move(depth_stencil)) {
    is_valid_ = android_context_ && procs_.valid && desc_.IsAllocatable() &&
                depth_stencil_ && depth_stencil_->IsValid();
  }

  bool IsValid() const { return is_valid_; }

  bool Reserve(size_t count) {
    if (!is_valid_) {
      return false;
    }
    while (true) {
      {
        impeller::Lock lock(pool_mutex_);
        if (pool_.size() >= count) {
          return true;
        }
      }
      auto texture = CreateTexture();
      if (!texture) {
        return false;
      }
      Push(std::move(texture), {});
    }
  }

  PoolEntry Pop() {
    if (!is_valid_) {
      return {};
    }
    {
      impeller::Lock lock(pool_mutex_);
      if (!pool_.empty()) {
        PoolEntry entry = std::move(pool_.front());
        pool_.pop_front();
        return entry;
      }
    }
    auto texture = CreateTexture();
    if (!texture) {
      return {};
    }
    return PoolEntry(std::move(texture), {});
  }

  void Push(std::shared_ptr<AHBTextureSourceGLES> texture,
            fml::UniqueFD render_ready_fence) {
    if (!texture) {
      return;
    }
    impeller::Lock lock(pool_mutex_);
    pool_.emplace_back(std::move(texture), std::move(render_ready_fence));
    while (pool_.size() > kMaxPoolSize) {
      pool_.pop_front();
    }
  }

 private:
  std::shared_ptr<AHBTextureSourceGLES> CreateTexture() const {
    auto tex = std::make_shared<AHBTextureSourceGLES>(android_context_, procs_,
                                                      desc_, depth_stencil_);
    return tex->IsValid() ? tex : nullptr;
  }

  std::shared_ptr<AndroidContextGLImpeller> android_context_;
  EGLAHBProcs procs_;
  impeller::android::HardwareBufferDescriptor desc_;
  std::shared_ptr<impeller::TextureGLES> depth_stencil_;
  bool is_valid_ = false;

  impeller::Mutex pool_mutex_;
  std::deque<PoolEntry> pool_ IPLR_GUARDED_BY(pool_mutex_);

  FML_DISALLOW_COPY_AND_ASSIGN(AHBTexturePoolGLES);
};

}  // namespace

class AHBSwapchainImplGLES final
    : public std::enable_shared_from_this<AHBSwapchainImplGLES> {
 public:
  static std::shared_ptr<AHBSwapchainImplGLES> Create(
      std::shared_ptr<AndroidContextGLImpeller> android_context,
      std::weak_ptr<impeller::android::SurfaceControl> surface_control,
      const impeller::ISize& size,
      bool detached) {
    auto impl = std::shared_ptr<AHBSwapchainImplGLES>(new AHBSwapchainImplGLES(
        std::move(android_context), std::move(surface_control), size,
        detached));
    return impl->IsValid() ? impl : nullptr;
  }

  ~AHBSwapchainImplGLES() { DestroyFrameSyncs(); }

  void Teardown() {
    DiscardPendingPresent();
    DestroyFrameSyncs();
  }

  bool IsValid() const { return is_valid_; }

  bool IsDetached() const { return detached_; }

  const impeller::ISize& GetSize() const { return desc_.size; }

  std::unique_ptr<impeller::Surface> AcquireNextDrawable() {
    TRACE_EVENT0("impeller", "AHBSwapchainImplGLES::AcquireNextDrawable");
    if (!is_valid_) {
      return nullptr;
    }

    const uint64_t last_present_id = next_present_id_ - 1;
    const uint64_t outstanding_presents =
        last_present_id -
        last_completed_present_id_.load(std::memory_order_relaxed);
    if (outstanding_presents >= kMaxOutstandingPresents) {
      return nullptr;
    }

    frame_index_ = (frame_index_ + 1) % kMaxFramesInFlight;
    const EGLDisplay display = android_context_->GetEGLDisplayHandle();
    {
      impeller::Lock lock(syncs_mutex_);
      if (frame_syncs_[frame_index_] != EGL_NO_SYNC_KHR) {
        EGLSyncKHR sync = frame_syncs_[frame_index_];
        frame_syncs_[frame_index_] = EGL_NO_SYNC_KHR;
        procs_.client_wait_sync(display, sync, 0, EGL_FOREVER_KHR);
        procs_.destroy_sync(display, sync);
      }
    }

    // While detached, recycle any unpresented frame before popping so multiple
    // pre-window frames reuse a single AHB instead of allocating a second one.
    if (detached_ && pending_present_.has_value()) {
      DiscardPendingPresent();
    }

    auto pool_entry = pool_->Pop();
    if (!pool_entry.IsValid()) {
      VALIDATION_LOG << "Could not acquire AHB GLES texture source.";
      return nullptr;
    }

    // Wait on SurfaceFlinger's release fence (GPU-side if EGL_KHR_wait_sync is
    // available) before encoding commands targeting this recycled AHB.
    if (pool_entry.render_ready_fence.is_valid()) {
      const EGLint attribs[] = {
          EGL_SYNC_NATIVE_FENCE_FD_ANDROID,
          pool_entry.render_ready_fence.get(),
          EGL_NONE,
      };
      EGLSyncKHR sync = procs_.create_sync(
          display, EGL_SYNC_NATIVE_FENCE_ANDROID, attribs);
      if (sync != EGL_NO_SYNC_KHR) {
        // Per EGL_ANDROID_native_fence_sync, EGL owns the FD upon success.
        [[maybe_unused]] int released = pool_entry.render_ready_fence.release();
        if (procs_.wait_sync) {
          procs_.wait_sync(display, sync, 0);
        } else {
          procs_.client_wait_sync(display, sync, 0, EGL_FOREVER_KHR);
        }
        procs_.destroy_sync(display, sync);
      }
    }

    impeller::ColorAttachment color0;
    color0.texture = pool_entry.texture->GetTexture();
    color0.resolve_texture = pool_entry.texture->GetTexture();
    color0.clear_color = impeller::Color::DarkSlateGray();
    color0.load_action = impeller::LoadAction::kClear;
    color0.store_action = impeller::StoreAction::kMultisampleResolve;

    impeller::DepthAttachment depth0;
    depth0.texture = depth_stencil_texture_;
    depth0.clear_depth = 0u;
    depth0.load_action = impeller::LoadAction::kClear;
    depth0.store_action = impeller::StoreAction::kDontCare;

    impeller::StencilAttachment stencil0;
    stencil0.texture = depth_stencil_texture_;
    stencil0.clear_stencil = 0u;
    stencil0.load_action = impeller::LoadAction::kClear;
    stencil0.store_action = impeller::StoreAction::kDontCare;

    impeller::RenderTarget render_target;
    render_target.SetColorAttachment(color0, 0u);
    render_target.SetDepthAttachment(std::move(depth0));
    render_target.SetStencilAttachment(std::move(stencil0));

    return impeller::SurfaceGLES::WrapRenderTarget(
        [weak = weak_from_this(), texture = pool_entry.texture]() -> bool {
          auto thiz = weak.lock();
          if (!thiz) {
            return false;
          }
          return thiz->Present(texture);
        },
        render_target);
  }

  bool AttachSurfaceControl(
      std::weak_ptr<impeller::android::SurfaceControl> surface_control,
      bool present_pending) {
    auto control = surface_control.lock();
    if (!control || !control->IsValid()) {
      return false;
    }
    surface_control_ = std::move(surface_control);
    detached_ = false;
    if (!present_pending) {
      DiscardPendingPresent();
    }
    if (!pending_present_.has_value()) {
      return false;
    }
    PendingPresent pending = std::move(pending_present_.value());
    pending_present_.reset();
    return PresentToSurfaceControl(*control, std::move(pending.texture),
                                   std::move(pending.present_ready));
  }

  void DiscardPendingPresent() {
    if (!pending_present_.has_value()) {
      return;
    }
    pool_->Push(std::move(pending_present_->texture),
                std::move(pending_present_->present_ready));
    pending_present_.reset();
  }

 private:
  struct PendingPresent {
    std::shared_ptr<AHBTextureSourceGLES> texture;
    fml::UniqueFD present_ready;
  };

  AHBSwapchainImplGLES(
      std::shared_ptr<AndroidContextGLImpeller> android_context,
      std::weak_ptr<impeller::android::SurfaceControl> surface_control,
      const impeller::ISize& size,
      bool detached)
      : android_context_(std::move(android_context)),
        surface_control_(std::move(surface_control)),
        detached_(detached) {
    if (!android_context_ || !android_context_->IsValid()) {
      return;
    }
    auto impeller_ctx = android_context_->GetImpellerContext();
    if (!impeller_ctx || !impeller_ctx->IsValid()) {
      return;
    }
    const EGLDisplay display = android_context_->GetEGLDisplayHandle();
    procs_ = ResolveEGLAHBProcs(display);
    if (!procs_.valid) {
      return;
    }

    desc_ =
        impeller::android::HardwareBufferDescriptor::MakeForSwapchainImage(
            size);
    if (!desc_.IsAllocatable()) {
      return;
    }

    const auto& gl_context = impeller::ContextGLES::Cast(*impeller_ctx);
    const auto& reactor = gl_context.GetReactor();

    impeller::TextureDescriptor ds_desc;
    ds_desc.storage_mode = impeller::StorageMode::kDeviceTransient;
    ds_desc.type = impeller::TextureType::kTexture2DMultisample;
    ds_desc.sample_count = impeller::SampleCount::kCount4;
    ds_desc.format =
        impeller_ctx->GetCapabilities()->GetDefaultDepthStencilFormat();
    ds_desc.size = desc_.size;
    ds_desc.usage = impeller::TextureUsage::kRenderTarget;
    ds_desc.mip_count = 1u;
    depth_stencil_texture_ = std::make_shared<impeller::TextureGLES>(
        reactor, ds_desc, /*threadsafe=*/true);
    if (!depth_stencil_texture_->IsValid()) {
      return;
    }

    pool_ = std::make_shared<AHBTexturePoolGLES>(
        android_context_, procs_, desc_, depth_stencil_texture_);
    if (!pool_->IsValid()) {
      return;
    }

    // Reserve and FBO-validate 1 AHB upfront so any driver incompatibility
    // fails here and falls back cleanly to EGLWindowSurface, and detached
    // swapchains have AHB #1 ready before Frame 1 arrives.
    if (!pool_->Reserve(1u)) {
      return;
    }

    if (detached_) {
      is_valid_ = true;
      return;
    }
    auto control = surface_control_.lock();
    is_valid_ = control && control->IsValid();
  }

  void DestroyFrameSyncs() {
    if (!android_context_ || !procs_.destroy_sync) {
      return;
    }
    const EGLDisplay display = android_context_->GetEGLDisplayHandle();
    if (display == EGL_NO_DISPLAY) {
      return;
    }
    impeller::Lock lock(syncs_mutex_);
    for (EGLSyncKHR& sync : frame_syncs_) {
      if (sync != EGL_NO_SYNC_KHR) {
        procs_.destroy_sync(display, sync);
        sync = EGL_NO_SYNC_KHR;
      }
    }
  }

  bool Present(const std::shared_ptr<AHBTextureSourceGLES>& texture) {
    TRACE_EVENT0("impeller", "AHBSwapchainImplGLES::Present");
    auto control = surface_control_.lock();
    if (!detached_ && (!control || !control->IsValid())) {
      VALIDATION_LOG << "Surface control died before GLES AHB image could be "
                        "presented.";
      return false;
    }
    if (!texture) {
      return false;
    }

    auto impeller_ctx = android_context_->GetImpellerContext();
    if (!impeller_ctx) {
      return false;
    }
    const auto& gl_context = impeller::ContextGLES::Cast(*impeller_ctx);
    const auto& reactor = gl_context.GetReactor();
    [[maybe_unused]] const bool reacted = reactor->React();

    const EGLDisplay display = android_context_->GetEGLDisplayHandle();
    EGLSyncKHR sync =
        procs_.create_sync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    // Per EGL_ANDROID_native_fence_sync, glFlush() must be issued before
    // eglDupNativeFenceFDANDROID() so the fence is backed by a real sync FD.
    reactor->GetProcTable().Flush();

    fml::UniqueFD present_ready;
    if (sync != EGL_NO_SYNC_KHR) {
      const int raw_fd = procs_.dup_native_fence_fd(display, sync);
      if (raw_fd >= 0) {
        present_ready.reset(raw_fd);
      } else {
        // Fallback if the driver failed to export a sync FD: wait on the CPU
        // before handing the buffer to SurfaceFlinger without a fence.
        procs_.client_wait_sync(display, sync, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR,
                                EGL_FOREVER_KHR);
      }
      impeller::Lock lock(syncs_mutex_);
      if (frame_syncs_[frame_index_] != EGL_NO_SYNC_KHR) {
        procs_.destroy_sync(display, frame_syncs_[frame_index_]);
      }
      frame_syncs_[frame_index_] = sync;
    } else {
      reactor->GetProcTable().Finish();
    }

    if (detached_) {
      DiscardPendingPresent();
      pending_present_ = PendingPresent{texture, std::move(present_ready)};
      return true;
    }

    return PresentToSurfaceControl(*control, texture, std::move(present_ready));
  }

  bool PresentToSurfaceControl(
      const impeller::android::SurfaceControl& control,
      std::shared_ptr<AHBTextureSourceGLES> texture,
      fml::UniqueFD present_ready) {
    TRACE_EVENT0("impeller", "AHBSwapchainImplGLES::PresentToSurfaceControl");
    impeller::android::SurfaceTransaction transaction;
    if (!transaction.IsValid()) {
      return false;
    }
    if (!transaction.SetContents(&control,                    //
                                 texture->GetBackingStore(),  //
                                 std::move(present_ready)     //
                                 )) {
      VALIDATION_LOG
          << "Could not set GLES swapchain image contents on surface control.";
      return false;
    }
    const uint64_t present_id = next_present_id_++;
    return transaction.Apply(
        [texture = std::move(texture), present_id,
         weak = weak_from_this()](ASurfaceTransactionStats* stats) mutable {
          auto thiz = weak.lock();
          if (!thiz) {
            return;
          }
          thiz->OnTextureUpdatedOnSurfaceControl(std::move(texture), stats,
                                                 present_id);
        });
  }

  void OnTextureUpdatedOnSurfaceControl(
      std::shared_ptr<AHBTextureSourceGLES> texture,
      ASurfaceTransactionStats* stats,
      uint64_t present_id) {
    auto control = surface_control_.lock();
    if (!control) {
      return;
    }

    auto render_ready_fence =
        impeller::android::CreatePreviousReleaseFence(*control, stats);

    impeller::Lock lock(currently_displayed_texture_mutex_);
    if (present_id >
        last_completed_present_id_.load(std::memory_order_relaxed)) {
      last_completed_present_id_.store(present_id, std::memory_order_relaxed);
      auto old_texture = std::move(currently_displayed_texture_);
      currently_displayed_texture_ = std::move(texture);
      pool_->Push(std::move(old_texture), std::move(render_ready_fence));
    } else {
      pool_->Push(std::move(texture), std::move(render_ready_fence));
    }
  }

  std::shared_ptr<AndroidContextGLImpeller> android_context_;
  std::weak_ptr<impeller::android::SurfaceControl> surface_control_;
  EGLAHBProcs procs_;
  impeller::android::HardwareBufferDescriptor desc_;
  std::shared_ptr<impeller::TextureGLES> depth_stencil_texture_;
  std::shared_ptr<AHBTexturePoolGLES> pool_;

  impeller::Mutex currently_displayed_texture_mutex_;
  std::shared_ptr<AHBTextureSourceGLES> currently_displayed_texture_
      IPLR_GUARDED_BY(currently_displayed_texture_mutex_);
  std::atomic<uint64_t> last_completed_present_id_ = 0;

  impeller::Mutex syncs_mutex_;
  std::array<EGLSyncKHR, kMaxFramesInFlight> frame_syncs_
      IPLR_GUARDED_BY(syncs_mutex_) = {EGL_NO_SYNC_KHR, EGL_NO_SYNC_KHR};
  size_t frame_index_ = 0;
  uint64_t next_present_id_ = 1;

  bool detached_ = false;
  std::optional<PendingPresent> pending_present_;
  bool is_valid_ = false;

  FML_DISALLOW_COPY_AND_ASSIGN(AHBSwapchainImplGLES);
};

// static
bool AHBSwapchainGLES::IsAvailableOnPlatform(
    const std::shared_ptr<AndroidContextGLImpeller>& android_context) {
  if (!android_context || !android_context->IsValid() ||
      !android_context->OnscreenContextSupportsSurfaceless()) {
    return false;
  }
  if (android_get_device_api_level() < kMinApiLevelForAHBGlesSwapchain) {
    return false;
  }
  if (!impeller::android::SurfaceControl::IsAvailableOnPlatform() ||
      !impeller::android::HardwareBuffer::IsAvailableOnPlatform() ||
      !impeller::android::SurfaceTransaction::IsAvailableOnPlatform() ||
      !impeller::android::GetProcTable()
           .eglGetNativeClientBufferANDROID.IsAvailable()) {
    return false;
  }
  auto impeller_ctx = android_context->GetImpellerContext();
  if (!impeller_ctx || !impeller_ctx->IsValid()) {
    return false;
  }
  const auto& gl_context = impeller::ContextGLES::Cast(*impeller_ctx);
  const auto& gl = gl_context.GetReactor()->GetProcTable();
  const auto* desc = gl.GetDescription();
  const auto& caps = gl.GetCapabilities();
  if (!desc || !caps || !desc->HasExtension("GL_OES_EGL_image") ||
      !caps->SupportsImplicitResolvingMSAA() ||
      !caps->SupportsOffscreenMSAA() ||
      !gl.FramebufferTexture2DMultisampleEXT.IsAvailable() ||
      !gl.RenderbufferStorageMultisampleEXT.IsAvailable()) {
    return false;
  }
  return ResolveEGLAHBProcs(android_context->GetEGLDisplayHandle()).valid;
}

// static
std::unique_ptr<AHBSwapchainGLES> AHBSwapchainGLES::Create(
    const std::shared_ptr<AndroidContextGLImpeller>& android_context,
    ANativeWindow* p_window) {
  TRACE_EVENT0("impeller", "AHBSwapchainGLES::Create");
  if (!p_window || !IsAvailableOnPlatform(android_context)) {
    return nullptr;
  }
  impeller::android::NativeWindow window(p_window);
  if (!window.IsValid()) {
    return nullptr;
  }
  auto surface_control = std::shared_ptr<impeller::android::SurfaceControl>(
      impeller::android::SurfaceControl::Create(window.GetHandle(),
                                                "ImpellerSurfaceGL"));
  if (!surface_control || !surface_control->IsValid()) {
    return nullptr;
  }
  auto swapchain = std::unique_ptr<AHBSwapchainGLES>(new AHBSwapchainGLES(
      android_context, std::move(surface_control), window.GetSize(),
      /*detached=*/false));
  return swapchain->IsValid() ? std::move(swapchain) : nullptr;
}

// static
std::unique_ptr<AHBSwapchainGLES> AHBSwapchainGLES::CreateDetached(
    const std::shared_ptr<AndroidContextGLImpeller>& android_context,
    const impeller::ISize& size) {
  TRACE_EVENT0("impeller", "AHBSwapchainGLES::CreateDetached");
  if (size.IsEmpty() || !IsAvailableOnPlatform(android_context)) {
    return nullptr;
  }
  auto swapchain = std::unique_ptr<AHBSwapchainGLES>(
      new AHBSwapchainGLES(android_context, nullptr, size, /*detached=*/true));
  return swapchain->IsValid() ? std::move(swapchain) : nullptr;
}

AHBSwapchainGLES::AHBSwapchainGLES(
    std::shared_ptr<AndroidContextGLImpeller> android_context,
    std::shared_ptr<impeller::android::SurfaceControl> surface_control,
    const impeller::ISize& size,
    bool detached)
    : android_context_(std::move(android_context)),
      surface_control_(std::move(surface_control)),
      detached_(detached) {
  UpdateSurfaceSize(size);
}

AHBSwapchainGLES::~AHBSwapchainGLES() {
  if (impl_) {
    impl_->Teardown();
  }
}

bool AHBSwapchainGLES::IsValid() const {
  return impl_ != nullptr && impl_->IsValid();
}

bool AHBSwapchainGLES::IsDetached() const {
  return detached_;
}

impeller::ISize AHBSwapchainGLES::GetSize() const {
  return impl_ ? impl_->GetSize() : impeller::ISize{};
}

std::unique_ptr<impeller::Surface> AHBSwapchainGLES::AcquireNextDrawable() {
  if (!IsValid()) {
    return nullptr;
  }
  return impl_->AcquireNextDrawable();
}

void AHBSwapchainGLES::UpdateSurfaceSize(const impeller::ISize& size) {
  if (impl_ && impl_->GetSize() == size) {
    return;
  }
  TRACE_EVENT0("impeller", "AHBSwapchainGLES::UpdateSurfaceSize");
  auto impl = AHBSwapchainImplGLES::Create(android_context_, surface_control_,
                                           size, detached_);
  if (!impl || !impl->IsValid()) {
    return;
  }
  if (impl_) {
    impl_->Teardown();
  }
  impl_ = std::move(impl);
}

AHBSwapchainGLES::AttachResult AHBSwapchainGLES::AttachWindow(
    ANativeWindow* window,
    bool present_detached_drawable) {
  if (!detached_ || !IsValid() || !window) {
    return AttachResult::kFailed;
  }
  TRACE_EVENT0("impeller", "AHBSwapchainGLES::AttachWindow");
  auto surface_control = std::shared_ptr<impeller::android::SurfaceControl>(
      impeller::android::SurfaceControl::Create(window, "ImpellerSurfaceGL"));
  if (!surface_control || !surface_control->IsValid()) {
    return AttachResult::kFailed;
  }
  surface_control_ = std::move(surface_control);
  detached_ = false;
  return impl_->AttachSurfaceControl(surface_control_,
                                     present_detached_drawable)
             ? AttachResult::kAttachedAndPresented
             : AttachResult::kAttached;
}

void AHBSwapchainGLES::DiscardDetachedDrawable() {
  if (impl_) {
    impl_->DiscardPendingPresent();
  }
}

}  // namespace flutter
