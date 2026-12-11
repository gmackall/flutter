// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_GPU_GPU_SURFACE_GL_IMPELLER_H_
#define FLUTTER_SHELL_GPU_GPU_SURFACE_GL_IMPELLER_H_

#include <functional>
#include <memory>
#include <optional>

#include "flutter/common/graphics/gl_context_switch.h"
#include "flutter/flow/surface.h"
#include "flutter/fml/macros.h"
#include "flutter/fml/memory/weak_ptr.h"
#include "flutter/impeller/display_list/aiks_context.h"
#include "flutter/impeller/renderer/context.h"
#include "flutter/impeller/renderer/surface.h"
#include "flutter/shell/gpu/gpu_surface_gl_delegate.h"

namespace flutter {

class GPUSurfaceGLImpeller final : public Surface {
 public:
  // Optional hook allowing the platform surface to supply a swapchain-backed
  // Impeller surface (e.g. an AHardwareBuffer + ASurfaceControl swapchain).
  // Returning std::nullopt falls back to wrapping FBO 0; returning a nullptr
  // inside the optional indicates that the active swapchain skipped the frame.
  using AcquireSurfaceCallback =
      std::function<std::optional<std::unique_ptr<impeller::Surface>>(
          const DlISize&)>;

  explicit GPUSurfaceGLImpeller(
      GPUSurfaceGLDelegate* delegate,
      std::shared_ptr<impeller::Context> context,
      bool render_to_surface,
      std::shared_ptr<impeller::AiksContext> aiks_context = nullptr,
      AcquireSurfaceCallback acquire_surface_callback = nullptr);

  static std::shared_ptr<impeller::AiksContext> CreateAiksContext(
      std::shared_ptr<impeller::Context> context);

  // |Surface|
  ~GPUSurfaceGLImpeller() override;

  // |Surface|
  bool IsValid() override;

 private:
  GPUSurfaceGLDelegate* delegate_ = nullptr;
  std::shared_ptr<impeller::Context> impeller_context_;
  bool render_to_surface_ = true;
  std::shared_ptr<impeller::AiksContext> aiks_context_;
  AcquireSurfaceCallback acquire_surface_callback_;
  bool is_valid_ = false;
  bool released_low_priority_pipelines_ = false;
  fml::TaskRunnerAffineWeakPtrFactory<GPUSurfaceGLImpeller> weak_factory_;

  // |Surface|
  std::unique_ptr<SurfaceFrame> AcquireFrame(const DlISize& size) override;

  // |Surface|
  DlMatrix GetRootTransformation() const override;

  // |Surface|
  GrDirectContext* GetContext() override;

  // |Surface|
  std::unique_ptr<GLContextResult> MakeRenderContextCurrent() override;

  // |Surface|
  bool ClearRenderContext() override;

  // |Surface|
  bool AllowsDrawingWhenGpuDisabled() const override;

  // |Surface|
  bool EnableRasterCache() const override;

  // |Surface|
  std::shared_ptr<impeller::AiksContext> GetAiksContext() const override;

  FML_DISALLOW_COPY_AND_ASSIGN(GPUSurfaceGLImpeller);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_GPU_GPU_SURFACE_GL_IMPELLER_H_
