// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/swapchain/swapchain_transients_vk.h"

#include "flutter/fml/trace_event.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"
#include "impeller/renderer/backend/vulkan/driver_info_vk.h"
#include "impeller/renderer/backend/vulkan/queue_vk.h"
#include "impeller/renderer/backend/vulkan/render_pass_builder_vk.h"
#include "impeller/renderer/backend/vulkan/texture_vk.h"

namespace impeller {

SwapchainTransientsVK::SwapchainTransientsVK(std::weak_ptr<Context> context,
                                             TextureDescriptor desc,
                                             bool enable_msaa)
    : context_(std::move(context)), desc_(desc), enable_msaa_(enable_msaa) {}

SwapchainTransientsVK::~SwapchainTransientsVK() = default;

const std::shared_ptr<Texture>& SwapchainTransientsVK::GetMSAATexture() {
  Lock lock(mutex_);
  if (cached_msaa_texture_) {
    return cached_msaa_texture_;
  }
  cached_msaa_texture_ = CreateMSAATexture();
  return cached_msaa_texture_;
}

const std::shared_ptr<Texture>&
SwapchainTransientsVK::GetDepthStencilTexture() {
  Lock lock(mutex_);
  if (cached_depth_stencil_) {
    return cached_depth_stencil_;
  }
  cached_depth_stencil_ = CreateDepthStencilTexture();
  return cached_depth_stencil_;
}

void SwapchainTransientsVK::PrewarmAsync() {
  if (desc_.size.width <= 0 || desc_.size.height <= 0) {
    return;
  }
  auto context = context_.lock();
  if (!context || !context->IsValid() ||
      context->GetBackendType() != Context::BackendType::kVulkan) {
    return;
  }
  const auto& context_vk = ContextVK::Cast(*context);
  const auto& driver_info = context_vk.GetDriverInfo();
  const auto& caps = context_vk.GetCapabilities();
  const bool needs_adreno_msaa_commit =
      enable_msaa_ && driver_info &&
      driver_info->GetVendor() == VendorVK::kQualcomm && caps &&
      caps->SupportsFramebufferFetch();
  auto worker = context_vk.GetConcurrentWorkerTaskRunner();
  if (!worker) {
    return;
  }
  {
    Lock lock(mutex_);
    if (prewarm_started_ ||
        ((!enable_msaa_ || cached_msaa_texture_) && cached_depth_stencil_)) {
      return;
    }
    prewarm_started_ = true;
  }

  worker->PostTask([weak = weak_from_this(), needs_adreno_msaa_commit]() {
    auto self = weak.lock();
    if (!self) {
      return;
    }
    auto ctx = self->context_.lock();
    if (!ctx || !ctx->IsValid()) {
      return;
    }
    const auto& ctx_vk = ContextVK::Cast(*ctx);

    Lock lock(self->mutex_);
    if ((!self->enable_msaa_ || self->cached_msaa_texture_) &&
        self->cached_depth_stencil_) {
      return;
    }

    TRACE_EVENT0("impeller", "SwapchainTransientsVK::PrewarmTransients");
    std::shared_ptr<Texture> msaa_texture = self->cached_msaa_texture_;
    if (self->enable_msaa_ && !msaa_texture) {
      msaa_texture = self->CreateMSAATexture();
    }
    if (!self->cached_depth_stencil_) {
      self->cached_depth_stencil_ = self->CreateDepthStencilTexture();
    }

    if (needs_adreno_msaa_commit && msaa_texture) {
      auto device_holder = ctx_vk.GetDeviceHolder();
      auto graphics_queue = ctx_vk.GetGraphicsQueue();
      if (device_holder && device_holder->GetDevice() && graphics_queue) {
        TRACE_EVENT0("impeller", "SwapchainTransientsVK::PrewarmAdrenoMSAA");
        // On Qualcomm Adreno, declaring a LAZILY_ALLOCATED 4x MSAA color
        // attachment in subpass0.pInputAttachments forces kgsl_sharedmem_alloc
        // to commit physical DRAM on the first vkEndCommandBuffer() (~8-10ms).
        // Record a 0-draw, 0-submit command buffer here on the worker thread so
        // the backing pages are already committed before Frame 1 rasterization.
        const auto device = device_holder->GetDevice();
        const auto& msaa_vk = TextureVK::Cast(*msaa_texture);
        RenderPassBuilderVK rp_builder;
        rp_builder.SetEnableInputAttachments(true);
        rp_builder.SetColorAttachment(
            /*index=*/0u, self->desc_.format, SampleCount::kCount4,
            LoadAction::kClear, StoreAction::kStore, vk::ImageLayout::eUndefined,
            /*is_swapchain=*/true);
        auto render_pass = ctx_vk.GetOrCreateRenderPass(
            rp_builder, "PrewarmAdrenoMSAARenderPass");
        if (render_pass) {
          vk::ImageView view = msaa_vk.GetRenderTargetView();
          vk::FramebufferCreateInfo fb_info;
          fb_info.renderPass = *render_pass;
          fb_info.width = static_cast<uint32_t>(self->desc_.size.width);
          fb_info.height = static_cast<uint32_t>(self->desc_.size.height);
          fb_info.layers = 1u;
          fb_info.setAttachmentCount(1u);
          fb_info.setPAttachments(&view);
          auto [fb_res, fb] = device.createFramebufferUnique(fb_info);

          vk::CommandPoolCreateInfo pool_info;
          pool_info.queueFamilyIndex = graphics_queue->GetIndex().family;
          pool_info.flags = vk::CommandPoolCreateFlagBits::eTransient;
          auto [pool_res, cmd_pool] = device.createCommandPoolUnique(pool_info);

          if (fb_res == vk::Result::eSuccess &&
              pool_res == vk::Result::eSuccess) {
            vk::CommandBufferAllocateInfo alloc_info;
            alloc_info.commandPool = *cmd_pool;
            alloc_info.level = vk::CommandBufferLevel::ePrimary;
            alloc_info.commandBufferCount = 1u;
            auto [cb_res, cbs] =
                device.allocateCommandBuffersUnique(alloc_info);
            if (cb_res == vk::Result::eSuccess && !cbs.empty()) {
              vk::CommandBuffer cb = *cbs[0];
              vk::CommandBufferBeginInfo begin_info;
              begin_info.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
              if (cb.begin(begin_info) == vk::Result::eSuccess) {
                vk::ClearValue clear_val;
                clear_val.color.setFloat32({0.f, 0.f, 0.f, 0.f});
                vk::RenderPassBeginInfo rp_begin;
                rp_begin.renderPass = *render_pass;
                rp_begin.framebuffer = *fb;
                rp_begin.renderArea.extent.width = fb_info.width;
                rp_begin.renderArea.extent.height = fb_info.height;
                rp_begin.setClearValueCount(1u);
                rp_begin.setPClearValues(&clear_val);
                cb.beginRenderPass(rp_begin, vk::SubpassContents::eInline);
                cb.endRenderPass();
                (void)cb.end();
              }
            }
          }
        }
      }
    }
    if (msaa_texture && !self->cached_msaa_texture_) {
      self->cached_msaa_texture_ = std::move(msaa_texture);
    }
  });
}

std::shared_ptr<Texture> SwapchainTransientsVK::CreateMSAATexture() const {
  TRACE_EVENT0("impeller", __FUNCTION__);
  if (!enable_msaa_) {
    return nullptr;
  }
  TextureDescriptor msaa_desc;
  msaa_desc.storage_mode = StorageMode::kDeviceTransient;
  msaa_desc.type = TextureType::kTexture2DMultisample;
  msaa_desc.sample_count = SampleCount::kCount4;
  msaa_desc.format = desc_.format;
  msaa_desc.size = desc_.size;
  msaa_desc.usage = TextureUsage::kRenderTarget;

  auto context = context_.lock();
  if (!context) {
    return nullptr;
  }
  auto texture = context->GetResourceAllocator()->CreateTexture(msaa_desc);
  if (!texture) {
    return nullptr;
  }
  texture->SetLabel("SwapchainMSAA");
  return texture;
}

std::shared_ptr<Texture> SwapchainTransientsVK::CreateDepthStencilTexture()
    const {
  TRACE_EVENT0("impeller", __FUNCTION__);
  auto context = context_.lock();
  if (!context) {
    return nullptr;
  }
  TextureDescriptor depth_stencil_desc;
  depth_stencil_desc.storage_mode = StorageMode::kDeviceTransient;
  if (enable_msaa_) {
    depth_stencil_desc.type = TextureType::kTexture2DMultisample;
    depth_stencil_desc.sample_count = SampleCount::kCount4;
  } else {
    depth_stencil_desc.type = TextureType::kTexture2D;
    depth_stencil_desc.sample_count = SampleCount::kCount1;
  }
  depth_stencil_desc.format =
      context->GetCapabilities()->GetDefaultDepthStencilFormat();
  depth_stencil_desc.size = desc_.size;
  depth_stencil_desc.usage = TextureUsage::kRenderTarget;

  auto texture =
      context->GetResourceAllocator()->CreateTexture(depth_stencil_desc);
  if (!texture) {
    return nullptr;
  }
  texture->SetLabel("SwapchainDepthStencil");
  return texture;
}

bool SwapchainTransientsVK::IsMSAAEnabled() const {
  return enable_msaa_;
}

const std::weak_ptr<Context>& SwapchainTransientsVK::GetContext() const {
  return context_;
}

}  // namespace impeller
