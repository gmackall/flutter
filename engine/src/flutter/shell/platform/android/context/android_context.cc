// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/context/android_context.h"

#include "flutter/impeller/entity/contents/content_context.h"
#include "flutter/impeller/renderer/pipeline_library.h"

namespace flutter {

AndroidContext::AndroidContext(AndroidRenderingAPI rendering_api)
    : rendering_api_(rendering_api) {}

AndroidContext::~AndroidContext() {
#if !SLIMPELLER
  if (main_context_) {
    main_context_->releaseResourcesAndAbandonContext();
  }
#endif  // !SLIMPELLER
  if (impeller_context_) {
    impeller_context_->Shutdown();
  }
};

AndroidRenderingAPI AndroidContext::RenderingApi() const {
  return rendering_api_;
}

bool AndroidContext::IsValid() const {
  return true;
}

void AndroidContext::SetMainSkiaContext(
    const sk_sp<GrDirectContext>& main_context) {
  NOT_SLIMPELLER(main_context_ = main_context);
}

sk_sp<GrDirectContext> AndroidContext::GetMainSkiaContext() const {
#if !SLIMPELLER
  return main_context_;
#else
  return nullptr;
#endif  // !SLIMPELLER
}

void AndroidContext::SetImpellerContext(
    const std::shared_ptr<impeller::Context>& impeller_context) {
  impeller_context_ = impeller_context;
}

std::shared_ptr<impeller::Context> AndroidContext::GetImpellerContext() const {
  return impeller_context_;
}

bool AndroidContext::IsDynamicSelection() const {
  return false;
}

void AndroidContext::StartWarmingDefaultPipelines(
    const fml::RefPtr<fml::TaskRunner>& raster_task_runner) {
  // Compiling the default pipelines before the first surface is created
  // shortens startup on OpenGL ES. It is not done for Vulkan, where warming
  // every default pipeline was not a clear win and may regress startup for
  // apps that only use a few pipelines on their first frame
  // (https://github.com/flutter/flutter/issues/196453).
  if (started_warming_default_pipelines_.exchange(true)) {
    return;
  }
  std::shared_ptr<impeller::Context> impeller_context = GetImpellerContext();
  if (impeller_context && impeller_context->GetBackendType() ==
                              impeller::Context::BackendType::kOpenGLES) {
    // Pause Wave 2 (non-Frame-1 gradients/blends/filters) until Frame 1
    // Present() so Wave 1 compiles without starving startup CPU cores, then
    // eagerly drain Wave 2 right after Frame 1 (with a 300ms safety fallback
    // for headless/background engines that never present a frame).
    std::shared_ptr<impeller::PipelineLibrary> pipeline_library =
        impeller_context->GetPipelineLibrary();
    if (pipeline_library) {
      pipeline_library->SetLowPriorityCompilesPaused(true);
    }
    // PipelineLibraryGLES is thread-safe, so request the default pipelines
    // immediately on the IO thread right after the resource context becomes
    // current instead of waiting behind surface setup on the raster thread.
    impeller::ContentContext::WarmDefaultPipelines(*impeller_context);
    if (pipeline_library) {
      if (raster_task_runner) {
        std::weak_ptr<impeller::PipelineLibrary> weak_library =
            pipeline_library;
        raster_task_runner->PostDelayedTask(
            [weak_library]() {
              if (auto library = weak_library.lock()) {
                library->ReleaseLowPriorityCompiles();
              }
            },
            fml::TimeDelta::FromMilliseconds(300));
      } else {
        pipeline_library->ReleaseLowPriorityCompiles();
      }
    }
  }
}

}  // namespace flutter
