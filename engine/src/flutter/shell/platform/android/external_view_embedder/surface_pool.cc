// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/external_view_embedder/surface_pool.h"

#include <utility>

namespace flutter {

OverlayLayer::OverlayLayer(int id,
                           std::unique_ptr<AndroidSurface> android_surface,
                           std::unique_ptr<Surface> surface)
    : id(id),
      android_surface(std::move(android_surface)),
      surface(std::move(surface)) {};

OverlayLayer::~OverlayLayer() = default;

SurfacePool::SurfacePool(bool use_new_surface_methods)
    : state_(std::make_shared<SharedState>(use_new_surface_methods)) {}

SurfacePool::~SurfacePool() = default;

std::shared_ptr<OverlayLayer> SurfacePool::GetLayer(
    GrDirectContext* gr_context,
    const AndroidContext& android_context,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    const std::shared_ptr<AndroidSurfaceFactory>& surface_factory,
    const fml::RefPtr<fml::TaskRunner>& platform_task_runner,
    bool* was_preempted) {
  if (was_preempted != nullptr) {
    *was_preempted = false;
  }

  intptr_t gr_context_key = reinterpret_cast<intptr_t>(gr_context);
  std::vector<std::shared_ptr<OverlayLayer>> old_layers;
  std::vector<std::shared_ptr<OverlayLayer>> layers_to_resize;
  DlISize target_frame_size;
  bool need_java_destroy = false;
  bool need_new_layer = false;
  uint64_t create_generation = 0;
  std::shared_ptr<OverlayLayer> recycled_layer;

  {
    std::lock_guard lock(state_->mutex);
    target_frame_size = requested_frame_size_;
    if (requested_frame_size_ != current_frame_size_) {
      if (state_->use_new_surface_methods) {
        // The overlay surface is persistent, so resize it in place. Nothing
        // else resizes the swapchain: |Surface::AcquireFrame| ignores the size
        // it is handed.
        layers_to_resize = layers_;
      } else if (!layers_.empty()) {
        // Destroy current layers in the pool if the frame size has changed.
        old_layers.swap(layers_);
        available_layer_index_ = 0;
        state_->generation++;
        state_->pending_java_destroy = true;
      }
    }

    need_java_destroy = state_->pending_java_destroy;
    need_new_layer = available_layer_index_ >= layers_.size();
    if (!need_java_destroy && !need_new_layer) {
      recycled_layer = layers_[available_layer_index_];
      available_layer_index_++;
      current_frame_size_ = target_frame_size;
    } else {
      create_generation = state_->generation;
    }
  }

  // Release old native overlay surfaces on the raster thread before flushing
  // their Java ImageReaders on the platform thread.
  old_layers.clear();

  for (const std::shared_ptr<OverlayLayer>& layer : layers_to_resize) {
    layer->android_surface->OnScreenSurfaceResize(target_frame_size);
  }

  if (recycled_layer) {
    // Since the surfaces are recycled, it's possible that the GrContext is
    // different.
    if (gr_context_key != recycled_layer->gr_context_key) {
      recycled_layer->gr_context_key = gr_context_key;
      recycled_layer->surface =
          recycled_layer->android_surface->CreateGPUSurface(gr_context);
    }
    return recycled_layer;
  }

  std::unique_ptr<PlatformViewAndroidJNI::OverlayMetadata> java_metadata;
  auto platform_task = [state = state_, jni_facade, create_generation,
                        need_new_layer, &java_metadata]() {
    bool should_destroy = false;
    bool should_create = false;
    {
      std::lock_guard lock(state->mutex);
      if (state->pending_java_destroy) {
        state->pending_java_destroy = false;
        state->has_live_java_overlay = false;
        should_destroy = true;
      }
      should_create = need_new_layer && state->generation == create_generation;
    }
    if (should_destroy) {
      if (state->use_new_surface_methods) {
        jni_facade->destroyOverlaySurface2();
      } else {
        jni_facade->FlutterViewDestroyOverlaySurfaces();
      }
    }
    if (!should_create) {
      return;
    }
    java_metadata = state->use_new_surface_methods
                        ? jni_facade->createOverlaySurface2()
                        : jni_facade->FlutterViewCreateOverlaySurface();
    if (java_metadata && java_metadata->window) {
      bool became_stale = false;
      {
        std::lock_guard lock(state->mutex);
        if (state->generation != create_generation) {
          // A teardown or resize invalidated this generation while we were
          // creating the Java overlay surface; destroy it immediately on the
          // platform thread so it is not leaked.
          became_stale = true;
          state->pending_java_destroy = false;
          state->has_live_java_overlay = false;
        } else {
          state->has_live_java_overlay = true;
        }
      }
      if (became_stale) {
        java_metadata.reset();
        if (state->use_new_surface_methods) {
          jni_facade->destroyOverlaySurface2();
        } else {
          jni_facade->FlutterViewDestroyOverlaySurfaces();
        }
      }
    }
  };

  fml::PreemptibleWaitResult wait_result =
      fml::PreemptibleWaitResult::kCompleted;
  if (platform_task_runner) {
    wait_result = fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        platform_task_runner, std::move(platform_task),
        fml::PreemptionAction::kCancelTask);
  } else {
    platform_task();
  }

