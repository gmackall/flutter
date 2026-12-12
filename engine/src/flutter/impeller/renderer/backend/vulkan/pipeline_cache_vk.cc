// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// FLUTTER_NOLINT: https://github.com/flutter/flutter/issues/123467

#include "impeller/renderer/backend/vulkan/pipeline_cache_vk.h"

#include <sstream>

#include "flutter/fml/mapping.h"
#include "impeller/base/allocation_size.h"
#include "impeller/base/validation.h"
#include "impeller/renderer/backend/vulkan/pipeline_cache_data_vk.h"

namespace impeller {

PipelineCacheVK::PipelineCacheVK(std::shared_ptr<const Capabilities> caps,
                                 std::shared_ptr<DeviceHolderVK> device_holder,
                                 fml::UniqueFD cache_directory)
    : caps_(std::move(caps)),
      device_holder_(device_holder),
      cache_directory_(std::move(cache_directory)) {
  if (!caps_ || !device_holder->GetDevice()) {
    return;
  }

  const auto& vk_caps = CapabilitiesVK::Cast(*caps_);

  auto existing_cache_data = PipelineCacheDataRetrieve(
      cache_directory_, vk_caps.GetPhysicalDeviceProperties());

  vk::PipelineCacheCreateInfo cache_info;
  if (existing_cache_data) {
    cache_info.initialDataSize = existing_cache_data->GetSize();
    cache_info.pInitialData = existing_cache_data->GetMapping();
  }

  auto [result, existing_cache] =
      device_holder->GetDevice().createPipelineCacheUnique(cache_info);

  if (result == vk::Result::eSuccess) {
    cache_ = std::move(existing_cache);
    if (existing_cache_data) {
      had_initial_cache_data_ = true;
      Lock persist_lock(persist_mutex_);
      persisted_cache_size_ = existing_cache_data->GetSize();
    }
  } else {
    // Even though we perform consistency checks because we don't trust the
    // driver, the driver may have additional information that may cause it to
    // reject the cache too.
    FML_LOG(INFO) << "Existing pipeline cache was invalid: "
                  << vk::to_string(result) << ". Starting with a fresh cache.";
    cache_info.pInitialData = nullptr;
    cache_info.initialDataSize = 0u;
    auto [result2, new_cache] =
        device_holder->GetDevice().createPipelineCacheUnique(cache_info);
    if (result2 == vk::Result::eSuccess) {
      cache_ = std::move(new_cache);
    } else {
      VALIDATION_LOG << "Could not create new pipeline cache: "
                     << vk::to_string(result2);
    }
  }

  is_valid_ = !!cache_;
}

PipelineCacheVK::~PipelineCacheVK() {
  std::shared_ptr<DeviceHolderVK> device_holder = device_holder_.lock();
  if (device_holder) {
    cache_.reset();
  } else {
    cache_.release();
  }
}

bool PipelineCacheVK::IsValid() const {
  return is_valid_;
}

bool PipelineCacheVK::HadInitialCacheData() const {
  return had_initial_cache_data_;
}

vk::UniquePipeline PipelineCacheVK::CreatePipeline(
    const vk::GraphicsPipelineCreateInfo& info) {
  std::shared_ptr<DeviceHolderVK> strong_device = device_holder_.lock();
  if (!strong_device) {
    return {};
  }

  auto [result, pipeline] =
      strong_device->GetDevice().createGraphicsPipelineUnique(*cache_, info);
  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not create graphics pipeline: "
                   << vk::to_string(result);
  }
  return std::move(pipeline);
}

vk::UniquePipeline PipelineCacheVK::CreatePipeline(
    const vk::ComputePipelineCreateInfo& info) {
  std::shared_ptr<DeviceHolderVK> strong_device = device_holder_.lock();
  if (!strong_device) {
    return {};
  }

  auto [result, pipeline] =
      strong_device->GetDevice().createComputePipelineUnique(*cache_, info);
  if (result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not create compute pipeline: "
                   << vk::to_string(result);
  }
  return std::move(pipeline);
}

void PipelineCacheVK::PersistCacheToDisk() {
  // PersistCacheToDisk is run on a worker thread pool.  Calls to
  // PipelineCacheDataPersist should be serialized so that multiple worker
  // threads do not concurrently write to the cache file.
  Lock persist_lock(persist_mutex_);
  if (!is_valid_) {
    return;
  }
  // Ensure the device is still alive and keep it alive for the duration of the
  // persist, since the cache only holds a weak reference and may outlive the
  // context. During normal ContextVK teardown, ContextVK declares its worker
  // loop after its device holder, so worker threads are joined before
  // ContextVK releases its reference to the device.
  std::shared_ptr<DeviceHolderVK> strong_device = device_holder_.lock();
  if (!strong_device) {
    return;
  }
  size_t current_data_size = 0u;
  if (strong_device->GetDevice().getPipelineCacheData(
          *cache_, &current_data_size, nullptr) == vk::Result::eSuccess) {
    if (persisted_cache_size_ > 0u &&
        current_data_size == persisted_cache_size_) {
      return;
    }
  }
  const auto& vk_caps = CapabilitiesVK::Cast(*caps_);
  if (PipelineCacheDataPersist(cache_directory_,                       //
                               vk_caps.GetPhysicalDeviceProperties(),  //
                               cache_                                  //
                               )) {
    persisted_cache_size_ = current_data_size;
  }
}

namespace {
static constexpr const char* kStartupManifestFileName =
    "flutter.impeller.f1pipelines";
static constexpr size_t kMaxStartupManifestBytes = 64 * 1024;
}  // namespace

std::vector<uint8_t> PipelineCacheVK::LoadStartupManifest() const {
  if (!cache_directory_.is_valid()) {
    return {};
  }
  std::shared_ptr<fml::FileMapping> on_disk = fml::FileMapping::CreateReadOnly(
      cache_directory_, kStartupManifestFileName);
  if (!on_disk || on_disk->GetSize() == 0u ||
      on_disk->GetSize() > kMaxStartupManifestBytes) {
    return {};
  }
  const uint8_t* ptr = on_disk->GetMapping();
  return std::vector<uint8_t>(ptr, ptr + on_disk->GetSize());
}

void PipelineCacheVK::PersistStartupManifest(const std::vector<uint8_t>& data) {
  Lock persist_lock(persist_mutex_);
  if (!cache_directory_.is_valid() || data.empty() ||
      data.size() > kMaxStartupManifestBytes) {
    return;
  }
  fml::NonOwnedMapping mapping(data.data(), data.size());
  fml::WriteAtomically(cache_directory_, kStartupManifestFileName, mapping);
}

const CapabilitiesVK* PipelineCacheVK::GetCapabilities() const {
  return CapabilitiesVK::Cast(caps_.get());
}

}  // namespace impeller
