// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/shader_function_vk.h"

#include "flutter/fml/trace_event.h"
#include "impeller/base/validation.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"

namespace impeller {

ShaderFunctionVK::ShaderFunctionVK(
    const std::weak_ptr<DeviceHolderVK>& device_holder,
    UniqueID parent_library_id,
    std::string name,
    ShaderStage stage,
    vk::UniqueShaderModule module)
    : ShaderFunction(parent_library_id, std::move(name), stage),
      compiled_(true),
      module_(std::move(module)),
      device_holder_(device_holder) {}

ShaderFunctionVK::ShaderFunctionVK(
    const std::weak_ptr<DeviceHolderVK>& device_holder,
    UniqueID parent_library_id,
    std::string name,
    ShaderStage stage,
    std::shared_ptr<fml::Mapping> code)
    : ShaderFunction(parent_library_id, std::move(name), stage),
      compiled_(false),
      code_(std::move(code)),
      device_holder_(device_holder) {}

ShaderFunctionVK::~ShaderFunctionVK() {
  if (!module_) {
    return;
  }
  std::shared_ptr<DeviceHolderVK> device_holder = device_holder_.lock();
  if (device_holder) {
    module_.reset();
  } else {
    module_.release();
  }
}

const vk::ShaderModule& ShaderFunctionVK::GetModule() const {
  if (!compiled_.load(std::memory_order_acquire)) {
    std::call_once(compile_once_, [this]() {
      if (code_) {
        auto device_holder = device_holder_.lock();
        if (device_holder && device_holder->GetDevice()) {
          TRACE_EVENT0("impeller", "ShaderFunctionVK::CreateShaderModule");
          vk::ShaderModuleCreateInfo shader_module_info;
          shader_module_info.setPCode(
              reinterpret_cast<const uint32_t*>(code_->GetMapping()));
          shader_module_info.setCodeSize(code_->GetSize());
          auto module = device_holder->GetDevice().createShaderModuleUnique(
              shader_module_info);
          if (module.result == vk::Result::eSuccess) {
            module_ = std::move(module.value);
            ContextVK::SetDebugName(device_holder->GetDevice(), *module_,
                                    "Shader " + GetName());
          } else {
            VALIDATION_LOG << "Could not create shader module: "
                           << vk::to_string(module.result);
          }
        }
        code_.reset();
      }
      compiled_.store(true, std::memory_order_release);
    });
  }
  return module_.get();
}

}  // namespace impeller
