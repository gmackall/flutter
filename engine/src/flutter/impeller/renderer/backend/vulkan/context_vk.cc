// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/renderer/backend/vulkan/context_vk.h"
#include <thread>
#include <unordered_map>

#include "fml/concurrent_message_loop.h"
#include "impeller/core/formats.h"
#include "impeller/core/runtime_types.h"
#include "impeller/renderer/backend/vulkan/command_queue_vk.h"
#include "impeller/renderer/backend/vulkan/descriptor_pool_vk.h"
#include "impeller/renderer/backend/vulkan/render_pass_builder_vk.h"
#include "impeller/renderer/backend/vulkan/workarounds_vk.h"
#include "impeller/renderer/render_target.h"

#ifdef FML_OS_ANDROID
#include <pthread.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>
#endif  // FML_OS_ANDROID

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "flutter/fml/closure.h"
#include "flutter/fml/cpu_affinity.h"
#include "flutter/fml/hash_combine.h"
#include "flutter/fml/make_copyable.h"
#include "flutter/fml/trace_event.h"
#include "impeller/base/validation.h"
#include "impeller/renderer/backend/vulkan/allocator_vk.h"
#include "impeller/renderer/backend/vulkan/capabilities_vk.h"
#include "impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "impeller/renderer/backend/vulkan/command_pool_vk.h"
#include "impeller/renderer/backend/vulkan/command_queue_vk.h"
#include "impeller/renderer/backend/vulkan/debug_report_vk.h"
#include "impeller/renderer/backend/vulkan/descriptor_pool_vk.h"
#include "impeller/renderer/backend/vulkan/fence_waiter_vk.h"
#include "impeller/renderer/backend/vulkan/formats_vk.h"
#include "impeller/renderer/backend/vulkan/gpu_tracer_vk.h"
#include "impeller/renderer/backend/vulkan/resource_manager_vk.h"
#include "impeller/renderer/backend/vulkan/surface_context_vk.h"
#include "impeller/renderer/backend/vulkan/swapchain/transients_cache_vk.h"
#include "impeller/renderer/backend/vulkan/yuv_conversion_library_vk.h"
#include "impeller/renderer/capabilities.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace impeller {

static bool gHasValidationLayers = false;

bool HasValidationLayers() {
  return gHasValidationLayers;
}

static void InitImpellerVulkanDispatcher(
    vk::detail::DispatchLoaderDynamic& dispatcher,
    vk::Instance instance_cpp,
    bool enable_validations) {
  const VkInstance instance = static_cast<VkInstance>(instance_cpp);
  const PFN_vkGetInstanceProcAddr get_proc = dispatcher.vkGetInstanceProcAddr;

  auto resolve = [get_proc, instance](auto& slot, const char* name) {
    slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(
        get_proc(instance, name));
  };
  auto resolve_promoted = [get_proc, instance](auto& core_slot, auto& khr_slot,
                                               const char* core_name,
                                               const char* khr_name) {
    PFN_vkVoidFunction fn = get_proc(instance, core_name);
    if (!fn) {
      fn = get_proc(instance, khr_name);
    }
    core_slot =
        reinterpret_cast<std::remove_reference_t<decltype(core_slot)>>(fn);
    khr_slot =
        reinterpret_cast<std::remove_reference_t<decltype(khr_slot)>>(fn);
  };

#define IMPELLER_VK_PROC(name) resolve(dispatcher.name, #name)
#define IMPELLER_VK_PROMOTED_PROC(name) \
  resolve_promoted(dispatcher.name, dispatcher.name##KHR, #name, #name "KHR")

  // Only resolve the Vulkan entry points actually used by Impeller, VMA, and
  // the Flutter shell rather than calling vulkan.hpp's generated
  // DispatchLoaderDynamic::init(vk::Instance) (~829 vkGetInstanceProcAddr
  // lookups across 188 extensions and ~50 KB of .text/.rodata).
  // Vulkan 1.0 Instance / PhysicalDevice / Device / Queue
  IMPELLER_VK_PROC(vkDestroyInstance);
  IMPELLER_VK_PROC(vkEnumeratePhysicalDevices);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceFeatures);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceFormatProperties);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceImageFormatProperties);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceProperties);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceMemoryProperties);
  IMPELLER_VK_PROC(vkGetDeviceProcAddr);
  IMPELLER_VK_PROC(vkCreateDevice);
  IMPELLER_VK_PROC(vkDestroyDevice);
  IMPELLER_VK_PROC(vkEnumerateDeviceExtensionProperties);
  IMPELLER_VK_PROC(vkGetDeviceQueue);
  IMPELLER_VK_PROC(vkQueueSubmit);
  IMPELLER_VK_PROC(vkQueueWaitIdle);
  IMPELLER_VK_PROC(vkDeviceWaitIdle);
  // Memory & Resources (Impeller + VMA)
  IMPELLER_VK_PROC(vkAllocateMemory);
  IMPELLER_VK_PROC(vkFreeMemory);
  IMPELLER_VK_PROC(vkMapMemory);
  IMPELLER_VK_PROC(vkUnmapMemory);
  IMPELLER_VK_PROC(vkFlushMappedMemoryRanges);
  IMPELLER_VK_PROC(vkInvalidateMappedMemoryRanges);
  IMPELLER_VK_PROC(vkBindBufferMemory);
  IMPELLER_VK_PROC(vkBindImageMemory);
  IMPELLER_VK_PROC(vkGetBufferMemoryRequirements);
  IMPELLER_VK_PROC(vkGetImageMemoryRequirements);
  IMPELLER_VK_PROC(vkCreateFence);
  IMPELLER_VK_PROC(vkDestroyFence);
  IMPELLER_VK_PROC(vkResetFences);
  IMPELLER_VK_PROC(vkGetFenceStatus);
  IMPELLER_VK_PROC(vkWaitForFences);
  IMPELLER_VK_PROC(vkCreateSemaphore);
  IMPELLER_VK_PROC(vkDestroySemaphore);
  IMPELLER_VK_PROC(vkCreateEvent);
  IMPELLER_VK_PROC(vkDestroyEvent);
  IMPELLER_VK_PROC(vkCreateQueryPool);
  IMPELLER_VK_PROC(vkDestroyQueryPool);
  IMPELLER_VK_PROC(vkGetQueryPoolResults);
  IMPELLER_VK_PROC(vkCreateBuffer);
  IMPELLER_VK_PROC(vkDestroyBuffer);
  IMPELLER_VK_PROC(vkCreateImage);
  IMPELLER_VK_PROC(vkDestroyImage);
  IMPELLER_VK_PROC(vkCreateImageView);
  IMPELLER_VK_PROC(vkDestroyImageView);
  IMPELLER_VK_PROC(vkCreateShaderModule);
  IMPELLER_VK_PROC(vkDestroyShaderModule);
  IMPELLER_VK_PROC(vkCreatePipelineCache);
  IMPELLER_VK_PROC(vkDestroyPipelineCache);
  IMPELLER_VK_PROC(vkGetPipelineCacheData);
  IMPELLER_VK_PROC(vkCreateGraphicsPipelines);
  IMPELLER_VK_PROC(vkCreateComputePipelines);
  IMPELLER_VK_PROC(vkDestroyPipeline);
  IMPELLER_VK_PROC(vkCreatePipelineLayout);
  IMPELLER_VK_PROC(vkDestroyPipelineLayout);
  IMPELLER_VK_PROC(vkCreateSampler);
  IMPELLER_VK_PROC(vkDestroySampler);
  IMPELLER_VK_PROC(vkCreateDescriptorSetLayout);
  IMPELLER_VK_PROC(vkDestroyDescriptorSetLayout);
  IMPELLER_VK_PROC(vkCreateDescriptorPool);
  IMPELLER_VK_PROC(vkDestroyDescriptorPool);
  IMPELLER_VK_PROC(vkResetDescriptorPool);
  IMPELLER_VK_PROC(vkAllocateDescriptorSets);
  IMPELLER_VK_PROC(vkFreeDescriptorSets);
  IMPELLER_VK_PROC(vkUpdateDescriptorSets);
  IMPELLER_VK_PROC(vkCreateFramebuffer);
  IMPELLER_VK_PROC(vkDestroyFramebuffer);
  IMPELLER_VK_PROC(vkCreateRenderPass);
  IMPELLER_VK_PROC(vkDestroyRenderPass);
  // Command Pool & Command Buffer Recording
  IMPELLER_VK_PROC(vkCreateCommandPool);
  IMPELLER_VK_PROC(vkDestroyCommandPool);
  IMPELLER_VK_PROC(vkResetCommandPool);
  IMPELLER_VK_PROC(vkAllocateCommandBuffers);
  IMPELLER_VK_PROC(vkFreeCommandBuffers);
  IMPELLER_VK_PROC(vkBeginCommandBuffer);
  IMPELLER_VK_PROC(vkEndCommandBuffer);
  IMPELLER_VK_PROC(vkResetCommandBuffer);
  IMPELLER_VK_PROC(vkCmdBindPipeline);
  IMPELLER_VK_PROC(vkCmdSetViewport);
  IMPELLER_VK_PROC(vkCmdSetScissor);
  IMPELLER_VK_PROC(vkCmdSetLineWidth);
  IMPELLER_VK_PROC(vkCmdSetStencilReference);
  IMPELLER_VK_PROC(vkCmdBindDescriptorSets);
  IMPELLER_VK_PROC(vkCmdBindIndexBuffer);
  IMPELLER_VK_PROC(vkCmdBindVertexBuffers);
  IMPELLER_VK_PROC(vkCmdDraw);
  IMPELLER_VK_PROC(vkCmdDrawIndexed);
  IMPELLER_VK_PROC(vkCmdDispatch);
  IMPELLER_VK_PROC(vkCmdCopyBuffer);
  IMPELLER_VK_PROC(vkCmdCopyImage);
  IMPELLER_VK_PROC(vkCmdBlitImage);
  IMPELLER_VK_PROC(vkCmdCopyBufferToImage);
  IMPELLER_VK_PROC(vkCmdCopyImageToBuffer);
  IMPELLER_VK_PROC(vkCmdPipelineBarrier);
  IMPELLER_VK_PROC(vkCmdResetQueryPool);
  IMPELLER_VK_PROC(vkCmdWriteTimestamp);
  IMPELLER_VK_PROC(vkCmdBeginRenderPass);
  IMPELLER_VK_PROC(vkCmdEndRenderPass);
  // WSI / Swapchain / External Sync
  IMPELLER_VK_PROC(vkDestroySurfaceKHR);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceSurfaceSupportKHR);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR);
  IMPELLER_VK_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR);
  IMPELLER_VK_PROC(vkCreateSwapchainKHR);
  IMPELLER_VK_PROC(vkDestroySwapchainKHR);
  IMPELLER_VK_PROC(vkGetSwapchainImagesKHR);
  IMPELLER_VK_PROC(vkAcquireNextImageKHR);
  IMPELLER_VK_PROC(vkQueuePresentKHR);
  IMPELLER_VK_PROC(vkImportSemaphoreFdKHR);
  IMPELLER_VK_PROC(vkGetSemaphoreFdKHR);
  IMPELLER_VK_PROC(vkImportFenceFdKHR);
  IMPELLER_VK_PROC(vkGetFenceFdKHR);
  // Platform-specific WSI & Android HardwareBuffer
