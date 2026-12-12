// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/descriptor_pool_vk.h"

#include <array>
#include <optional>

#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/trace_event.h"
#include "impeller/base/validation.h"

namespace impeller {

struct DescriptorPoolSize {
  size_t buffer_bindings;
  size_t texture_bindings;
  size_t storage_bindings;
  size_t subpass_bindings;
};

/// Descriptor pools are always allocated with the following sizes.
static const constexpr DescriptorPoolSize kDefaultBindingSize =
    DescriptorPoolSize{
        .buffer_bindings = 512u,   // Buffer Bindings
        .texture_bindings = 256u,  // Texture Bindings
        .storage_bindings = 32,
        .subpass_bindings = 4u  // Subpass Bindings
};

DescriptorPoolVK::DescriptorPoolVK(std::weak_ptr<const ContextVK> context)
    : context_(std::move(context)) {}

void DescriptorPoolVK::Destroy() {
  pools_.clear();
}

DescriptorPoolVK::DescriptorPoolVK(std::weak_ptr<const ContextVK> context,
                                   DescriptorCacheMap descriptor_sets,
                                   std::vector<vk::UniqueDescriptorPool> pools)
    : context_(std::move(context)),
      descriptor_sets_(std::move(descriptor_sets)),
      pools_(std::move(pools)) {}

DescriptorPoolVK::~DescriptorPoolVK() {
  if (pools_.empty()) {
    return;
  }

  auto const context = context_.lock();
  if (!context) {
    return;
  }
  auto const recycler = context->GetDescriptorPoolRecycler();
  if (!recycler) {
    return;
  }

  recycler->Reclaim(std::move(descriptor_sets_), std::move(pools_));
}

absl::StatusOr<vk::DescriptorSet> DescriptorPoolVK::AllocateDescriptorSets(
    const vk::DescriptorSetLayout& layout,
    PipelineKey pipeline_key,
    const ContextVK& context_vk) {
  DescriptorCacheMap::iterator existing = descriptor_sets_.find(pipeline_key);
  if (existing != descriptor_sets_.end() && !existing->second.unused.empty()) {
    auto descriptor_set = existing->second.unused.back();
    existing->second.unused.pop_back();
    existing->second.used.push_back(descriptor_set);
    return descriptor_set;
  }

  TRACE_EVENT0("impeller",
               "DescriptorPoolVK::AllocateDescriptorSets (Cache Miss)");
  if (pools_.empty()) {
    CreateNewPool(context_vk).IgnoreError();
  }
  if (pools_.empty()) {
    VALIDATION_LOG << "Could not allocate descriptor sets: no descriptor pool.";
    return absl::Status(absl::StatusCode::kUnknown, "");
  }

  std::array<vk::DescriptorSetLayout, kDescriptorSetBatchSize> layouts;
  layouts.fill(layout);
  std::array<vk::DescriptorSet, kDescriptorSetBatchSize> sets;

  auto try_allocate = [&](uint32_t count) -> vk::Result {
    vk::DescriptorSetAllocateInfo set_info;
    set_info.setDescriptorPool(pools_.back().get());
    set_info.setPSetLayouts(layouts.data());
    set_info.setDescriptorSetCount(count);
    return context_vk.GetDevice().allocateDescriptorSets(&set_info,
                                                         sets.data());
  };

  uint32_t allocated_count = kDescriptorSetBatchSize;
  auto result = try_allocate(allocated_count);
  if (result == vk::Result::eErrorOutOfPoolMemory ||
      // FragmentedPool == OutOfMemory AND most likely due to fragmentation
      result == vk::Result::eErrorFragmentedPool) {
    // First retry a single set on the current pool so low-capacity binding
    // types (e.g. input attachments) or nearly-full pools do not force an
    // unnecessary pool allocation.
    allocated_count = 1u;
    result = try_allocate(1u);
    if (result == vk::Result::eErrorOutOfPoolMemory ||
        result == vk::Result::eErrorFragmentedPool) {
      // The current pool is genuinely exhausted; create a new pool and retry.
      if (CreateNewPool(context_vk).ok()) {
        allocated_count = kDescriptorSetBatchSize;
        result = try_allocate(allocated_count);
        if (result == vk::Result::eErrorOutOfPoolMemory ||
            result == vk::Result::eErrorFragmentedPool) {
          allocated_count = 1u;
          result = try_allocate(1u);
        }
      }
    }
  }

  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not allocate descriptor sets: "
                   << vk::to_string(result);
    return absl::Status(absl::StatusCode::kUnknown, "");
  }

  auto& cache =
      descriptor_sets_.try_emplace(pipeline_key, DescriptorCache{}).first->second;
  cache.used.push_back(sets[0]);
  if (allocated_count > 1u) {
    cache.unused.reserve(cache.unused.size() + allocated_count - 1u);
    for (uint32_t i = 1u; i < allocated_count; ++i) {
      cache.unused.push_back(sets[i]);
    }
  }
  return sets[0];
}

absl::Status DescriptorPoolVK::CreateNewPool(const ContextVK& context_vk) {
  TRACE_EVENT0("impeller", "DescriptorPoolVK::CreateNewPool");
  auto new_pool = context_vk.GetDescriptorPoolRecycler()->Get();
  if (!new_pool) {
    return absl::Status(absl::StatusCode::kUnknown,
                        "Failed to create descriptor pool");
  }
  pools_.emplace_back(std::move(new_pool));
  return absl::OkStatus();
}

