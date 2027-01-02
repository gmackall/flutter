// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/surface/platform_view_underlays.h"

#include <dlfcn.h>
#include <sys/system_properties.h>

#include <cstring>
#include <utility>

#include "flutter/fml/logging.h"
#include "flutter/fml/trace_event.h"

namespace flutter {

namespace {

// Mirrors of the NDK declarations. They are resolved dynamically because the
// engine's minimum NDK API level predates all of them.
struct Procs {
  ASurfaceControl* (*ASurfaceControl_fromJava)(JNIEnv*, jobject) = nullptr;
  void (*ASurfaceControl_acquire)(ASurfaceControl*) = nullptr;
  void (*ASurfaceControl_release)(ASurfaceControl*) = nullptr;
  ASurfaceTransaction* (*ASurfaceTransaction_create)() = nullptr;
  void (*ASurfaceTransaction_delete)(ASurfaceTransaction*) = nullptr;
  void (*ASurfaceTransaction_apply)(ASurfaceTransaction*) = nullptr;
  void (*ASurfaceTransaction_setVisibility)(ASurfaceTransaction*,
                                            ASurfaceControl*,
                                            int8_t) = nullptr;
  void (*ASurfaceTransaction_setPosition)(ASurfaceTransaction*,
                                          ASurfaceControl*,
                                          int32_t,
                                          int32_t) = nullptr;
  void (*ASurfaceTransaction_setScale)(ASurfaceTransaction*,
                                       ASurfaceControl*,
                                       float,
                                       float) = nullptr;

  bool valid = false;

  Procs() {
    void* lib = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
      return;
    }
#define RESOLVE(name)                                                   \
  name = reinterpret_cast<decltype(name)>(::dlsym(lib, #name));          \
  all = all && (name != nullptr);
    bool all = true;
    RESOLVE(ASurfaceControl_fromJava);           // API 34.
    RESOLVE(ASurfaceControl_acquire);            // API 31.
    RESOLVE(ASurfaceControl_release);            // API 29.
    RESOLVE(ASurfaceTransaction_create);         // API 29.
    RESOLVE(ASurfaceTransaction_delete);         // API 29.
    RESOLVE(ASurfaceTransaction_apply);          // API 29.
    RESOLVE(ASurfaceTransaction_setVisibility);  // API 29.
    RESOLVE(ASurfaceTransaction_setPosition);    // API 31.
    RESOLVE(ASurfaceTransaction_setScale);       // API 31.
#undef RESOLVE
    valid = all;
  }
};

const Procs& GetProcs() {
  static const Procs procs;
  return procs;
}

constexpr int8_t kVisibilityHide = 0;
constexpr int8_t kVisibilityShow = 1;

}  // namespace

PlatformViewUnderlays& PlatformViewUnderlays::GetInstance() {
  static PlatformViewUnderlays* instance = new PlatformViewUnderlays();
  return *instance;
}

bool PlatformViewUnderlays::IsEnabled() {
  static const bool enabled = []() {
    char value[PROP_VALUE_MAX] = {0};
    if (__system_property_get("debug.flutter.pv_underlay", value) <= 0) {
      return false;
    }
    const bool requested =
        ::strcmp(value, "1") == 0 || ::strcmp(value, "true") == 0;
    if (requested && !GetProcs().valid) {
      FML_LOG(ERROR) << "debug.flutter.pv_underlay requires Android 14.";
      return false;
    }
    if (requested) {
      FML_LOG(IMPORTANT) << "Platform view underlays (Pattern U) enabled.";
    }
    return requested;
  }();
  return enabled;
}

void PlatformViewUnderlays::Register(JNIEnv* env,
                                     int64_t view_id,
                                     jobject surface_control) {
  const Procs& procs = GetProcs();
  if (!procs.valid || surface_control == nullptr) {
    return;
  }
  // `ASurfaceControl_fromJava` does not transfer a reference; take our own so
  // the native handle outlives the Java object.
  ASurfaceControl* control =
      procs.ASurfaceControl_fromJava(env, surface_control);
  if (control == nullptr) {
    return;
  }
  procs.ASurfaceControl_acquire(control);

  ASurfaceControl* previous = nullptr;
  {
    std::scoped_lock lock(mutex_);
    Entry& entry = entries_[view_id];
    previous = entry.control;
    entry = Entry{.control = control};
  }
  if (previous != nullptr) {
    procs.ASurfaceControl_release(previous);
  }
}

void PlatformViewUnderlays::Unregister(int64_t view_id) {
  ASurfaceControl* control = nullptr;
  {
    std::scoped_lock lock(mutex_);
    auto found = entries_.find(view_id);
    if (found == entries_.end()) {
      return;
    }
    control = found->second.control;
    entries_.erase(found);
  }
  if (control != nullptr) {
    GetProcs().ASurfaceControl_release(control);
  }
}

bool PlatformViewUnderlays::IsReady(int64_t view_id) const {
  std::scoped_lock lock(mutex_);
  return entries_.find(view_id) != entries_.end();
}

void PlatformViewUnderlays::SetFramePlacements(
    std::vector<Placement> placements) {
  std::scoped_lock lock(mutex_);
  pending_ = std::move(placements);
  has_pending_ = true;
}

ASurfaceTransaction* PlatformViewUnderlays::CreateFrameTransaction() {
  const Procs& procs = GetProcs();
  if (!procs.valid) {
    return nullptr;
  }
  ASurfaceTransaction* tx = procs.ASurfaceTransaction_create();
  if (tx == nullptr) {
    return nullptr;
  }

  std::scoped_lock lock(mutex_);
  if (!has_pending_) {
    return tx;
  }
  has_pending_ = false;
  TRACE_EVENT0("flutter", "PlatformViewUnderlays::WritePlacements");

  for (auto& [view_id, entry] : entries_) {
    const Placement* placement = nullptr;
    for (const Placement& candidate : pending_) {
      if (candidate.view_id == view_id) {
        placement = &candidate;
        break;
      }
    }
    if (placement == nullptr) {
      if (entry.visible) {
        procs.ASurfaceTransaction_setVisibility(tx, entry.control,
                                                kVisibilityHide);
        entry.visible = false;
      }
      continue;
    }
    procs.ASurfaceTransaction_setPosition(tx, entry.control,
                                          static_cast<int32_t>(placement->x),
                                          static_cast<int32_t>(placement->y));
    const bool scaled =
        placement->scale_x != 1.0f || placement->scale_y != 1.0f;
    if (scaled || entry.scaled) {
      procs.ASurfaceTransaction_setScale(tx, entry.control, placement->scale_x,
                                         placement->scale_y);
      entry.scaled = scaled;
    }
    if (!entry.visible) {
      procs.ASurfaceTransaction_setVisibility(tx, entry.control,
                                              kVisibilityShow);
      entry.visible = true;
    }
  }
  pending_.clear();
  return tx;
}

void PlatformViewUnderlays::ApplyAndDelete(ASurfaceTransaction* transaction) {
  if (transaction == nullptr) {
    return;
  }
  const Procs& procs = GetProcs();
  procs.ASurfaceTransaction_apply(transaction);
  procs.ASurfaceTransaction_delete(transaction);
}

}  // namespace flutter