#if defined(VK_USE_PLATFORM_ANDROID_KHR)
  IMPELLER_VK_PROC(vkCreateAndroidSurfaceKHR);
  IMPELLER_VK_PROC(vkGetAndroidHardwareBufferPropertiesANDROID);
  IMPELLER_VK_PROC(vkGetMemoryAndroidHardwareBufferANDROID);
#endif
#if defined(VK_USE_PLATFORM_METAL_EXT)
  IMPELLER_VK_PROC(vkCreateMetalSurfaceEXT);
#endif
#if defined(VK_USE_PLATFORM_MACOS_MVK)
  IMPELLER_VK_PROC(vkCreateMacOSSurfaceMVK);
#endif
#if defined(VK_USE_PLATFORM_WIN32_KHR)
  IMPELLER_VK_PROC(vkCreateWin32SurfaceKHR);
#endif
#if defined(VK_USE_PLATFORM_XCB_KHR)
  IMPELLER_VK_PROC(vkCreateXcbSurfaceKHR);
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
  IMPELLER_VK_PROC(vkCreateXlibSurfaceKHR);
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
  IMPELLER_VK_PROC(vkCreateWaylandSurfaceKHR);
#endif
#if !defined(FML_OS_ANDROID)
  IMPELLER_VK_PROC(vkCreateHeadlessSurfaceEXT);
#endif

  IMPELLER_VK_PROMOTED_PROC(vkBindBufferMemory2);
  IMPELLER_VK_PROMOTED_PROC(vkBindImageMemory2);
  IMPELLER_VK_PROMOTED_PROC(vkGetImageMemoryRequirements2);
  IMPELLER_VK_PROMOTED_PROC(vkGetBufferMemoryRequirements2);
  IMPELLER_VK_PROMOTED_PROC(vkGetPhysicalDeviceFeatures2);
  IMPELLER_VK_PROMOTED_PROC(vkGetPhysicalDeviceProperties2);
  IMPELLER_VK_PROMOTED_PROC(vkGetPhysicalDeviceImageFormatProperties2);
  IMPELLER_VK_PROMOTED_PROC(vkGetPhysicalDeviceMemoryProperties2);
  IMPELLER_VK_PROMOTED_PROC(vkTrimCommandPool);
  IMPELLER_VK_PROMOTED_PROC(vkCreateSamplerYcbcrConversion);
  IMPELLER_VK_PROMOTED_PROC(vkDestroySamplerYcbcrConversion);

  if (enable_validations) {
    IMPELLER_VK_PROC(vkSetDebugUtilsObjectNameEXT);
    IMPELLER_VK_PROC(vkQueueBeginDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkQueueEndDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkQueueInsertDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkCmdBeginDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkCmdEndDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkCmdInsertDebugUtilsLabelEXT);
    IMPELLER_VK_PROC(vkCreateDebugUtilsMessengerEXT);
    IMPELLER_VK_PROC(vkDestroyDebugUtilsMessengerEXT);
  }

#undef IMPELLER_VK_PROC
#undef IMPELLER_VK_PROMOTED_PROC
}

static std::optional<
    std::pair<vk::PhysicalDevice, CapabilitiesVK::PhysicalDeviceFeatures>>
PickPhysicalDevice(const CapabilitiesVK& caps, const vk::Instance& instance) {
  for (const auto& device : instance.enumeratePhysicalDevices().value) {
    auto enabled_features = caps.GetEnabledDeviceFeatures(device);
    if (enabled_features.has_value()) {
      return std::make_pair(device, std::move(*enabled_features));
    }
  }
  return std::nullopt;
}

