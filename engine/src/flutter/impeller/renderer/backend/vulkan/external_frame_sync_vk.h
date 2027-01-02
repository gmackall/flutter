// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_EXTERNAL_FRAME_SYNC_VK_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_EXTERNAL_FRAME_SYNC_VK_H_

#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

#include "flutter/fml/build_config.h"
#include "flutter/fml/unique_fd.h"
#include "impeller/base/thread.h"

#if FML_OS_ANDROID
#include <unistd.h>
#endif

namespace impeller {

class ContextVK;

// Experimental Pattern F helper: carries per-frame external sync_file wait
// fences and ref-counted resource guards (e.g., AImage owners) from the
// external view embedder to CommandQueueVK::Submit and
// AHBSwapchainImplVK::SubmitSignalForPresentReady without bloating ContextVK.
class ExternalFrameSyncVK {
 public:
  static bool HasAny() { return HasAnyFlag().load(std::memory_order_acquire); }

  static void Add(const ContextVK* ctx,
                  fml::UniqueFD wait_fence,
                  std::shared_ptr<void> resource) {
    if (!ctx) {
      return;
    }
    Lock lock(GetMutex());
    auto& entry = GetMap()[ctx];
    if (wait_fence.is_valid()) {
      entry.fences.push_back(std::move(wait_fence));
    }
    if (resource) {
      entry.resources.push_back(std::move(resource));
    }
    HasAnyFlag().store(true, std::memory_order_release);
  }

  static void Dup(const ContextVK* ctx,
                  std::vector<fml::UniqueFD>& out_fences,
                  std::vector<std::shared_ptr<void>>& out_resources) {
    if (!ctx || !HasAny()) {
      return;
    }
    Lock lock(GetMutex());
    auto it = GetMap().find(ctx);
    if (it == GetMap().end()) {
      return;
    }
#if FML_OS_ANDROID
    for (const auto& fd : it->second.fences) {
      if (fd.is_valid()) {
        int dup_fd = ::dup(fd.get());
        if (dup_fd >= 0) {
          out_fences.emplace_back(dup_fd);
        }
      }
    }
#endif
    for (const auto& res : it->second.resources) {
      out_resources.push_back(res);
    }
  }

  static void Take(const ContextVK* ctx,
                   std::vector<fml::UniqueFD>& out_fences,
                   std::vector<std::shared_ptr<void>>& out_resources) {
    if (!ctx || !HasAny()) {
      return;
    }
    Lock lock(GetMutex());
    auto& map = GetMap();
    auto it = map.find(ctx);
    if (it == map.end()) {
      return;
    }
    out_fences = std::move(it->second.fences);
    out_resources = std::move(it->second.resources);
    map.erase(it);
    HasAnyFlag().store(!map.empty(), std::memory_order_release);
  }

  static void Clear(const ContextVK* ctx) {
    if (!ctx || !HasAny()) {
      return;
    }
    Lock lock(GetMutex());
    auto& map = GetMap();
    map.erase(ctx);
    HasAnyFlag().store(!map.empty(), std::memory_order_release);
  }

 private:
  struct Entry {
    std::vector<fml::UniqueFD> fences;
    std::vector<std::shared_ptr<void>> resources;
  };

  static std::atomic<bool>& HasAnyFlag() {
    static std::atomic<bool> flag{false};
    return flag;
  }

  static Mutex& GetMutex() {
    static Mutex mu;
    return mu;
  }

  static std::unordered_map<const ContextVK*, Entry>& GetMap() {
    static auto* map = new std::unordered_map<const ContextVK*, Entry>();
    return *map;
  }
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_EXTERNAL_FRAME_SYNC_VK_H_
