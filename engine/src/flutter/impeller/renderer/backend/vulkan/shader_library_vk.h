// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SHADER_LIBRARY_VK_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SHADER_LIBRARY_VK_H_

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "flutter/fml/concurrent_message_loop.h"
#include "impeller/base/comparable.h"
#include "impeller/base/thread.h"
#include "impeller/renderer/backend/vulkan/device_holder_vk.h"
#include "impeller/renderer/backend/vulkan/vk.h"
#include "impeller/renderer/shader_key.h"
#include "impeller/renderer/shader_library.h"

namespace impeller {

class ShaderFunctionVK;

class ShaderLibraryVK final : public ShaderLibrary {
 public:
  // |ShaderLibrary|
  ~ShaderLibraryVK() override;

  // |ShaderLibrary|
  bool IsValid() const override;

  /// @brief Eagerly compiles all embedded shader modules in parallel across
  ///        |task_runner| workers so startup does not stall on a serial
  ///        single-threaded vkCreateShaderModule loop while still ensuring
  ///        every shader module is ready before frames 2-30.
  void PrecompileAllAsync(
      const std::shared_ptr<fml::ConcurrentTaskRunner>& task_runner);

 private:
  friend class ContextVK;

  struct PendingShaderEntry {
    PendingShaderEntry(std::string name,
                       ShaderStage stage,
                       std::shared_ptr<fml::Mapping> code);
    ~PendingShaderEntry();

    std::string name;
    ShaderStage stage;
    std::shared_ptr<fml::Mapping> code;
    std::once_flag compile_once;
    std::atomic<bool> compiled{false};
    std::shared_ptr<ShaderFunctionVK> function;
  };

  using PendingShaderMap = std::unordered_map<ShaderKey,
                                              std::shared_ptr<PendingShaderEntry>,
                                              ShaderKey::Hash,
                                              ShaderKey::Equal>;

  std::weak_ptr<DeviceHolderVK> device_holder_;
  const UniqueID library_id_;
  mutable RWMutex functions_mutex_;
  ShaderFunctionMap functions_ IPLR_GUARDED_BY(functions_mutex_);
  PendingShaderMap pending_entries_ IPLR_GUARDED_BY(functions_mutex_);
  std::vector<std::shared_ptr<PendingShaderEntry>> initial_entries_;
  bool is_valid_ = false;

  ShaderLibraryVK(
      std::weak_ptr<DeviceHolderVK> device_holder,
      const std::vector<std::shared_ptr<fml::Mapping>>& shader_libraries_data);

  static std::shared_ptr<ShaderFunctionVK> CompileEntry(
      const std::weak_ptr<DeviceHolderVK>& device_holder,
      UniqueID library_id,
      PendingShaderEntry& entry);

  // |ShaderLibrary|
  std::shared_ptr<const ShaderFunction> GetFunction(std::string_view name,
                                                    ShaderStage stage) override;

  // |ShaderLibrary|
  void RegisterFunction(std::string name,
                        ShaderStage stage,
                        std::shared_ptr<fml::Mapping> code,
                        RegistrationCallback callback) override;

  bool RegisterFunction(const std::string& name,
                        ShaderStage stage,
                        const std::shared_ptr<fml::Mapping>& code);

  // |ShaderLibrary|
  void UnregisterFunction(std::string name, ShaderStage stage) override;

  ShaderLibraryVK(const ShaderLibraryVK&) = delete;

  ShaderLibraryVK& operator=(const ShaderLibraryVK&) = delete;
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_SHADER_LIBRARY_VK_H_