static std::vector<vk::DeviceQueueCreateInfo> GetQueueCreateInfos(
    std::initializer_list<QueueIndexVK> queues) {
  std::map<size_t /* family */, size_t /* index */> family_index_map;
  for (const auto& queue : queues) {
    family_index_map[queue.family] = 0;
  }
  for (const auto& queue : queues) {
    auto value = family_index_map[queue.family];
    family_index_map[queue.family] = std::max(value, queue.index);
  }

  static float kQueuePriority = 1.0f;
  std::vector<vk::DeviceQueueCreateInfo> infos;
  for (const auto& item : family_index_map) {
    vk::DeviceQueueCreateInfo info;
    info.setQueueFamilyIndex(item.first);
    info.setQueueCount(item.second + 1);
    info.setQueuePriorities(kQueuePriority);
    infos.push_back(info);
  }
  return infos;
}

static std::optional<QueueIndexVK> PickQueue(
    const std::vector<vk::QueueFamilyProperties>& families,
    vk::QueueFlagBits flags) {
  // This can be modified to ensure that dedicated queues are returned for each
  // queue type depending on support.
  for (size_t i = 0u; i < families.size(); i++) {
    if (!(families[i].queueFlags & flags)) {
      continue;
    }
    return QueueIndexVK{.family = i, .index = 0};
  }
  return std::nullopt;
}

std::shared_ptr<ContextVK> ContextVK::DeviceSelection::CreateContext() {
  if (!device_holder) {
    return nullptr;
  }
  auto context = std::shared_ptr<ContextVK>(new ContextVK(settings.flags));
  context->Setup(std::move(*this));
  if (!context->IsValid()) {
    return nullptr;
  }
  return context;
}

std::shared_ptr<ContextVK> ContextVK::Create(Settings settings) {
  auto selection = SelectDevice(std::move(settings));
  if (!selection.ok()) {
    return nullptr;
  }
  return selection->CreateContext();
}

// static
size_t ContextVK::ChooseThreadCountForWorkers(size_t hardware_concurrency) {
  // Never create more than 4 worker threads. Attempt to use up to
  // half of the available concurrency.
  return std::clamp(hardware_concurrency / 2ull, /*lo=*/1ull, /*hi=*/4ull);
}

namespace {
std::atomic_uint64_t context_count = 0;
uint64_t CalculateHash(void* ptr) {
  return context_count.fetch_add(1);
}
}  // namespace

ContextVK::ContextVK(const Flags& flags)
    : Context(flags), hash_(CalculateHash(this)) {}

ContextVK::~ContextVK() {
  if (device_holder_ && device_holder_->device) {
    [[maybe_unused]] auto result = WaitIdle();
  }
  if (command_pool_recycler_) {
    command_pool_recycler_->DestroyThreadLocalPools();
  }
}

Context::BackendType ContextVK::GetBackendType() const {
  return Context::BackendType::kVulkan;
}

/* version 2.0.0 */
static constexpr uint32_t kImpellerEngineVersion =
    VK_MAKE_API_VERSION(0, 2, 0, 0);
static constexpr uint32_t kImpellerVulkanApiVersion = VK_API_VERSION_1_1;

absl::StatusOr<ContextVK::DeviceSelection> ContextVK::SelectDevice(
    Settings settings) {
  TRACE_EVENT0("impeller", "ContextVK::SelectDevice");

  if (!settings.proc_address_callback) {
    VALIDATION_LOG << "Missing proc address callback.";
    return absl::InvalidArgumentError("Missing proc address callback.");
  }

  auto& dispatcher = VULKAN_HPP_DEFAULT_DISPATCHER;
  dispatcher.init(settings.proc_address_callback);

  std::vector<std::string> embedder_instance_extensions;
  std::vector<std::string> embedder_device_extensions;
  if (settings.embedder_data.has_value()) {
    embedder_instance_extensions = settings.embedder_data->instance_extensions;
    embedder_device_extensions = settings.embedder_data->device_extensions;
  }
  auto caps = std::shared_ptr<CapabilitiesVK>(new CapabilitiesVK(
      settings.enable_validation,                                      //
      settings.fatal_missing_validations,                              //
      /*use_embedder_extensions=*/settings.embedder_data.has_value(),  //
      embedder_instance_extensions,                                    //
      embedder_device_extensions                                       //
      ));

  if (!caps->IsValid()) {
    VALIDATION_LOG << "Could not determine device capabilities.";
    return absl::InternalError("Could not determine device capabilities.");
  }

  gHasValidationLayers = caps->AreValidationsEnabled();

  auto enabled_layers = caps->GetEnabledLayers();
  auto enabled_extensions = caps->GetEnabledInstanceExtensions();

  if (!enabled_layers.has_value() || !enabled_extensions.has_value()) {
    VALIDATION_LOG << "Device has insufficient capabilities.";
    return absl::InternalError("Device has insufficient capabilities.");
  }

  vk::InstanceCreateFlags instance_flags = {};

  if (std::find(enabled_extensions.value().begin(),
                enabled_extensions.value().end(),
                "VK_KHR_portability_enumeration") !=
      enabled_extensions.value().end()) {
    instance_flags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
  }

  std::vector<const char*> enabled_layers_c;
  std::vector<const char*> enabled_extensions_c;

  for (const auto& layer : enabled_layers.value()) {
    enabled_layers_c.push_back(layer.c_str());
  }

  for (const auto& ext : enabled_extensions.value()) {
    enabled_extensions_c.push_back(ext.c_str());
  }

  vk::ApplicationInfo application_info;

  // Use the same encoding macro as vulkan versions, but otherwise engine
  // version is intended to be the version of the Impeller engine. This version
  // information, along with the application name below is provided to allow
  // IHVs to make optimizations and/or disable functionality based on knowledge
  // of the engine version (for example, to work around bugs). We don't tie this
  // to the overall Flutter version as that version is not yet defined when the
  // engine is compiled. Instead we can manually bump it occasionally.
  //
  // variant, major, minor, patch
  application_info.setApplicationVersion(VK_API_VERSION_1_0);
  application_info.setApiVersion(kImpellerVulkanApiVersion);
  application_info.setEngineVersion(kImpellerEngineVersion);
  application_info.setPEngineName("Impeller");
  application_info.setPApplicationName("Impeller");

  vk::StructureChain<vk::InstanceCreateInfo, vk::ValidationFeaturesEXT>
      instance_chain;

  // Synchronization validation adds significant CPU overhead so it is only
  // enabled when explicitly requested.
  std::vector<vk::ValidationFeatureEnableEXT> enabled_validations;
  if (caps->AreValidationsEnabled() && settings.enable_sync_validation) {
    enabled_validations.push_back(
        vk::ValidationFeatureEnableEXT::eSynchronizationValidation);
  }

  if (enabled_validations.empty()) {
    instance_chain.unlink<vk::ValidationFeaturesEXT>();
  } else {
    auto& validation = instance_chain.get<vk::ValidationFeaturesEXT>();
    validation.setEnabledValidationFeatures(enabled_validations);
  }

  auto& instance_info = instance_chain.get<vk::InstanceCreateInfo>();
  instance_info.setPEnabledLayerNames(enabled_layers_c);
  instance_info.setPEnabledExtensionNames(enabled_extensions_c);
  instance_info.setPApplicationInfo(&application_info);
  instance_info.setFlags(instance_flags);

  auto device_holder = std::make_shared<DeviceHolderImpl>();
  if (!settings.embedder_data.has_value()) {
    auto instance = vk::createInstanceUnique(instance_info);
    if (instance.result != vk::Result::eSuccess) {
      VALIDATION_LOG << "Could not create Vulkan instance: "
                     << vk::to_string(instance.result);
      return absl::InternalError("Could not create Vulkan instance.");
    }
    device_holder->instance = std::move(instance.value);
  } else {
    device_holder->instance.reset(settings.embedder_data->instance);
    device_holder->owned = false;
  }
  InitImpellerVulkanDispatcher(dispatcher, device_holder->instance.get(),
                               caps->AreValidationsEnabled());

  //----------------------------------------------------------------------------
  /// Setup the debug report.
  ///
  /// Do this as early as possible since we could use the debug report from
  /// initialization issues.
  ///
  auto debug_report =
      std::make_unique<DebugReportVK>(*caps, device_holder->instance.get());

  if (!debug_report->IsValid()) {
    VALIDATION_LOG << "Could not set up debug report.";
    return absl::InternalError("Could not set up debug report.");
  }

  //----------------------------------------------------------------------------
  /// Pick the physical device.
  ///
  std::optional<CapabilitiesVK::PhysicalDeviceFeatures> enabled_features;
  if (!settings.embedder_data.has_value()) {
    auto physical_device =
        PickPhysicalDevice(*caps, device_holder->instance.get());
    if (!physical_device.has_value()) {
      VALIDATION_LOG << "No valid Vulkan device found.";
      return absl::NotFoundError("No valid Vulkan device found.");
    }
    device_holder->physical_device = physical_device->first;
    enabled_features = std::move(physical_device->second);
  } else {
    device_holder->physical_device = settings.embedder_data->physical_device;
  }

  auto driver_info =
      std::make_unique<DriverInfoVK>(device_holder->physical_device);

  return DeviceSelection{
      .settings = std::move(settings),
      .caps = std::move(caps),
      .device_holder = std::move(device_holder),
      .debug_report = std::move(debug_report),
      .driver_info = std::move(driver_info),
      .enabled_features = std::move(enabled_features),
  };
}