  if (wait_result == fml::PreemptibleWaitResult::kPreempted) {
    if (was_preempted != nullptr) {
      *was_preempted = true;
    }
    return nullptr;
  }

  FML_DCHECK(need_new_layer);
  if (!need_new_layer) {
    return nullptr;
  }

  if (!java_metadata || !java_metadata->window) {
    return nullptr;
  }

  std::unique_ptr<AndroidSurface> android_surface =
      surface_factory->CreateSurface();

  FML_CHECK(android_surface && android_surface->IsValid())
      << "Could not create an OpenGL, Vulkan or Software surface to set up "
         "rendering.";

  android_surface->SetNativeWindow(java_metadata->window, jni_facade);
  android_surface->SetupImpellerSurface();

  std::unique_ptr<Surface> surface =
      android_surface->CreateGPUSurface(gr_context);

  std::shared_ptr<OverlayLayer> layer = std::make_shared<OverlayLayer>(
      java_metadata->id, std::move(android_surface), std::move(surface));
  layer->gr_context_key = gr_context_key;

  bool became_stale = false;
  {
    std::lock_guard lock(state_->mutex);
    if (state_->generation != create_generation) {
      became_stale = true;
      state_->pending_java_destroy = true;
    } else {
      layers_.push_back(layer);
      available_layer_index_++;
      current_frame_size_ = target_frame_size;
    }
  }
  if (became_stale) {
    layer.reset();
    if (platform_task_runner) {
      fml::TaskRunner::RunNowOrPostTask(platform_task_runner,
                                        [state = state_, jni_facade]() {
                                          DestroyJavaLayers(state, jni_facade);
                                        });
    } else {
      DestroyJavaLayers(state_, jni_facade);
    }
    return nullptr;
  }
  return layer;
}

void SurfacePool::RecycleLayers() {
  std::lock_guard lock(state_->mutex);
  available_layer_index_ = 0;
}

bool SurfacePool::HasLayers() {
  std::lock_guard lock(state_->mutex);
  return !layers_.empty();
}

void SurfacePool::DestroyLayers(
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    const fml::RefPtr<fml::TaskRunner>& platform_task_runner) {
  std::vector<std::shared_ptr<OverlayLayer>> old_layers;
  bool should_destroy_java = false;
  {
    std::lock_guard lock(state_->mutex);
    old_layers.swap(layers_);
    available_layer_index_ = 0;
    state_->generation++;
    if (!old_layers.empty() || state_->pending_java_destroy ||
        state_->has_live_java_overlay) {
      state_->pending_java_destroy = true;
      should_destroy_java = true;
    }
  }

  // Release native surface handles before closing Java ImageReaders.
  old_layers.clear();

  if (!should_destroy_java) {
    return;
  }

  auto destroy_task = [state = state_, jni_facade]() {
    DestroyJavaLayers(state, jni_facade);
  };
  if (platform_task_runner) {
    (void)fml::TaskRunner::RunNowOrPostTaskAndWaitWithPreemption(
        platform_task_runner, std::move(destroy_task),
        fml::PreemptionAction::kRunAsynchronously);
  } else {
    destroy_task();
  }
}

void SurfacePool::DestroyPendingLayers(
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  DestroyJavaLayers(state_, jni_facade);
}

std::vector<std::shared_ptr<OverlayLayer>> SurfacePool::TakeLayers() {
  std::lock_guard lock(state_->mutex);
  std::vector<std::shared_ptr<OverlayLayer>> layers;
  layers.swap(layers_);
  available_layer_index_ = 0;
  state_->generation++;
  if (!layers.empty() || state_->has_live_java_overlay) {
    state_->pending_java_destroy = true;
  }
  return layers;
}

bool SurfacePool::HasPendingDestroy() {
  std::lock_guard lock(state_->mutex);
  return state_->pending_java_destroy;
}

// static
void SurfacePool::DestroyJavaLayers(
    const std::shared_ptr<SharedState>& state,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade) {
  bool should_destroy = false;
  {
    std::lock_guard lock(state->mutex);
    if (state->pending_java_destroy) {
      state->pending_java_destroy = false;
      state->has_live_java_overlay = false;
      should_destroy = true;
    }
  }
  if (!should_destroy) {
    return;
  }
  if (state->use_new_surface_methods) {
    jni_facade->destroyOverlaySurface2();
  } else {
    jni_facade->FlutterViewDestroyOverlaySurfaces();
  }
}

std::vector<std::shared_ptr<OverlayLayer>> SurfacePool::GetUnusedLayers() {
  std::lock_guard lock(state_->mutex);
  std::vector<std::shared_ptr<OverlayLayer>> results;
  for (size_t i = available_layer_index_; i < layers_.size(); i++) {
    results.push_back(layers_[i]);
  }
  return results;
}

void SurfacePool::SetFrameSize(DlISize frame_size) {
  std::lock_guard lock(state_->mutex);
  requested_frame_size_ = frame_size;
}

void SurfacePool::ResetLayers() {
  std::lock_guard lock(state_->mutex);
  available_layer_index_ = 0;
}

void SurfacePool::TrimLayers() {
  std::lock_guard lock(state_->mutex);
  layers_.erase(layers_.begin() + available_layer_index_, layers_.end());
  available_layer_index_ = 0;
}

}  // namespace flutter
