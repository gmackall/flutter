// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/shader_library_vk.h"

#include <cstdint>

#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"
#include "impeller/renderer/backend/vulkan/context_vk.h"
#include "impeller/renderer/backend/vulkan/shader_function_vk.h"
#include "impeller/shader_archive/shader_archive.h"

namespace impeller {

static ShaderStage ToShaderStage(ArchiveShaderType type) {
  switch (type) {
    case ArchiveShaderType::kVertex:
      return ShaderStage::kVertex;
    case ArchiveShaderType::kFragment:
      return ShaderStage::kFragment;
    case ArchiveShaderType::kCompute:
      return ShaderStage::kCompute;
  }
  FML_UNREACHABLE();
}

static std::string VKShaderNameToShaderKeyName(const std::string& name,
                                               ShaderStage stage) {
  std::stringstream stream;
  stream << name;
  switch (stage) {
    case ShaderStage::kUnknown:
      stream << "_unknown_";
      break;
    case ShaderStage::kVertex:
      stream << "_vertex_";
      break;
    case ShaderStage::kFragment:
      stream << "_fragment_";
      break;
    case ShaderStage::kCompute:
      stream << "_compute_";
      break;
  }
  stream << "main";
  return stream.str();
}

static bool IsMappingSPIRV(const fml::Mapping& mapping) {
  // https://registry.khronos.org/SPIR-V/specs/1.0/SPIRV.html#Magic
  const uint32_t kSPIRVMagic = 0x07230203;
  if (mapping.GetSize() < sizeof(kSPIRVMagic)) {
    return false;
  }
  uint32_t magic = 0u;
  ::memcpy(&magic, mapping.GetMapping(), sizeof(magic));
  return magic == kSPIRVMagic;
}

ShaderLibraryVK::PendingShaderEntry::PendingShaderEntry(
    std::string name,
    ShaderStage stage,
    std::shared_ptr<fml::Mapping> code)
    : name(std::move(name)), stage(stage), code(std::move(code)) {}

ShaderLibraryVK::PendingShaderEntry::~PendingShaderEntry() = default;

ShaderLibraryVK::ShaderLibraryVK(
    std::weak_ptr<DeviceHolderVK> device_holder,
    const std::vector<std::shared_ptr<fml::Mapping>>& shader_libraries_data)
    : device_holder_(std::move(device_holder)) {
  TRACE_EVENT0("impeller", "CreateShaderLibrary");
  bool success = true;
  auto iterator = [&](auto type,         //
                      const auto& name,  //
                      const auto& code   //
                      ) -> bool {
    if (!code || !IsMappingSPIRV(*code)) {
      VALIDATION_LOG << "Shader is not valid SPIRV.";
      success = false;
      return false;
    }
    const auto stage = ToShaderStage(type);
    std::string key_name = VKShaderNameToShaderKeyName(name, stage);
    auto entry = std::make_shared<PendingShaderEntry>(key_name, stage, code);
    {
      WriterLock lock(functions_mutex_);
      pending_entries_[ShaderKey{key_name, stage}] = entry;
    }
    initial_entries_.push_back(std::move(entry));
    return true;
  };
  for (const auto& library_data : shader_libraries_data) {
    auto blob_library = ShaderArchive::Create(library_data);
    if (!blob_library.ok()) {
      VALIDATION_LOG << "Could not construct shader blob library: "
                     << blob_library.status().ToString();
      return;
    }
    blob_library->IterateAllShaders(iterator);
  }

  if (!success) {
    VALIDATION_LOG << "Could not create shader modules for all shader blobs.";
    return;
  }
  is_valid_ = true;
}

ShaderLibraryVK::~ShaderLibraryVK() = default;

bool ShaderLibraryVK::IsValid() const {
  return is_valid_;
}

std::shared_ptr<ShaderFunctionVK> ShaderLibraryVK::CompileEntry(
    const std::weak_ptr<DeviceHolderVK>& device_holder_weak,
    UniqueID library_id,
    PendingShaderEntry& entry) {
  if (entry.compiled.load(std::memory_order_acquire)) {
    return entry.function;
  }
  std::call_once(entry.compile_once, [&]() {
    if (!entry.code) {
      entry.compiled.store(true, std::memory_order_release);
      return;
    }
    auto device_holder = device_holder_weak.lock();
    if (!device_holder || !device_holder->GetDevice()) {
      entry.compiled.store(true, std::memory_order_release);
      return;
    }

    vk::ShaderModuleCreateInfo shader_module_info;
    shader_module_info.setPCode(
        reinterpret_cast<const uint32_t*>(entry.code->GetMapping()));
    shader_module_info.setCodeSize(entry.code->GetSize());

    auto module =
        device_holder->GetDevice().createShaderModuleUnique(shader_module_info);
    if (module.result != vk::Result::eSuccess) {
      VALIDATION_LOG << "Could not create shader module: "
                     << vk::to_string(module.result);
      entry.compiled.store(true, std::memory_order_release);
      return;
    }

    vk::UniqueShaderModule shader_module = std::move(module.value);
    ContextVK::SetDebugName(device_holder->GetDevice(), *shader_module,
                            "Shader " + entry.name);
    entry.function = std::shared_ptr<ShaderFunctionVK>(new ShaderFunctionVK(
        device_holder_weak, library_id, entry.name, entry.stage,
        std::move(shader_module)));
    entry.code.reset();
    entry.compiled.store(true, std::memory_order_release);
  });
  return entry.function;
}

void ShaderLibraryVK::PrecompileAllAsync(
    const std::shared_ptr<fml::ConcurrentTaskRunner>& task_runner) {
  if (!is_valid_ || initial_entries_.empty()) {
    return;
  }
  std::vector<std::shared_ptr<PendingShaderEntry>> entries;
  entries.swap(initial_entries_);

  if (!task_runner) {
    for (const auto& entry : entries) {
      CompileEntry(device_holder_, library_id_, *entry);
    }
    return;
  }

  constexpr size_t kNumShards = 4u;
  const size_t shard_count = std::min(kNumShards, entries.size());
  auto shared_entries =
      std::make_shared<std::vector<std::shared_ptr<PendingShaderEntry>>>(
          std::move(entries));
  std::weak_ptr<ShaderLibrary> weak_self = weak_from_this();
  for (size_t shard = 0; shard < shard_count; ++shard) {
    task_runner->PostTask([weak_self, shared_entries, shard, shard_count]() {
      auto base_self = weak_self.lock();
      if (!base_self) {
        return;
      }
      auto* self = static_cast<ShaderLibraryVK*>(base_self.get());
      TRACE_EVENT0("impeller", "ShaderLibraryVK::PrecompileShard");
      for (size_t i = shard; i < shared_entries->size(); i += shard_count) {
        if (self->device_holder_.expired()) {
          return;
        }
        CompileEntry(self->device_holder_, self->library_id_,
                     *(*shared_entries)[i]);
      }
    });
  }
}

// |ShaderLibrary|
std::shared_ptr<const ShaderFunction> ShaderLibraryVK::GetFunction(
    std::string_view name,
    ShaderStage stage) {
  std::shared_ptr<PendingShaderEntry> pending;
  {
    ReaderLock lock(functions_mutex_);
    const auto key = ShaderKey{{name.data(), name.size()}, stage};
    auto found = functions_.find(key);
    if (found != functions_.end()) {
      return found->second;
    }
    auto pending_it = pending_entries_.find(key);
    if (pending_it != pending_entries_.end()) {
      pending = pending_it->second;
    }
  }
  if (pending) {
    return CompileEntry(device_holder_, library_id_, *pending);
  }
  return nullptr;
}

// |ShaderLibrary|
void ShaderLibraryVK::RegisterFunction(std::string name,
                                       ShaderStage stage,
                                       std::shared_ptr<fml::Mapping> code,
                                       RegistrationCallback callback) {
  const auto result = RegisterFunction(name, stage, code);
  if (callback) {
    callback(result);
  }
}

bool ShaderLibraryVK::RegisterFunction(
    const std::string& name,
    ShaderStage stage,
    const std::shared_ptr<fml::Mapping>& code) {
  if (!code) {
    return false;
  }

  if (!IsMappingSPIRV(*code)) {
    VALIDATION_LOG << "Shader is not valid SPIRV.";
    return false;
  }

  vk::ShaderModuleCreateInfo shader_module_info;

  shader_module_info.setPCode(
      reinterpret_cast<const uint32_t*>(code->GetMapping()));
  shader_module_info.setCodeSize(code->GetSize());

  auto device_holder = device_holder_.lock();
  if (!device_holder) {
    return false;
  }
  FML_DCHECK(device_holder->GetDevice());
  auto module =
      device_holder->GetDevice().createShaderModuleUnique(shader_module_info);

  if (module.result != vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not create shader module: "
                   << vk::to_string(module.result);
    return false;
  }

  vk::UniqueShaderModule shader_module = std::move(module.value);
  ContextVK::SetDebugName(device_holder->GetDevice(), *shader_module,
                          "Shader " + name);

  WriterLock lock(functions_mutex_);
  const ShaderKey key{name, stage};
  pending_entries_.erase(key);
  functions_[key] = std::shared_ptr<ShaderFunctionVK>(
      new ShaderFunctionVK(device_holder_,
                           library_id_,              //
                           name,                     //
                           stage,                    //
                           std::move(shader_module)  //
                           ));

  return true;
}

// |ShaderLibrary|
void ShaderLibraryVK::UnregisterFunction(std::string name, ShaderStage stage) {
  WriterLock lock(functions_mutex_);

  const auto key = ShaderKey{name, stage};

  auto found = functions_.find(key);
  auto pending_found = pending_entries_.find(key);
  if (found == functions_.end() && pending_found == pending_entries_.end()) {
    VALIDATION_LOG << "Library function named " << name
                   << " was not found, so it couldn't be unregistered.";
    return;
  }

  if (found != functions_.end()) {
    functions_.erase(found);
  }
  if (pending_found != pending_entries_.end()) {
    pending_entries_.erase(pending_found);
  }

  return;
}

}  // namespace impeller