namespace {

// Temporarily steers an io.worker thread onto mid-tier cores (when >= 2 exist,
// else kNotPerformance) so one-shot Vulkan driver meta-shader warmup avoids
// little-core slowdowns without competing with the main thread on prime cores.
class ScopedBalancedWorkerAffinity {
 public:
  explicit ScopedBalancedWorkerAffinity(bool enabled) : enabled_(enabled) {
#ifdef FML_OS_ANDROID
    if (enabled_) {
      fml::RequestAffinity(fml::CpuAffinity::kBalanced);
    }
#endif  // FML_OS_ANDROID
  }

  ~ScopedBalancedWorkerAffinity() {
#ifdef FML_OS_ANDROID
    if (enabled_) {
      fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
    }
#endif  // FML_OS_ANDROID
  }

 private:
  [[maybe_unused]] const bool enabled_;
};

}  // namespace

void ContextVK::Setup(DeviceSelection selection) {
  TRACE_EVENT0("impeller", "ContextVK::Setup");

  Settings settings = std::move(selection.settings);
  auto caps = std::move(selection.caps);
  auto device_holder = std::move(selection.device_holder);
  auto debug_report = std::move(selection.debug_report);
  auto driver_info = std::move(selection.driver_info);

  //----------------------------------------------------------------------------
  /// Pick device queues.
  ///
  const auto queue_families =
      device_holder->physical_device.getQueueFamilyProperties();
  auto graphics_queue =
      PickQueue(queue_families, vk::QueueFlagBits::eGraphics);
  auto transfer_queue =
      PickQueue(queue_families, vk::QueueFlagBits::eTransfer);
  auto compute_queue =
      PickQueue(queue_families, vk::QueueFlagBits::eCompute);

  if (!graphics_queue.has_value()) {
    VALIDATION_LOG << "Could not pick graphics queue.";
    return;
  }
  if (!transfer_queue.has_value()) {
    transfer_queue = graphics_queue.value();
  }
  if (!compute_queue.has_value()) {
    VALIDATION_LOG << "Could not pick compute queue.";
    return;
  }

  //----------------------------------------------------------------------------
  /// Create the logical device.
  ///
  auto enabled_device_extensions =
      caps->GetEnabledDeviceExtensions(device_holder->physical_device);
  if (!enabled_device_extensions.has_value()) {
    // This shouldn't happen since we already did device selection. But
    // doesn't hurt to check again.
    return;
  }

  std::vector<const char*> enabled_device_extensions_c;
  for (const auto& ext : enabled_device_extensions.value()) {
    enabled_device_extensions_c.push_back(ext.c_str());
  }

  const auto queue_create_infos = GetQueueCreateInfos(
      {graphics_queue.value(), compute_queue.value(), transfer_queue.value()});

  const auto enabled_features =
      selection.enabled_features.has_value()
          ? std::move(selection.enabled_features)
          : caps->GetEnabledDeviceFeatures(device_holder->physical_device);
  if (!enabled_features.has_value()) {
    // This shouldn't happen since the device can't be picked if this was not
    // true. But doesn't hurt to check.
    return;
  }

  vk::DeviceCreateInfo device_info;

  device_info.setPNext(&enabled_features.value().get());
  device_info.setQueueCreateInfos(queue_create_infos);
  device_info.setPEnabledExtensionNames(enabled_device_extensions_c);
  // Device layers are deprecated and ignored.

  if (!settings.embedder_data.has_value()) {
    auto device_result =
        device_holder->physical_device.createDeviceUnique(device_info);
    if (device_result.result != vk::Result::eSuccess) {
      VALIDATION_LOG << "Could not create logical device.";
      return;
    }
    device_holder->device = std::move(device_result.value);
  } else {
    device_holder->device.reset(settings.embedder_data->device);
  }

  if (!caps->SetPhysicalDevice(device_holder->physical_device,
                               *enabled_features)) {
    VALIDATION_LOG << "Capabilities could not be updated.";
    return;
  }

  //----------------------------------------------------------------------------
  /// Create the allocator.
  ///
  auto allocator = std::shared_ptr<AllocatorVK>(new AllocatorVK(
      weak_from_this(),                //
      kImpellerVulkanApiVersion,       //
      device_holder->physical_device,  //
      device_holder,                   //
      device_holder->instance.get(),   //
      *caps                            //
      ));

  if (!allocator->IsValid()) {
    VALIDATION_LOG << "Could not create memory allocator.";
    return;
  }

  //----------------------------------------------------------------------------
  /// Setup the worker threads and the pipeline library.
  ///
  raster_message_loop_ = fml::ConcurrentMessageLoop::Create(
      ChooseThreadCountForWorkers(std::thread::hardware_concurrency()), []() {
#ifdef FML_OS_ANDROID
        // ContextVK::Setup runs on the raster thread, which is pinned to
        // non-efficiency cores with display priority (-5). Reset worker
        // affinity off the performance/prime cores and lower their priority so
        // background PSO compilation never preempts the raster, UI, or HWUI
        // RenderThread during startup or frame rendering.
        fml::RequestAffinity(fml::CpuAffinity::kNotPerformance);
        ::setpriority(PRIO_PROCESS, gettid(), 0);
#endif  // FML_OS_ANDROID
      });

  auto pipeline_library = std::shared_ptr<PipelineLibraryVK>(
      new PipelineLibraryVK(device_holder,                          //
                            caps,                                   //
                            std::move(settings.cache_directory),    //
                            raster_message_loop_->GetTaskRunner(),  //
                            render_pass_cache_                      //
                            ));

  if (!pipeline_library->IsValid()) {
    VALIDATION_LOG << "Could not create pipeline library.";
    return;
  }

  auto sampler_library = std::shared_ptr<SamplerLibraryVK>(
      new SamplerLibraryVK(device_holder, caps->GetMaxSamplerAnisotropy()));

  auto shader_library = std::shared_ptr<ShaderLibraryVK>(
      new ShaderLibraryVK(device_holder,                   //
                          settings.shader_libraries_data)  //
  );

  if (!shader_library->IsValid()) {
    VALIDATION_LOG << "Could not create shader library.";
    return;
  }

  //----------------------------------------------------------------------------
  /// Create the fence waiter.
  ///
  auto fence_waiter =
      std::shared_ptr<FenceWaiterVK>(new FenceWaiterVK(device_holder));

  //----------------------------------------------------------------------------
  /// Create the resource manager and command pool recycler.
  ///
  auto resource_manager = ResourceManagerVK::Create();
  if (!resource_manager) {
    VALIDATION_LOG << "Could not create resource manager.";
    return;
  }

  auto command_pool_recycler =
      std::make_shared<CommandPoolRecyclerVK>(shared_from_this());
  if (!command_pool_recycler) {
    VALIDATION_LOG << "Could not create command pool recycler.";
    return;
  }

  auto descriptor_pool_recycler =
      std::make_shared<DescriptorPoolRecyclerVK>(weak_from_this());
  if (!descriptor_pool_recycler) {
    VALIDATION_LOG << "Could not create descriptor pool recycler.";
    return;
  }

  //----------------------------------------------------------------------------
  /// Fetch the queues.
  ///
  QueuesVK queues;
  if (!settings.embedder_data.has_value()) {
    queues = QueuesVK::FromQueueIndices(device_holder->device.get(),  //
                                        graphics_queue.value(),       //
                                        compute_queue.value(),        //
                                        transfer_queue.value(),       //
                                        queue_mutex_                  //
    );
  } else {
    queues = QueuesVK::FromEmbedderQueue(
        settings.embedder_data->queue,
        settings.embedder_data->queue_family_index, queue_mutex_);
  }
  if (!queues.IsValid()) {
    VALIDATION_LOG << "Could not fetch device queues.";
    return;
  }

  //----------------------------------------------------------------------------
  /// All done!
  ///

  // Apply workarounds for broken drivers.
  workarounds_ = GetWorkaroundsFromDriverInfo(*driver_info);
  caps->ApplyWorkarounds(workarounds_);

  device_name_ = driver_info->GetDriverName();
  device_holder_ = std::move(device_holder);
  idle_waiter_vk_ =
      std::make_shared<IdleWaiterVK>(device_holder_, queue_mutex_);
  driver_info_ = std::move(driver_info);
  debug_report_ = std::move(debug_report);
  allocator_ = std::move(allocator);
  shader_library_ = std::move(shader_library);
  sampler_library_ = std::move(sampler_library);
  pipeline_library_ = std::move(pipeline_library);
  yuv_conversion_library_ = std::shared_ptr<YUVConversionLibraryVK>(
      new YUVConversionLibraryVK(device_holder_));
  queues_ = std::move(queues);
  device_capabilities_ = std::move(caps);
  fence_waiter_ = std::move(fence_waiter);
  resource_manager_ = std::move(resource_manager);
  command_pool_recycler_ = std::move(command_pool_recycler);
  descriptor_pool_recycler_ = std::move(descriptor_pool_recycler);
  command_queue_vk_ = std::make_shared<CommandQueueVK>(weak_from_this());
  transients_cache_ = std::make_unique<TransientsCacheVK>(weak_from_this());
  should_enable_surface_control_ = settings.enable_surface_control;
  should_batch_cmd_buffers_ = !workarounds_.batch_submit_command_buffer_timeout;
  is_valid_ = true;

  // Create the GPU Tracer later because it depends on state from
  // the ContextVK.
  gpu_tracer_ = std::make_shared<GPUTracerVK>(weak_from_this(),
                                              settings.enable_gpu_tracing);
  gpu_tracer_->InitializeQueryPool(*this);

  //----------------------------------------------------------------------------
  /// Label all the relevant objects. This happens after setup so that the
  /// debug messengers have had a chance to be set up.
  ///
  SetDebugName(GetDevice(), device_holder_->device.get(), "ImpellerDevice");

  // Begin warming the onscreen MSAA render pass into RenderPassCacheVK
  // immediately after device setup (arming the Mali warmup barrier before
  // returning so queued async pipeline compiles wait for it) so Mali's internal
  // tile-readback shader compilation overlaps with Activity/Dart startup and
  // finishes before ContentContext pipeline creation and Frame 1 draw.
  InitializeCommonlyUsedShadersIfNeeded();

  if (driver_info_ && driver_info_->GetVendor() == VendorVK::kARM &&
      raster_message_loop_) {
    raster_message_loop_->GetTaskRunner()->PostTask(
        [weak_context = weak_from_this()]() {
          auto context = weak_context.lock();
          if (!context) {
            return;
          }
          ScopedBalancedWorkerAffinity balanced_affinity(/*enabled=*/true);
          context->PrewarmTransferPipelinesIfNeeded();
        });
  }
}

