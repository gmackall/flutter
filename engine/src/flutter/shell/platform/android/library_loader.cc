// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "flutter/fml/platform/android/jni_util.h"
#include "flutter/fml/trace_event.h"
#include "flutter/shell/platform/android/android_image_generator.h"
#include "flutter/shell/platform/android/flutter_main.h"
#include "flutter/shell/platform/android/platform_view_android.h"
#include "flutter/shell/platform/android/vsync_waiter_android.h"

namespace {

// Android GKI's force_page_cache_ra() silently caps a single
// madvise(MADV_WILLNEED) or readahead() call to max(bdi->io_pages, ra_pages)
// (128 KiB on sda/dm-*, 1 MiB on dm-verity). Looping in 128 KiB chunks ensures
// 100% page-cache coverage with zero silent truncation across all devices.
constexpr size_t kPrefetchChunkBytes = 128 * 1024;

// Minimum process major page faults (disk reads) observed by JNI_OnLoad to
// classify a launch as cold-page-cache. On Android GKI (CVE-2019-5489),
// mincore() returns fake 100%-resident bits for app UIDs on system-owned
// base.apk, whereas getrusage(RUSAGE_SELF).ru_majflt is exact: 0 on warm
// launches vs ~100-300 after bindApplication + dlopen(libflutter.so) when cold.
constexpr long kColdPageCacheMinMajorFaults = 4;

void MadviseWillNeedChunked(uintptr_t addr, size_t len, size_t page_size) {
  if (addr == 0 || len == 0 || page_size == 0) {
    return;
  }
  const uintptr_t aligned = addr & ~(page_size - 1);
  const size_t total =
      ((len + (addr - aligned) + page_size - 1) / page_size) * page_size;
  for (size_t off = 0; off < total; off += kPrefetchChunkBytes) {
    const size_t chunk = std::min(kPrefetchChunkBytes, total - off);
    madvise(reinterpret_cast<void*>(aligned + off), chunk, MADV_WILLNEED);
  }
}

void ReadaheadFdChunked(int fd, uint64_t offset, size_t len) {
  for (size_t off = 0; off < len; off += kPrefetchChunkBytes) {
    const size_t chunk = std::min(kPrefetchChunkBytes, len - off);
    if (readahead(fd, static_cast<off64_t>(offset + off), chunk) != 0) {
      break;
    }
  }
}

uint16_t ReadLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool EndsWith(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool StartsWith(std::string_view s, std::string_view prefix) {
  return s.size() >= prefix.size() &&
         s.compare(0, prefix.size(), prefix) == 0;
}

bool PreadExact(int fd, void* dst, size_t len, uint64_t offset) {
  uint8_t* out = static_cast<uint8_t*>(dst);
  size_t done = 0;
  while (done < len) {
    ssize_t n = pread(fd, out + done, len - done,
                      static_cast<off64_t>(offset + done));
    if (n <= 0) {
      return false;
    }
    done += static_cast<size_t>(n);
  }
  return true;
}

struct FileRange {
  uint64_t offset = 0;
  size_t len = 0;
};

struct AppElfPlan {
  int fd = -1;
  FileRange rodata{};  // PT_LOAD R (non-exec, _kDartSnapshotData)
  FileRange text{};    // PT_LOAD RX (_kDartSnapshotText)
  std::vector<FileRange> asset_ranges;
  bool has_custom_text_font = false;
};

void ParseAppElfSegments(int fd,
                         uint64_t base_off,
                         size_t max_len,
                         AppElfPlan* plan) {
  uint8_t hdr[1024];
  const size_t hdr_len = std::min<size_t>(sizeof(hdr), max_len);
  if (hdr_len < sizeof(Elf64_Ehdr) ||
      !PreadExact(fd, hdr, hdr_len, base_off)) {
    plan->rodata = {base_off, max_len};
    return;
  }
  const auto* ehdr = reinterpret_cast<const Elf64_Ehdr*>(hdr);
  if (std::memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
      ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
      ehdr->e_phentsize != sizeof(Elf64_Phdr) ||
      ehdr->e_phoff + static_cast<uint64_t>(ehdr->e_phnum) * sizeof(Elf64_Phdr) >
          hdr_len) {
    plan->rodata = {base_off, max_len};
    return;
  }
  const auto* phdrs =
      reinterpret_cast<const Elf64_Phdr*>(hdr + ehdr->e_phoff);
  for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
    if (phdrs[i].p_type != PT_LOAD || (phdrs[i].p_flags & PF_W) != 0) {
      continue;
    }
    if (phdrs[i].p_offset >= max_len || phdrs[i].p_filesz == 0) {
      continue;
    }
    const size_t seg_len = std::min<size_t>(
        static_cast<size_t>(phdrs[i].p_filesz), max_len - phdrs[i].p_offset);
    if ((phdrs[i].p_flags & PF_X) != 0) {
      if (plan->text.len == 0) {
        plan->text = {base_off + phdrs[i].p_offset, seg_len};
      }
    } else if (plan->rodata.len == 0) {
      plan->rodata = {base_off + phdrs[i].p_offset, seg_len};
    }
  }
  if (plan->rodata.len == 0 && plan->text.len == 0) {
    plan->rodata = {base_off, max_len};
  }
}

// Locates libapp.so (.rodata and .text) and hot flutter_assets inside base.apk
// (or extracted nativeLibraryDir). Caller owns plan.fd if >= 0.
AppElfPlan DiscoverAppPlan(const std::string& lib_path) {
  AppElfPlan plan{};
  constexpr size_t kMaxAppSoBytes = 16 * 1024 * 1024;
  constexpr size_t kMaxAssetBytes = 2 * 1024 * 1024;

  const size_t bang = lib_path.find("!/");
  if (bang != std::string::npos) {
    const std::string apk_path = lib_path.substr(0, bang);
    const std::string entry_path = lib_path.substr(bang + 2);
    const size_t slash = entry_path.rfind('/');
    if (slash == std::string::npos) {
      return plan;
    }
    const std::string app_entry = entry_path.substr(0, slash + 1) + "libapp.so";

    int fd = open(apk_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      return plan;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 22) {
      close(fd);
      return plan;
    }
    const uint64_t file_size = static_cast<uint64_t>(st.st_size);

    uint32_t cd_size = 0;
    uint32_t cd_offset = 0;
    bool found_eocd = false;
    // Fast path: 99.9% of APKs have a 0-byte ZIP comment (EOCD at EOF - 22).
    uint8_t eocd[22];
    if (PreadExact(fd, eocd, sizeof(eocd), file_size - 22u) &&
        ReadLe32(eocd) == 0x06054b50u && ReadLe16(eocd + 20) == 0u) {
      cd_size = ReadLe32(eocd + 12);
      cd_offset = ReadLe32(eocd + 16);
      found_eocd = true;
    } else {
      const size_t tail_len =
          static_cast<size_t>(std::min<uint64_t>(file_size, 65557u));
      std::vector<uint8_t> tail(tail_len);
      if (PreadExact(fd, tail.data(), tail_len, file_size - tail_len)) {
        for (int64_t i = static_cast<int64_t>(tail_len) - 22; i >= 0; --i) {
          if (ReadLe32(tail.data() + i) == 0x06054b50u) {
            const uint16_t comment_len = ReadLe16(tail.data() + i + 20);
            if (static_cast<size_t>(i) + 22u + comment_len == tail_len) {
              cd_size = ReadLe32(tail.data() + i + 12);
              cd_offset = ReadLe32(tail.data() + i + 16);
              found_eocd = true;
              break;
            }
          }
        }
      }
    }
    if (!found_eocd || cd_size == 0 || cd_size > 4u * 1024u * 1024u ||
        cd_offset == 0xFFFFFFFFu ||
        static_cast<uint64_t>(cd_offset) + cd_size > file_size) {
      close(fd);
      return plan;
    }

    std::vector<uint8_t> cd(cd_size);
    if (!PreadExact(fd, cd.data(), cd_size, cd_offset)) {
      close(fd);
      return plan;
    }

    FileRange app_range{};
    size_t asset_bytes = 0;
    size_t pos = 0;
    while (pos + 46u <= cd_size) {
      if (ReadLe32(cd.data() + pos) != 0x02014b50u) {
        break;
      }
      const uint16_t method = ReadLe16(cd.data() + pos + 10);
      const uint32_t comp_size = ReadLe32(cd.data() + pos + 20);
      const uint16_t name_len = ReadLe16(cd.data() + pos + 28);
      const uint16_t extra_len = ReadLe16(cd.data() + pos + 30);
      const uint16_t comment_len = ReadLe16(cd.data() + pos + 32);
      const uint32_t lfh_offset = ReadLe32(cd.data() + pos + 42);
      const size_t entry_total = 46u + name_len + extra_len + comment_len;
      if (pos + entry_total > cd_size) {
        break;
      }

      std::string_view name(reinterpret_cast<const char*>(cd.data() + pos + 46),
                            name_len);
      if (name == app_entry && method == 0u && comp_size > 0u &&
          lfh_offset != 0xFFFFFFFFu &&
          static_cast<uint64_t>(lfh_offset) + 30u <= file_size) {
        uint8_t lfh[30];
        if (PreadExact(fd, lfh, sizeof(lfh), lfh_offset) &&
            ReadLe32(lfh) == 0x04034b50u) {
          const uint16_t lfh_name_len = ReadLe16(lfh + 26);
          const uint16_t lfh_extra_len = ReadLe16(lfh + 28);
          const uint64_t data_off =
              static_cast<uint64_t>(lfh_offset) + 30u + lfh_name_len +
              lfh_extra_len;
          if (data_off + comp_size <= file_size) {
            app_range = {data_off,
                         std::min<size_t>(comp_size, kMaxAppSoBytes)};
          }
        }
      } else if (asset_bytes < kMaxAssetBytes &&
                 StartsWith(name, "assets/flutter_assets/") &&
                 name.find("NOTICES") == std::string_view::npos &&
                 (EndsWith(name, ".ttf") || EndsWith(name, ".otf") ||
                  EndsWith(name, ".json") || EndsWith(name, ".bin") ||
                  EndsWith(name, "icudtl.dat")) &&
                 comp_size > 0u && lfh_offset != 0xFFFFFFFFu) {
        const size_t span = std::min<size_t>(
            comp_size + 64u + name_len, kMaxAssetBytes - asset_bytes);
        if (static_cast<uint64_t>(lfh_offset) + span <= file_size) {
          plan.asset_ranges.push_back({lfh_offset, span});
          asset_bytes += span;
        }
        if ((EndsWith(name, ".ttf") || EndsWith(name, ".otf")) &&
            name.find("MaterialIcons") == std::string_view::npos &&
            name.find("CupertinoIcons") == std::string_view::npos) {
          plan.has_custom_text_font = true;
        }
      }
      pos += entry_total;
    }

    if (app_range.len > 0u) {
      ParseAppElfSegments(fd, app_range.offset, app_range.len, &plan);
    }
    if (plan.rodata.len > 0u || plan.text.len > 0u ||
        !plan.asset_ranges.empty()) {
      plan.fd = fd;
      return plan;
    }
    close(fd);
    return plan;
  }

  // Fallback for extractNativeLibs=true: prefetch sibling libapp.so.
  const size_t slash = lib_path.rfind('/');
  if (slash != std::string::npos) {
    const std::string app_path = lib_path.substr(0, slash + 1) + "libapp.so";
    int fd = open(app_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      struct stat st{};
      if (fstat(fd, &st) == 0 && st.st_size > 0) {
        const size_t len = std::min<size_t>(static_cast<size_t>(st.st_size),
                                            kMaxAppSoBytes);
        ParseAppElfSegments(fd, 0, len, &plan);
        plan.fd = fd;
        return plan;
      }
      close(fd);
    }
  }
  return plan;
}

void PrefetchImpellerCaches() {
  // Locate /data/user/<user_id>/<package>/cache/flutter.impeller.{vkcache,backend.cache}
  // via /proc/self/cmdline (no JNI required).
  int cmd_fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
  if (cmd_fd < 0) {
    return;
  }
  char pkg[256];
  ssize_t n = read(cmd_fd, pkg, sizeof(pkg) - 1);
  close(cmd_fd);
  if (n <= 0) {
    return;
  }
  pkg[n] = '\0';
  // Strip any ":process_suffix" from the package name.
  if (char* colon = std::strchr(pkg, ':')) {
    *colon = '\0';
  }
  if (pkg[0] == '\0' || std::strchr(pkg, '/') != nullptr) {
    return;
  }

  const unsigned int user_id = static_cast<unsigned int>(getuid()) / 100000u;
  const std::string base_dir =
      "/data/user/" + std::to_string(user_id) + "/" + pkg;
  const std::string code_cache_dir = base_dir + "/code_cache/";
  const std::string cache_dir = base_dir + "/cache/";
  constexpr size_t kMaxCacheBytes = 4 * 1024 * 1024;
  static constexpr const char* kCacheFiles[] = {
      "flutter.impeller.vkcache",
      "flutter.impeller.backend.cache",
      "flutter.impeller.f1pipelines",
      "flutter.impeller.glcache",
      "flutter_viewport_metrics_memo",
  };
  for (const char* name : kCacheFiles) {
    std::string path = code_cache_dir + name;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      path = cache_dir + name;
      fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0) {
      continue;
    }
    struct stat st{};
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
      const size_t len =
          std::min<size_t>(static_cast<size_t>(st.st_size), kMaxCacheBytes);
      TRACE_EVENT0("flutter", "PrefetchImpellerCache");
      ReadaheadFdChunked(fd, 0, len);
    }
    close(fd);
  }
}