void DescriptorPoolRecyclerVK::Reclaim(
    DescriptorCacheMap descriptor_sets,
    std::vector<vk::UniqueDescriptorPool> pools) {
  // Reset the pool on a background thread.
  auto strong_context = context_.lock();
  if (!strong_context) {
    return;
  }

  for (auto& [_, cache] : descriptor_sets) {
    cache.unused.insert(cache.unused.end(), cache.used.begin(),
                        cache.used.end());
    cache.used.clear();
  }

  // Move the pool to the recycled list. If more than 32 pool are
  // cached then delete the newest entry.
  Lock recycled_lock(recycled_mutex_);
  while (recycled_.size() >= kMaxRecycledPools) {
    auto& back_entry = recycled_.back();
    back_entry->Destroy();
    recycled_.pop_back();
  }
  recycled_.push_back(std::make_shared<DescriptorPoolVK>(
      context_, std::move(descriptor_sets), std::move(pools)));
}

vk::UniqueDescriptorPool DescriptorPoolRecyclerVK::Get() {
  // Recycle a pool with a matching minumum capcity if it is available.
  return Create();
}

static vk::UniqueDescriptorPool CreateDescriptorPool(const vk::Device& device) {
  std::array<vk::DescriptorPoolSize, 4> pools = {
      vk::DescriptorPoolSize{vk::DescriptorType::eCombinedImageSampler,
                             kDefaultBindingSize.texture_bindings},
      vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer,
                             kDefaultBindingSize.buffer_bindings},
      vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer,
                             kDefaultBindingSize.storage_bindings},
      vk::DescriptorPoolSize{vk::DescriptorType::eInputAttachment,
                             kDefaultBindingSize.subpass_bindings}};
  vk::DescriptorPoolCreateInfo pool_info;
  pool_info.setMaxSets(kDefaultBindingSize.texture_bindings +
                       kDefaultBindingSize.buffer_bindings +
                       kDefaultBindingSize.storage_bindings +
                       kDefaultBindingSize.subpass_bindings);
  pool_info.setPoolSizes(pools);
  auto [result, pool] = device.createDescriptorPoolUnique(pool_info);
  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Unable to create a descriptor pool";
  }
  return std::move(pool);
}

vk::UniqueDescriptorPool DescriptorPoolRecyclerVK::Create() {
  auto strong_context = context_.lock();
  if (!strong_context) {
    VALIDATION_LOG << "Unable to create a descriptor pool";
    return {};
  }
  return CreateDescriptorPool(strong_context->GetDevice());
}

std::shared_ptr<DescriptorPoolVK>
DescriptorPoolRecyclerVK::GetDescriptorPool() {
  {
    Lock recycled_lock(recycled_mutex_);
    if (!recycled_.empty()) {
      auto result = recycled_.back();
      recycled_.pop_back();
      return result;
    }
  }
  return std::make_shared<DescriptorPoolVK>(context_);
}

void DescriptorPoolRecyclerVK::PrewarmAsync(size_t count) {
  if (count == 0u) {
    return;
  }
  auto strong_context = context_.lock();
  if (!strong_context || !strong_context->IsValid()) {
    return;
  }
  auto worker = strong_context->GetConcurrentWorkerTaskRunner();
  auto device_holder = strong_context->GetDeviceHolder();
  if (!worker || !device_holder || !device_holder->GetDevice()) {
    return;
  }
  // Never lock |context_| on the concurrent worker thread: if the last strong
  // ContextVK reference drops there, ~ContextVK() would try to join the
  // concurrent message loop from its own worker thread. Hold only
  // |DeviceHolderVK| (which owns vk::Device with no threads/loops).
  std::weak_ptr<DeviceHolderVK> weak_device_holder = device_holder;
  const size_t target = std::min(count, kMaxRecycledPools);
  worker->PostTask([weak_self = weak_from_this(),
                    weak_device_holder = std::move(weak_device_holder),
                    target]() {
    TRACE_EVENT0("impeller", "DescriptorPoolRecyclerVK::PrewarmAsync");
    for (size_t i = 0u; i < target; ++i) {
      auto self = weak_self.lock();
      if (!self || self->context_.expired()) {
        return;
      }
      {
        Lock recycled_lock(self->recycled_mutex_);
        if (self->recycled_.size() >= target) {
          return;
        }
      }
      auto device_holder = weak_device_holder.lock();
      if (!device_holder || !device_holder->GetDevice()) {
        return;
      }
      auto pool = CreateDescriptorPool(device_holder->GetDevice());
      if (!pool) {
        return;
      }
      Lock recycled_lock(self->recycled_mutex_);
      if (!self->context_.expired() &&
          self->recycled_.size() < kMaxRecycledPools) {
        std::vector<vk::UniqueDescriptorPool> pools;
        pools.emplace_back(std::move(pool));
        self->recycled_.push_back(std::make_shared<DescriptorPoolVK>(
            self->context_, DescriptorCacheMap{}, std::move(pools)));
      } else {
        pool.reset();
        return;
      }
    }
  });
}

}  // namespace impeller