void ContextVK::SetOffscreenFormat(PixelFormat pixel_format) {
  CapabilitiesVK::Cast(*device_capabilities_).SetOffscreenFormat(pixel_format);
}

// |Context|
std::string ContextVK::DescribeGpuModel() const {
  return device_name_;
}

bool ContextVK::IsValid() const {
  return is_valid_;
}

std::shared_ptr<Allocator> ContextVK::GetResourceAllocator() const {
  return allocator_;
}

std::shared_ptr<const GpuSubmissionTracker> ContextVK::GetSubmissionTracker()
    const {
  return submission_tracker_;
}

const std::shared_ptr<GpuSubmissionTracker>&
ContextVK::GetMutableSubmissionTracker() const {
  return submission_tracker_;
}

std::shared_ptr<ShaderLibrary> ContextVK::GetShaderLibrary() const {
  return shader_library_;
}

std::shared_ptr<SamplerLibrary> ContextVK::GetSamplerLibrary() const {
  return sampler_library_;
}

std::shared_ptr<PipelineLibrary> ContextVK::GetPipelineLibrary() const {
  return pipeline_library_;
}

std::shared_ptr<CommandBuffer> ContextVK::CreateCommandBuffer() const {
  const auto& recycler = GetCommandPoolRecycler();
  auto tls_pool = recycler->Get();
  if (!tls_pool) {
    return nullptr;
  }

  // look up a cached descriptor pool for the current frame and reuse it
  // if it exists, otherwise create a new pool.
  std::shared_ptr<DescriptorPoolVK> descriptor_pool;
  {
    Lock lock(desc_pool_mutex_);
    DescriptorPoolMap::iterator current_pool =
        cached_descriptor_pool_.find(std::this_thread::get_id());
    if (current_pool == cached_descriptor_pool_.end()) {
      descriptor_pool = (cached_descriptor_pool_[std::this_thread::get_id()] =
                             descriptor_pool_recycler_->GetDescriptorPool());
    } else {
      descriptor_pool = current_pool->second;
    }
  }

  auto tracked_objects = std::make_shared<TrackedObjectsVK>(
      weak_from_this(), std::move(tls_pool), std::move(descriptor_pool),
      GetGPUTracer()->CreateGPUProbe());
  auto queue = GetGraphicsQueue();

  if (!tracked_objects || !tracked_objects->IsValid() || !queue) {
    return nullptr;
  }

  vk::CommandBufferBeginInfo begin_info;
  begin_info.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
  if (tracked_objects->GetCommandBuffer().begin(begin_info) !=
      vk::Result::eSuccess) {
    VALIDATION_LOG << "Could not begin command buffer.";
    return nullptr;
  }

  tracked_objects->GetGPUProbe().RecordCmdBufferStart(
      tracked_objects->GetCommandBuffer());

  return std::shared_ptr<CommandBufferVK>(new CommandBufferVK(
      shared_from_this(),         //
      std::move(tracked_objects)  //
      ));
}