void PrefetchSystemRoboto(bool has_custom_text_font) {
  const size_t kMaxFontBytes =
      has_custom_text_font ? (256u * 1024u) : (2u * 1024u * 1024u);
  static constexpr const char* kCandidates[] = {
      "/system/fonts/RobotoFlex-Regular.ttf",
      "/system/fonts/Roboto-Regular.ttf",
  };
  for (const char* path : kCandidates) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    struct stat st{};
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
      const size_t len =
          std::min<size_t>(static_cast<size_t>(st.st_size), kMaxFontBytes);
      TRACE_EVENT0("flutter", "PrefetchSystemRoboto");
      ReadaheadFdChunked(fd, 0, len);
      close(fd);
      return;
    }
    close(fd);
  }
}

// Lock-free cold-page-cache prefetcher launched during JNI_OnLoad.
// Uses getrusage(RUSAGE_SELF).ru_majflt (~0.5 us) to distinguish cold launches
// (ru_majflt >= 4, typically 100-300 after bindApplication + dlopen) from warm
// launches (ru_majflt == 0 -> immediate return, zero thread spawn or I/O).
// When cold, streams in exact critical-path order via 128 KiB chunks
// (bypassing Android GKI's single-call force_page_cache_ra cap):
// (1) libapp.so .rodata (ReadProgramSnapshot), (2) libflutter.so .rodata +
// hot .text, (3) libapp.so .text, (4) hot flutter_assets + system Roboto font,
// (5) libflutter.so tail .text.
extern "C" uint32_t FlutterStartupOrderfileStart();
extern "C" uint32_t FlutterStartupOrderfileEnd();

