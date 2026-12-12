// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_CONTEXT_VK_IMPELLER_H_
#define FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_CONTEXT_VK_IMPELLER_H_

#include <string>

#include "flutter/fml/macros.h"
#include "flutter/fml/native_library.h"
#include "flutter/shell/platform/android/context/android_context.h"

namespace flutter {

class AndroidContextVKImpeller : public AndroidContext {
 public:
  explicit AndroidContextVKImpeller(
      const AndroidContext::ContextSettings& settings);

  ~AndroidContextVKImpeller();

  // |AndroidContext|
  bool IsValid() const override;

  // True when Vulkan initialization failed for a deterministic reason
  // (device selection failure or blocklisted driver with >=1 captured ICD
  // driver) rather than a transient CreateContext() failure (e.g. OOM).
  bool IsDeterministicRejection() const;

  // Serialized "icd|<path>|<ino>|<size>|<mtim_sec>|<mtim_nsec>\n" lines for
  // loaded Vulkan ICD libraries captured during a deterministic rejection.
  const std::string& GetVulkanIcdFingerprint() const;

  // |AndroidContext|
  AndroidRenderingAPI RenderingApi() const override;

 private:
  fml::RefPtr<fml::NativeLibrary> vulkan_dylib_;
  bool is_valid_ = false;
  bool is_deterministic_rejection_ = false;
  std::string vulkan_icd_fingerprint_;

  FML_DISALLOW_COPY_AND_ASSIGN(AndroidContextVKImpeller);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_ANDROID_ANDROID_CONTEXT_VK_IMPELLER_H_
