// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/swapchain/ahb/ahb_texture_pool_vk.h"

#include <limits>

#include "flutter/fml/closure.h"
#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/trace_event.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"

namespace impeller {

AHBTexturePoolVK::AHBTexturePoolVK(std::weak_ptr<Context> context,
                                   android::HardwareBufferDescriptor desc)
    : context_(std::move(context)), desc_(desc) {
  if (!desc_.IsAllocatable()) {
    VALIDATION_LOG << "Swapchain image is not allocatable.";
    return;
  }
  is_valid_ = true;
}

AHBTexturePoolVK::~AHBTexturePoolVK() = default;

AHBTexturePoolVK::PoolEntry AHBTexturePoolVK::Pop() {
  std::shared_ptr<PrewarmSlot> prewarm_slot;
  {
    Lock lock(pool_mutex_);
    if (!pool_.empty()) {
      // Buffers are pushed to the back of the queue. To give the ready fences
      // the most time to signal, pick a buffer from the front of the queue.
      auto entry = pool_.front();
      pool_.pop_front();
      return entry;
    }
    prewarm_slot = std::move(in_flight_prewarm_);
  }
  if (prewarm_slot) {
    prewarm_slot->ready.Wait();
    if (prewarm_slot->texture) {
      return PoolEntry{std::move(prewarm_slot->texture)};
    }
  }
  return PoolEntry{CreateTexture()};
}

void AHBTexturePoolVK::PrewarmAsync() {
  PrewarmIfUnderLimitAsync(std::numeric_limits<size_t>::max());
}

void AHBTexturePoolVK::PrewarmIfUnderLimitAsync(size_t max_created) {
  if (!is_valid_ ||
      created_count_.load(std::memory_order_relaxed) >= max_created) {
    return;
  }
  auto context = context_.lock();
  if (!context) {
    return;
  }
  auto worker = ContextVK::Cast(*context).GetConcurrentWorkerTaskRunner();
  if (!worker) {
    return;
  }
  auto slot = std::make_shared<PrewarmSlot>();
  {
    Lock lock(pool_mutex_);
    if (!pool_.empty() || in_flight_prewarm_ ||
        created_count_.load(std::memory_order_relaxed) >= max_created) {
      return;
    }
    in_flight_prewarm_ = slot;
  }
  worker->PostTask(fml::MakeCopyable(
      [weak_self = weak_from_this(), slot, max_created,
       signal = fml::ScopedCleanupClosure([slot]() {
         slot->ready.Signal();
       })]() mutable {
        if (auto self = weak_self.lock()) {
          if (self->created_count_.load(std::memory_order_relaxed) <
              max_created) {
            slot->texture = self->CreateTexture();
          }
        }
      }));
}

void AHBTexturePoolVK::Push(std::shared_ptr<AHBTextureSourceVK> texture,
                            fml::UniqueFD render_ready_fence) {
  if (!texture) {
    return;
  }
  Lock lock(pool_mutex_);
  pool_.push_back(PoolEntry{std::move(texture), std::move(render_ready_fence)});
}

void AHBTexturePoolVK::Reserve(size_t count) {
  size_t size = 0;
  {
    Lock lock(pool_mutex_);
    size = pool_.size();
  }
  for (; size < count; size++) {
    Push(CreateTexture(), {});
  }
}

std::shared_ptr<AHBTextureSourceVK> AHBTexturePoolVK::CreateTexture() const {
  TRACE_EVENT0("impeller", "CreateSwapchainTexture");
  auto context = context_.lock();
  if (!context) {
    VALIDATION_LOG << "Context died before image could be created.";
    return nullptr;
  }

  auto ahb = std::make_unique<android::HardwareBuffer>(desc_);
  if (!ahb->IsValid()) {
    VALIDATION_LOG << "Could not create hardware buffer of size: "
                   << desc_.size;
    return nullptr;
  }

  auto ahb_texture_source =
      std::make_shared<AHBTextureSourceVK>(context, std::move(ahb), true);
  if (!ahb_texture_source->IsValid()) {
    VALIDATION_LOG << "Could not create hardware buffer texture source for "
                      "swapchain image of size: "
                   << desc_.size;
    return nullptr;
  }

  created_count_.fetch_add(1, std::memory_order_relaxed);
  return ahb_texture_source;
}

bool AHBTexturePoolVK::IsValid() const {
  return is_valid_;
}

}  // namespace impeller