void PrefetchFlutterHotPrefixAsync(void* symbol_in_self) {
  struct rusage ru{};
  if (getrusage(RUSAGE_SELF, &ru) != 0 ||
      ru.ru_majflt < kColdPageCacheMinMajorFaults) {
    return;
  }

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
  const auto order_start =
      reinterpret_cast<uintptr_t>(&FlutterStartupOrderfileStart);
  const auto order_end =
      reinterpret_cast<uintptr_t>(&FlutterStartupOrderfileEnd);
  const bool has_valid_orderfile =
      order_end > order_start &&
      (order_end - order_start) >= 256u * 1024u &&
      (order_end - order_start) <= 8u * 1024u * 1024u;

  struct MemRange {
    uintptr_t addr = 0;
    size_t len = 0;
  };
  MemRange hot_text{};
  MemRange pre_symbol_text{};
  MemRange tail_text{};
  std::array<MemRange, 2> rodata_ranges{};
  size_t rodata_count = 0;

  constexpr size_t kHotTextBytes = 2560 * 1024;    // 2.5 MiB hot prefix
  constexpr size_t kMaxTailTextBytes = 12 * 1024 * 1024;  // cover full .text
  constexpr size_t kMaxRodataBytes = 6 * 1024 * 1024;
  constexpr size_t kEhFrameSkipBytes = 1536 * 1024;  // skip .eh_frame_hdr+.eh_frame

  // Locate .eh_frame_hdr so we skip unwinding tables (.eh_frame is ~1.2 MiB
  // immediately before .text and is never read during normal startup).
  uintptr_t eh_frame_addr = 0;
  for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
    if (phdrs[i].p_type == PT_GNU_EH_FRAME) {
      eh_frame_addr = base + phdrs[i].p_vaddr;
      break;
    }
  }

  for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
    if (phdrs[i].p_type != PT_LOAD || (phdrs[i].p_flags & PF_W) != 0) {
      continue;
    }
    const uintptr_t seg_start = base + phdrs[i].p_vaddr;
    const uintptr_t seg_end = seg_start + phdrs[i].p_memsz;
    if ((phdrs[i].p_flags & PF_X) != 0) {
      if (symbol_addr >= seg_start && symbol_addr < seg_end) {
        // Merged RX segment (default LLD layout on Android): bytes before
        // .eh_frame_hdr (or JNI_OnLoad) are .rodata (Impeller shaders, ICU/Skia
        // tables); bytes starting at JNI_OnLoad are hot .text, followed by
        // remaining .text up to seg_end.
        const long sc_ps = sysconf(_SC_PAGESIZE);
        const uintptr_t align_ps =
            sc_ps > 0 ? static_cast<uintptr_t>(sc_ps) : 4096u;
        const uintptr_t rodata_end =
            (eh_frame_addr > seg_start && eh_frame_addr < symbol_addr)
                ? (eh_frame_addr & ~(align_ps - 1))
                : symbol_addr;
        if (rodata_end > seg_start && rodata_count < rodata_ranges.size()) {
          rodata_ranges[rodata_count++] = {
              seg_start,
              std::min<size_t>(rodata_end - seg_start, kMaxRodataBytes)};
        }
        if (has_valid_orderfile && order_start >= seg_start &&
            order_end <= seg_end) {
          constexpr size_t kOrderCushionBytes = 64u * 1024u;
          const uintptr_t padded_end =
              std::min(seg_end, order_end + kOrderCushionBytes);
          hot_text = {order_start, padded_end - order_start};
          if (seg_end > padded_end) {
            tail_text = {padded_end,
                         std::min<size_t>(seg_end - padded_end,
                                          kMaxTailTextBytes)};
          }
        } else {
          if (eh_frame_addr > seg_start &&
              symbol_addr > eh_frame_addr + kEhFrameSkipBytes) {
            const uintptr_t pre_start = eh_frame_addr + kEhFrameSkipBytes;
            pre_symbol_text = {
                pre_start,
                std::min<size_t>(symbol_addr - pre_start, kMaxTailTextBytes)};
          }
          const size_t avail_text = seg_end - symbol_addr;
          hot_text = {symbol_addr, std::min<size_t>(avail_text, kHotTextBytes)};
          if (avail_text > kHotTextBytes) {
            tail_text = {symbol_addr + kHotTextBytes,
                         std::min<size_t>(avail_text - kHotTextBytes,
                                          kMaxTailTextBytes)};
          }
        }
      } else {
        hot_text = {seg_start,
                    std::min<size_t>(seg_end - seg_start, kHotTextBytes)};
        if (seg_end - seg_start > kHotTextBytes) {
          tail_text = {seg_start + kHotTextBytes,
                       std::min<size_t>(seg_end - seg_start - kHotTextBytes,
                                        kMaxTailTextBytes)};
        }
      }
    } else if (rodata_count < rodata_ranges.size()) {
      rodata_ranges[rodata_count++] = {
          seg_start, std::min<size_t>(phdrs[i].p_memsz, kMaxRodataBytes)};
    }
  }
  if (hot_text.addr == 0 || hot_text.len == 0) {
    return;
  }

  const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  std::string lib_path = dli.dli_fname ? dli.dli_fname : "";
  std::thread([hot_text, pre_symbol_text, tail_text, rodata_ranges,
               rodata_count, page_size,
               lib_path = std::move(lib_path)]() {
    prctl(PR_SET_NAME, "flutter-io-ra", 0, 0, 0);
    TRACE_EVENT0("flutter", "PrefetchColdIo");

    AppElfPlan app_plan =
        !lib_path.empty() ? DiscoverAppPlan(lib_path) : AppElfPlan{};

    // Priority 1: Impeller disk caches & viewport memo (~140 KB in code_cache/).
    PrefetchImpellerCaches();

    // Priority 2: libapp.so .rodata (_kDartSnapshotData) for ReadProgramSnapshot.
    if (app_plan.fd >= 0 && app_plan.rodata.len > 0u) {
      TRACE_EVENT0("flutter", "PrefetchLibAppRodata");
      ReadaheadFdChunked(app_plan.fd, app_plan.rodata.offset,
                         app_plan.rodata.len);
    }

    // Priority 3: libflutter.so .rodata and orderfile-bounded hot .text prefix.
    {
      TRACE_EVENT0("flutter", "PrefetchLibFlutterHot");
      for (size_t i = 0; i < rodata_count; ++i) {
        MadviseWillNeedChunked(rodata_ranges[i].addr, rodata_ranges[i].len,
                               page_size);
      }
      MadviseWillNeedChunked(hot_text.addr, hot_text.len, page_size);
    }

    // Priority 4: Hot flutter_assets (fonts/manifests) ahead of libapp.so .text
    // so AssetManagerFontStyleSet::LoadTypeface avoids cold D-state stalls.
    if (app_plan.fd >= 0 && !app_plan.asset_ranges.empty()) {
      TRACE_EVENT0("flutter", "PrefetchFlutterAssetsApk");
      std::sort(app_plan.asset_ranges.begin(), app_plan.asset_ranges.end(),
                [](const FileRange& a, const FileRange& b) {
                  return a.offset < b.offset;
                });
      for (const FileRange& r : app_plan.asset_ranges) {
        ReadaheadFdChunked(app_plan.fd, r.offset, r.len);
      }
    }

    // Priority 5: libapp.so .text (_kDartSnapshotText).
    if (app_plan.fd >= 0 && app_plan.text.len > 0u) {
      TRACE_EVENT0("flutter", "PrefetchLibAppText");
      ReadaheadFdChunked(app_plan.fd, app_plan.text.offset, app_plan.text.len);
    }
    if (app_plan.fd >= 0) {
      close(app_plan.fd);
    }

    // Priority 6: System default Roboto (256 KiB cap when app bundles a custom
    // text font; 2 MiB otherwise).
    PrefetchSystemRoboto(app_plan.has_custom_text_font);

    // Priority 7: Remaining libflutter.so .text strictly last (zero contention
    // with hot startup I/O; eliminates late D-state faults on unprofiled GPU/OS
    // paths without populating process PTEs/RSS).
    if (tail_text.len > 0 || pre_symbol_text.len > 0) {
      TRACE_EVENT0("flutter", "PrefetchLibFlutterTail");
      if (tail_text.len > 0) {
        MadviseWillNeedChunked(tail_text.addr, tail_text.len, page_size);
      }
      if (pre_symbol_text.len > 0) {
        MadviseWillNeedChunked(pre_symbol_text.addr, pre_symbol_text.len,
                               page_size);
      }
    }
  }).detach();
}

}  // namespace

// This is called by the VM when the shared library is first loaded.
// Unique non-foldable linker-ordered sentinels bracketing Band 0 + Band 1 in
// startup_arm64.orderfile (distinct volatile globals prevent --icf=all merging).
static volatile uint32_t g_orderfile_start_tag = 0x4F524453u;
static volatile uint32_t g_orderfile_end_tag = 0x4F524445u;

extern "C" __attribute__((used, noinline, visibility("hidden")))
uint32_t FlutterStartupOrderfileStart() {
  return g_orderfile_start_tag;
}

extern "C" __attribute__((used, noinline, visibility("hidden")))
uint32_t FlutterStartupOrderfileEnd() {
  return g_orderfile_end_tag;
}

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
