// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_LIBRARY_VK_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_LIBRARY_VK_H_

#include <atomic>

#include "flutter/fml/concurrent_message_loop.h"
#include "flutter/fml/unique_fd.h"
#include "impeller/base/backend_cast.h"
#include "impeller/base/thread.h"
#include "impeller/renderer/backend/vulkan/compute_pipeline_vk.h"
#include "impeller/renderer/backend/vulkan/pipeline_cache_vk.h"
#include "impeller/renderer/backend/vulkan/pipeline_compile_queue_vulkan.h"
#include "impeller/renderer/backend/vulkan/pipeline_vk.h"
#include "impeller/renderer/backend/vulkan/vk.h"
#include "impeller/renderer/pipeline.h"
#include "impeller/renderer/pipeline_library.h"

namespace impeller {

class ContextVK;
class RenderPassCacheVK;

class PipelineLibraryVK final
    : public PipelineLibrary,
      public BackendCast<PipelineLibraryVK, PipelineLibrary> {
 public:
  // |PipelineLibrary|
  ~PipelineLibraryVK() override;

  /// @brief Called each time a surface frame is acquired, on the thread that
  ///        acquires it (the raster thread in Flutter). Periodically persists
  ///        the pipeline cache.
  void DidAcquireSurfaceFrame();

  /// @brief Asynchronously persists the Vulkan pipeline cache to disk if
  ///        pipelines have been created since the last persist was posted.
  ///
  ///        Called from `DidAcquireSurfaceFrame` and
  ///        `SurfaceContextVK::TeardownSwapchain` (on the raster thread in
  ///        Flutter). The persist itself is posted to the context's concurrent
  ///        worker threads (see `PipelineCacheVK::PersistCacheToDisk`).
  void PersistPipelineCacheToDisk();

  const std::shared_ptr<PipelineCacheVK>& GetPSOCache() const;

  const std::shared_ptr<fml::ConcurrentTaskRunner>& GetWorkerTaskRunner() const;

  const std::shared_ptr<RenderPassCacheVK>& GetRenderPassCache() const;

 private:
  friend ContextVK;

  std::weak_ptr<DeviceHolderVK> device_holder_;
  std::shared_ptr<PipelineCacheVK> pso_cache_;
  std::shared_ptr<fml::ConcurrentTaskRunner> worker_task_runner_;
  std::shared_ptr<RenderPassCacheVK> render_pass_cache_;
  Mutex pipelines_mutex_;
  PipelineMap pipelines_ IPLR_GUARDED_BY(pipelines_mutex_);
  ComputePipelineMap compute_pipelines_ IPLR_GUARDED_BY(pipelines_mutex_);
  std::atomic_size_t frames_acquired_ = 0u;
  PipelineKey pipeline_key_ IPLR_GUARDED_BY(pipelines_mutex_) = 1;
  bool is_valid_ = false;
  /// Whether a pipeline has been created since the last persist was posted.
  /// Set on the thread that creates the pipeline, and cleared when a persist
  /// is posted.
  std::shared_ptr<std::atomic_bool> cache_dirty_ =
      std::make_shared<std::atomic_bool>(false);
  std::shared_ptr<PipelineCompileQueueVulkan> compile_queue_;

  PipelineLibraryVK(
      const std::shared_ptr<DeviceHolderVK>& device_holder,
      std::shared_ptr<const Capabilities> caps,
      fml::UniqueFD cache_directory,
      std::shared_ptr<fml::ConcurrentTaskRunner> worker_task_runner,
      std::shared_ptr<RenderPassCacheVK> render_pass_cache = nullptr);

  // |PipelineLibrary|
  bool IsValid() const override;

  // |PipelineLibrary|
  PipelineFuture<PipelineDescriptor> GetPipeline(
      PipelineDescriptor descriptor,
      bool async,
      bool threadsafe = false) override;

  // |PipelineLibrary|
  PipelineFuture<ComputePipelineDescriptor> GetPipeline(
      ComputePipelineDescriptor descriptor,
      bool async) override;

  // |PipelineLibrary|
  bool HasPipeline(const PipelineDescriptor& descriptor) override;

  // |PipelineLibrary|
  void RemovePipelinesWithEntryPoint(
      std::shared_ptr<const ShaderFunction> function) override;

  // |PipelineLibrary|
  void PerformEagerly(const PipelineDescriptor& descriptor) override;

  // |PipelineLibrary|
  void PersistCacheToDisk() override;

  // |PipelineLibrary|
  std::vector<uint8_t> LoadStartupManifest() const override;

  // |PipelineLibrary|
  void PersistStartupManifest(std::vector<uint8_t> data) override;

  // |PipelineLibrary|
  void SetAsyncCompileLowPriority(bool low_priority) override;

  // |PipelineLibrary|
  void ReleaseLowPriorityCompiles() override;

  /// Holds async compile worker dispatch until |ReleaseWarmupBarrier| runs.
  void SetWarmupBarrier();

  /// Releases the warmup barrier and dispatches queued async compile jobs.
  void ReleaseWarmupBarrier();

  std::unique_ptr<ComputePipelineVK> CreateComputePipeline(
      const ComputePipelineDescriptor& desc,
      PipelineKey pipeline_key);

  PipelineLibraryVK(const PipelineLibraryVK&) = delete;

  PipelineLibraryVK& operator=(const PipelineLibraryVK&) = delete;
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_PIPELINE_LIBRARY_VK_H_