vk::Instance ContextVK::GetInstance() const {
  return *device_holder_->instance;
}

const vk::Device& ContextVK::GetDevice() const {
  return device_holder_->device.get();
}

vk::Result ContextVK::WaitIdle() const {
  Lock lock(*queue_mutex_);
  return device_holder_->device->waitIdle();
}

const std::shared_ptr<fml::ConcurrentTaskRunner>
ContextVK::GetConcurrentWorkerTaskRunner() const {
  return raster_message_loop_->GetTaskRunner();
}

size_t ContextVK::GetConcurrentWorkerCount() const {
  return raster_message_loop_ ? raster_message_loop_->GetWorkerCount() : 1u;
}

void ContextVK::Shutdown() {
  // There are multiple objects, for example |CommandPoolVK|, that in their
  // destructors make a strong reference to |ContextVK|. Resetting these shared
  // pointers ensures that cleanup happens in a correct order.
  //
  // tl;dr: Without it, we get thread::join failures on shutdown.
  //
  // The cached transients go first so their textures are released through
  // the resource manager like any other. The cache stays, so a late request
  // from another thread gets null rather than a dangling cache.
  if (transients_cache_) {
    transients_cache_->Shutdown();
  }
  if (render_pass_cache_) {
    render_pass_cache_->Clear();
  }
  fence_waiter_->Terminate();
  resource_manager_.reset();

  raster_message_loop_->Terminate();
}

std::shared_ptr<SwapchainTransientsVK> ContextVK::GetSwapchainTransients(
    const TextureDescriptor& desc,
    TransientsMSAA msaa) const {
  if (!transients_cache_) {
    return nullptr;
  }
  return transients_cache_->GetTransients(desc, msaa);
}

void ContextVK::ClearCachedTransients() {
  if (transients_cache_) {
    transients_cache_->Clear();
  }
}

std::shared_ptr<SurfaceContextVK> ContextVK::CreateSurfaceContext() {
  return std::make_shared<SurfaceContextVK>(shared_from_this());
}

const std::shared_ptr<const Capabilities>& ContextVK::GetCapabilities() const {
  return device_capabilities_;
}

const std::shared_ptr<QueueVK>& ContextVK::GetGraphicsQueue() const {
  return queues_.graphics_queue;
}

vk::PhysicalDevice ContextVK::GetPhysicalDevice() const {
  return device_holder_->physical_device;
}

std::shared_ptr<FenceWaiterVK> ContextVK::GetFenceWaiter() const {
  return fence_waiter_;
}

std::shared_ptr<ResourceManagerVK> ContextVK::GetResourceManager() const {
  return resource_manager_;
}

std::shared_ptr<CommandPoolRecyclerVK> ContextVK::GetCommandPoolRecycler()
    const {
  return command_pool_recycler_;
}

std::shared_ptr<GPUTracerVK> ContextVK::GetGPUTracer() const {
  return gpu_tracer_;
}

std::shared_ptr<DescriptorPoolRecyclerVK> ContextVK::GetDescriptorPoolRecycler()
    const {
  return descriptor_pool_recycler_;
}

std::shared_ptr<CommandQueue> ContextVK::GetCommandQueue() const {
  return command_queue_vk_;
}

bool ContextVK::EnqueueCommandBuffer(
    std::shared_ptr<CommandBuffer> command_buffer) {
  if (should_batch_cmd_buffers_) {
    pending_command_buffers_.push_back(std::move(command_buffer));
    return true;
  } else {
    return GetCommandQueue()->Submit({command_buffer}).ok();
  }
}

bool ContextVK::FlushCommandBuffers() {
  if (pending_command_buffers_.empty()) {
    return true;
  }

  if (should_batch_cmd_buffers_) {
    bool result = GetCommandQueue()->Submit(pending_command_buffers_).ok();
    pending_command_buffers_.clear();
    return result;
  } else {
    return true;
  }
}

bool ContextVK::FinishQueue() {
  GetIdleWaiter()->WaitIdle();
  return true;
}

namespace {

void HashAttachmentDescription(
    size_t& seed,
    const std::optional<vk::AttachmentDescription>& desc) {
  if (!desc.has_value()) {
    seed = fml::HashCombine(seed, 0u);
    return;
  }
  seed = fml::HashCombine(
      seed, 1u, static_cast<uint32_t>(desc->flags),
      static_cast<uint32_t>(desc->format), static_cast<uint32_t>(desc->samples),
      static_cast<uint32_t>(desc->loadOp), static_cast<uint32_t>(desc->storeOp),
      static_cast<uint32_t>(desc->stencilLoadOp),
      static_cast<uint32_t>(desc->stencilStoreOp),
      static_cast<uint32_t>(desc->initialLayout),
      static_cast<uint32_t>(desc->finalLayout));
}

}  // namespace

size_t RenderPassKeyVK::Hash::operator()(const RenderPassKeyVK& key) const {
  size_t seed = 0u;
  HashAttachmentDescription(seed, key.color0);
  HashAttachmentDescription(seed, key.color0_resolve);
  HashAttachmentDescription(seed, key.depth_stencil);
  seed = fml::HashCombine(seed, static_cast<uint32_t>(key.enable_input_attachments));
  return seed;
}

SharedHandleVK<vk::RenderPass> RenderPassCacheVK::GetOrCreate(
    const std::shared_ptr<DeviceHolderVK>& device_holder,
    const RenderPassBuilderVK& builder,
    std::string_view debug_label) {
  if (!device_holder || !device_holder->GetDevice()) {
    return {};
  }

  const bool cacheable = builder.GetColorAttachments().empty() &&
                         builder.GetResolves().empty();
  if (!cacheable) {
    TRACE_EVENT0("impeller", "vkCreateRenderPass");
    auto pass = builder.Build(device_holder->GetDevice());
    if (!pass) {
      return {};
    }
    if (!debug_label.empty()) {
      ContextVK::SetDebugName(device_holder->GetDevice(), pass.get(),
                              debug_label);
    }
    return MakeSharedVK(std::move(pass), device_holder);
  }

  RenderPassKeyVK key;
  key.color0 = builder.GetColor0();
  key.color0_resolve = builder.GetColor0Resolve();
  key.depth_stencil = builder.GetDepthStencil();
  key.enable_input_attachments = builder.GetEnableInputAttachments();

  std::shared_ptr<InFlightEntry> leader_entry;
  std::shared_ptr<InFlightEntry> wait_entry;
  {
    Lock lock(mutex_);
    if (auto it = cache_.find(key); it != cache_.end()) {
      return it->second;
    }
    if (auto it = in_flight_.find(key); it != in_flight_.end()) {
      wait_entry = it->second;
    } else {
      leader_entry = std::make_shared<InFlightEntry>();
      in_flight_.emplace(key, leader_entry);
    }
  }

  if (wait_entry) {
    TRACE_EVENT0("impeller", "RenderPassCacheVK::WaitInFlight");
    wait_entry->done.Wait();
    return wait_entry->pass;
  }

  SharedHandleVK<vk::RenderPass> shared_pass;
  {
    TRACE_EVENT0("impeller", "vkCreateRenderPass");
    auto pass = builder.Build(device_holder->GetDevice());
    if (pass) {
      if (!debug_label.empty()) {
        ContextVK::SetDebugName(device_holder->GetDevice(), pass.get(),
                                debug_label);
      }
      shared_pass = MakeSharedVK(std::move(pass), device_holder);
    }
  }

  leader_entry->pass = shared_pass;
  {
    Lock lock(mutex_);
    in_flight_.erase(key);
    if (shared_pass && !cleared_) {
      auto [it, inserted] = cache_.emplace(key, shared_pass);
      shared_pass = it->second;
      leader_entry->pass = shared_pass;
    }
  }
  leader_entry->done.Signal();
  return shared_pass;
}

