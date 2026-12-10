// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <dlfcn.h>
#include <elf.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <thread>

#include "flutter/fml/platform/android/jni_util.h"
#include "flutter/shell/platform/android/android_image_generator.h"
#include "flutter/shell/platform/android/flutter_main.h"
#include "flutter/shell/platform/android/platform_view_android.h"
#include "flutter/shell/platform/android/vsync_waiter_android.h"

namespace {

// Lock-free ELF PT_LOAD prefetch of the orderfile-packed startup hot prefix of
// libflutter.so on a background thread so sequential UFS readahead overlaps
// with FlutterLoader / Activity startup without touching bionic's g_dl_mutex.
void PrefetchFlutterHotPrefixAsync(void* symbol_in_self) {
  Dl_info dli{};
  if (!dladdr(symbol_in_self, &dli) || !dli.dli_fbase) {
    return;
  }
  const auto base = reinterpret_cast<uintptr_t>(dli.dli_fbase);
  const auto* ehdr = reinterpret_cast<const Elf64_Ehdr*>(base);
  if (std::memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
      ehdr->e_ident[EI_CLASS] != ELFCLASS64) {
    return;
  }
  const auto* phdrs =
      reinterpret_cast<const Elf64_Phdr*>(base + ehdr->e_phoff);
  const auto symbol_addr = reinterpret_cast<uintptr_t>(symbol_in_self);
  uintptr_t text_addr = 0;
  size_t text_len = 0;
  constexpr size_t kMaxHotPrefixBytes = 2048 * 1024;  // 2.0 MiB orderfile hot prefix
  for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
    if (phdrs[i].p_type == PT_LOAD && (phdrs[i].p_flags & PF_X) != 0) {
      const uintptr_t seg_start = base + phdrs[i].p_vaddr;
      const uintptr_t seg_end = seg_start + phdrs[i].p_memsz;
      // With merged RX segments, PT_LOAD(PF_X) starts at vaddr 0x0 (.rodata +
      // .eh_frame). Anchor the prefetch at JNI_OnLoad (start of the
      // orderfile-packed hot .text prefix) when it lies in this segment.
      text_addr = (symbol_addr >= seg_start && symbol_addr < seg_end)
                      ? symbol_addr
                      : seg_start;
      text_len = std::min<size_t>(seg_end - text_addr, kMaxHotPrefixBytes);
      break;
    }
  }
  if (text_addr == 0 || text_len == 0) {
    return;
  }
  const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const uintptr_t aligned_addr = text_addr & ~(page_size - 1);
  const size_t aligned_len = text_len + (text_addr - aligned_addr);
  // 1us cold-cache probe: if the midpoint of our hot prefix is already resident
  // in the OS page cache, skip spawning a prefetch thread and avoid mmap_lock
  // contention on warm launches.
  const uintptr_t probe_addr =
      (aligned_addr + (aligned_len / 2)) & ~(page_size - 1);
  unsigned char resident = 0;
  if (mincore(reinterpret_cast<void*>(probe_addr), page_size, &resident) == 0 &&
      (resident & 1) != 0) {
    return;
  }
  std::thread([aligned_addr, aligned_len]() {
    madvise(reinterpret_cast<void*>(aligned_addr), aligned_len, MADV_WILLNEED);
  }).detach();
}

}  // namespace

// This is called by the VM when the shared library is first loaded.
JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
  PrefetchFlutterHotPrefixAsync(reinterpret_cast<void*>(&JNI_OnLoad));

  // Initialize the Java VM.
  fml::jni::InitJavaVM(vm);

  JNIEnv* env = fml::jni::AttachCurrentThread();
  bool result = false;

  // Register FlutterMain.
  result = flutter::FlutterMain::Register(env);
  FML_CHECK(result);

  // Register PlatformView
  result = flutter::PlatformViewAndroid::Register(env);
  FML_CHECK(result);

  // Register VSyncWaiter.
  result = flutter::VsyncWaiterAndroid::Register(env);
  FML_CHECK(result);

  // Register AndroidImageDecoder.
  result = flutter::AndroidImageGenerator::Register(env);
  FML_CHECK(result);

  return JNI_VERSION_1_4;
}