void RenderPassCacheVK::Clear() {
  Lock lock(mutex_);
  cleared_ = true;
  cache_.clear();
}

SharedHandleVK<vk::RenderPass> ContextVK::GetOrCreateRenderPass(
    const RenderPassBuilderVK& builder,
    std::string_view debug_label) const {
  if (!render_pass_cache_) {
    return {};
  }
  return render_pass_cache_->GetOrCreate(GetDeviceHolder(), builder,
                                         debug_label);
}

// Creating a render pass is observed to take an additional 6-10ms on Mali
// devices as the driver lazily compiles internal tile readback shaders. Warm
// the onscreen MSAA render pass asynchronously into the shared single-flight
// render pass cache so neither the raster thread nor concurrent pipeline
// compilations stall or trigger duplicate driver shader compilations.
void ContextVK::InitializeCommonlyUsedShadersIfNeeded() const {
  if (!device_holder_ || !device_holder_->GetDevice() ||
      !device_capabilities_ || !render_pass_cache_ ||
      !init_commonly_used_shaders_flag_) {
    return;
  }
  std::call_once(*init_commonly_used_shaders_flag_, [this]() {
    // Mali compiles internal tile meta-shaders lazily inside vkCreateRenderPass
    // (~3x slower on efficiency cores than mid-tier cores). Gate async pipeline
    // compiles until the onscreen MSAA render pass finishes warming and steer
    // warmup tasks onto mid-tier cores on ARM Mali only, avoiding adding queue
    // barriers or affinity changes on Adreno/PowerVR/Xclipse.
    const bool is_arm =
        driver_info_ && driver_info_->GetVendor() == VendorVK::kARM;
    const bool run_async = raster_message_loop_ != nullptr;
    std::weak_ptr<PipelineLibraryVK> weak_library;
    fml::ScopedCleanupClosure release_barrier;
    if (run_async && is_arm && pipeline_library_) {
      pipeline_library_->SetWarmupBarrier();
      weak_library = pipeline_library_;
      release_barrier = fml::ScopedCleanupClosure([weak_library]() {
        if (auto lib = weak_library.lock()) {
          lib->ReleaseWarmupBarrier();
        }
      });
    }
    auto warm_task = [device_holder = device_holder_,
                      caps = device_capabilities_,
                      cache = render_pass_cache_,
                      weak_library = std::move(weak_library),
                      use_balanced = run_async && is_arm,
                      release_barrier = std::move(release_barrier)]() mutable {
      ScopedBalancedWorkerAffinity balanced_affinity(use_balanced);
      TRACE_EVENT0("impeller", "WarmCommonlyUsedRenderPass");
      const PixelFormat color_format = caps->GetDefaultColorFormat();
      const PixelFormat depth_stencil_format =
          caps->GetDefaultDepthStencilFormat();
      const PixelFormat stencil_format = caps->GetDefaultStencilFormat();
      const auto& stencil_config =
          RenderTarget::kDefaultStencilAttachmentConfig;

      RenderPassBuilderVK builder;
      builder.SetEnableInputAttachments(false);
      builder.SetColorAttachment(
          /*index=*/0u,
          /*format=*/color_format,
          /*sample_count=*/SampleCount::kCount4,
          /*load_action=*/LoadAction::kClear,
          /*store_action=*/StoreAction::kMultisampleResolve,
          /*current_layout=*/vk::ImageLayout::eUndefined,
          /*is_swapchain=*/true);
      if (depth_stencil_format != PixelFormat::kUnknown) {
        builder.SetDepthStencilAttachment(depth_stencil_format,
                                          SampleCount::kCount4,
                                          stencil_config.load_action,
                                          stencil_config.store_action);
      } else if (stencil_format != PixelFormat::kUnknown) {
        builder.SetStencilAttachment(stencil_format, SampleCount::kCount4,
                                     stencil_config.load_action,
                                     stencil_config.store_action);
      }
      (void)cache->GetOrCreate(device_holder, builder,
                               "PrewarmedOnscreenMSAARenderPass");
      if (auto lib = weak_library.lock()) {
        lib->ReleaseWarmupBarrier();
      }
    };

    if (run_async) {
      raster_message_loop_->GetTaskRunner()->PostTask(
          fml::MakeCopyable(std::move(warm_task)));
    } else {
      warm_task();
    }
  });
}

void ContextVK::PrewarmTransferPipelinesIfNeeded() const {
  if (!prewarm_transfer_pipelines_flag_) {
    return;
  }
  std::call_once(*prewarm_transfer_pipelines_flag_, [this]() {
    TRACE_EVENT0("impeller", "PrewarmTransferPipelines");
    std::shared_ptr<DeviceHolderImpl> holder = device_holder_;
    if (!holder || !holder->GetDevice() || !holder->GetPhysicalDevice() ||
        !device_capabilities_ || !queues_.graphics_queue) {
      return;
    }
    const vk::Device& device = holder->GetDevice();
    const vk::PhysicalDeviceMemoryProperties mem_props =
        holder->GetPhysicalDevice().getMemoryProperties();
    if (mem_props.memoryTypeCount == 0u) {
      return;
    }

    auto find_memory_type =
        [&mem_props](uint32_t type_bits,
                     vk::MemoryPropertyFlags required) -> int32_t {
      for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0u &&
            (mem_props.memoryTypes[i].propertyFlags & required) == required) {
          return static_cast<int32_t>(i);
        }
      }
      for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) != 0u) {
          return static_cast<int32_t>(i);
        }
      }
      return -1;
    };

    std::vector<vk::UniqueDeviceMemory> memories;
    std::vector<vk::UniqueImage> images;
    vk::UniqueBuffer staging_buffer;

    vk::BufferCreateInfo buf_info;
    buf_info.size = 4096u;
    buf_info.usage = vk::BufferUsageFlagBits::eTransferSrc;
    buf_info.sharingMode = vk::SharingMode::eExclusive;
    auto [buf_res, buf] = device.createBufferUnique(buf_info);
    if (buf_res != vk::Result::eSuccess || !buf) {
      return;
    }
    staging_buffer = std::move(buf);

    vk::MemoryRequirements buf_reqs =
        device.getBufferMemoryRequirements(staging_buffer.get());
    int32_t buf_mem_idx = find_memory_type(
        buf_reqs.memoryTypeBits, vk::MemoryPropertyFlagBits::eHostVisible);
    if (buf_mem_idx < 0) {
      return;
    }
    vk::MemoryAllocateInfo buf_alloc_info;
    buf_alloc_info.allocationSize = std::max<vk::DeviceSize>(buf_reqs.size, 1u);
    buf_alloc_info.memoryTypeIndex = static_cast<uint32_t>(buf_mem_idx);
    auto [buf_mem_res, buf_mem] = device.allocateMemoryUnique(buf_alloc_info);
    if (buf_mem_res != vk::Result::eSuccess || !buf_mem) {
      return;
    }
    if (device.bindBufferMemory(staging_buffer.get(), buf_mem.get(), 0u) !=
        vk::Result::eSuccess) {
      return;
    }
    memories.push_back(std::move(buf_mem));

    const PixelFormat alpha_fmt =
        device_capabilities_->GetDefaultGlyphAtlasFormat();
    const std::array<PixelFormat, 2> target_formats = {
        alpha_fmt, PixelFormat::kR8G8B8A8UNormInt};
    const vk::ImageUsageFlags image_usage =
        vk::ImageUsageFlagBits::eSampled |
        vk::ImageUsageFlagBits::eTransferSrc |
        vk::ImageUsageFlagBits::eTransferDst;

    for (size_t i = 0; i < target_formats.size(); ++i) {
      if (i == 1u && target_formats[1] == target_formats[0]) {
        continue;
      }
      const vk::Format vk_format = ToVKImageFormat(target_formats[i]);
      if (vk_format == vk::Format::eUndefined) {
        continue;
      }
      vk::ImageCreateInfo img_info;
      img_info.imageType = vk::ImageType::e2D;
      img_info.format = vk_format;
      img_info.extent = vk::Extent3D{16u, 16u, 1u};
      img_info.mipLevels = 1u;
      img_info.arrayLayers = 1u;
      img_info.samples = vk::SampleCountFlagBits::e1;
      img_info.tiling = vk::ImageTiling::eOptimal;
      img_info.usage = image_usage;
      img_info.sharingMode = vk::SharingMode::eExclusive;
      img_info.initialLayout = vk::ImageLayout::eUndefined;

      auto [img_res, img] = device.createImageUnique(img_info);
      if (img_res != vk::Result::eSuccess || !img) {
        continue;
      }
      vk::MemoryRequirements img_reqs =
          device.getImageMemoryRequirements(img.get());
      int32_t img_mem_idx = find_memory_type(
          img_reqs.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
      if (img_mem_idx < 0) {
        continue;
      }
      vk::MemoryAllocateInfo img_alloc_info;
      img_alloc_info.allocationSize =
          std::max<vk::DeviceSize>(img_reqs.size, 1u);
      img_alloc_info.memoryTypeIndex = static_cast<uint32_t>(img_mem_idx);
      auto [img_mem_res, img_mem] = device.allocateMemoryUnique(img_alloc_info);
      if (img_mem_res != vk::Result::eSuccess || !img_mem) {
        continue;
      }
      if (device.bindImageMemory(img.get(), img_mem.get(), 0u) !=
          vk::Result::eSuccess) {
        continue;
      }
      memories.push_back(std::move(img_mem));
      images.push_back(std::move(img));
    }

    if (images.empty()) {
      return;
    }

    vk::CommandPoolCreateInfo pool_info;
    pool_info.queueFamilyIndex = queues_.graphics_queue->GetIndex().family;
    pool_info.flags = vk::CommandPoolCreateFlagBits::eTransient;
    auto [pool_res, cmd_pool] = device.createCommandPoolUnique(pool_info);
    if (pool_res != vk::Result::eSuccess || !cmd_pool) {
      return;
    }

    vk::CommandBufferAllocateInfo cb_info;
    cb_info.commandPool = cmd_pool.get();
    cb_info.level = vk::CommandBufferLevel::ePrimary;
    cb_info.commandBufferCount = 1u;
    auto [cb_res, cmd_buffers] = device.allocateCommandBuffersUnique(cb_info);
    if (cb_res != vk::Result::eSuccess || cmd_buffers.empty()) {
      return;
    }
    const vk::CommandBuffer& cmd = cmd_buffers[0].get();

    vk::CommandBufferBeginInfo begin_info;
    begin_info.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    if (cmd.begin(begin_info) != vk::Result::eSuccess) {
      return;
    }

    const vk::ImageSubresourceRange full_range(
        vk::ImageAspectFlagBits::eColor, 0u, 1u, 0u, 1u);
    const vk::ImageSubresourceLayers color_layer(
        vk::ImageAspectFlagBits::eColor, 0u, 0u, 1u);

    for (const auto& img : images) {
      vk::ImageMemoryBarrier to_dst;
      to_dst.srcAccessMask = {};
      to_dst.dstAccessMask = vk::AccessFlagBits::eShaderRead |
                             vk::AccessFlagBits::eTransferWrite;
      to_dst.oldLayout = vk::ImageLayout::eUndefined;
      to_dst.newLayout = vk::ImageLayout::eTransferDstOptimal;
      to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      to_dst.image = img.get();
      to_dst.subresourceRange = full_range;
      cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe,
                          vk::PipelineStageFlagBits::eFragmentShader |
                              vk::PipelineStageFlagBits::eTransfer,
                          {}, nullptr, nullptr, to_dst);

      vk::BufferImageCopy full_copy;
      full_copy.bufferOffset = 0u;
      full_copy.bufferRowLength = 0u;
      full_copy.bufferImageHeight = 0u;
      full_copy.imageSubresource = color_layer;
      full_copy.imageOffset = vk::Offset3D{0, 0, 0};
      full_copy.imageExtent = vk::Extent3D{16u, 16u, 1u};
      cmd.copyBufferToImage(staging_buffer.get(), img.get(),
                            vk::ImageLayout::eTransferDstOptimal, full_copy);

      vk::BufferImageCopy sub_copy = full_copy;
      sub_copy.imageOffset = vk::Offset3D{1, 1, 0};
      sub_copy.imageExtent = vk::Extent3D{7u, 7u, 1u};
      cmd.copyBufferToImage(staging_buffer.get(), img.get(),
                            vk::ImageLayout::eTransferDstOptimal, sub_copy);

      vk::ImageMemoryBarrier to_read;
      to_read.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
      to_read.dstAccessMask = vk::AccessFlagBits::eShaderRead;
      to_read.oldLayout = vk::ImageLayout::eTransferDstOptimal;
      to_read.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
      to_read.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      to_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      to_read.image = img.get();
      to_read.subresourceRange = full_range;
      cmd.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                          vk::PipelineStageFlagBits::eFragmentShader, {},
                          nullptr, nullptr, to_read);
    }

    [[maybe_unused]] auto end_res = cmd.end();
  });
}

void ContextVK::DisposeThreadLocalCachedResources() {
  {
    Lock lock(desc_pool_mutex_);
    cached_descriptor_pool_.erase(std::this_thread::get_id());
  }
  command_pool_recycler_->Dispose();
}

const std::shared_ptr<YUVConversionLibraryVK>&
ContextVK::GetYUVConversionLibrary() const {
  return yuv_conversion_library_;
}

const std::unique_ptr<DriverInfoVK>& ContextVK::GetDriverInfo() const {
  return driver_info_;
}

bool ContextVK::GetShouldEnableSurfaceControlSwapchain() const {
  return should_enable_surface_control_ &&
         CapabilitiesVK::Cast(*device_capabilities_)
             .SupportsExternalSemaphoreExtensions();
}

RuntimeStageBackend ContextVK::GetRuntimeStageBackend() const {
  return RuntimeStageBackend::kVulkan;
}

bool ContextVK::SubmitOnscreen(std::shared_ptr<CommandBuffer> cmd_buffer) {
  return EnqueueCommandBuffer(std::move(cmd_buffer));
}

const WorkaroundsVK& ContextVK::GetWorkarounds() const {
  return workarounds_;
}

}  // namespace impeller
