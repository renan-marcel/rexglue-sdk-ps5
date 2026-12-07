/**
 * @file        core/memory_prospero.cpp
 * @brief       Prospero (PS5) virtual memory & multi-view direct-memory guest arena
 *
 * Reserves the 4.5 GiB Xbox 360 guest arena outside RADV's GPU window with
 * zero up-front physical allocation (ps5_vrange_reserve), and backs committed
 * 64 KiB units on demand from direct memory (ps5platform/shm.h).
 *
 * Non-aliased guest ranges (0x00000000..0x7EFFFFFF) use ps5_vrange_commit /
 * ps5_vrange_decommit directly; aliased guest ranges (0x80<->0x90 XEX and
 * 0x100<->0x7F/0xA0/0xC0/0xE0 physical RAM) allocate ps5_shm blocks and map
 * the same physical direct_start into every registered view at fixed addresses.
 * Page protection and write-watch faults run at the console's 16 KiB kernel
 * page granularity via sceKernelMprotect / sceKernelQueryMemoryProtection.
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory.h>

#include <ps5platform/kernel.h>
#include <ps5platform/shm.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace rex::memory {

namespace {

constexpr size_t kPage = PS5_KERNEL_PAGE_SIZE;                          // 16 KiB
constexpr size_t kDirectUnit = PS5_KERNEL_DIRECT_ALIGNMENT;             // 64 KiB
constexpr size_t kMaxShmChunkUnits = (16 * 1024 * 1024) / kDirectUnit;  // 16 MiB chunks

constexpr uintptr_t AlignDown(uintptr_t value, size_t alignment) {
  return value & ~static_cast<uintptr_t>(alignment - 1);
}

int ToPs5KernelProt(PageAccess access) {
  switch (access) {
    case PageAccess::kNoAccess:
      return 0;
    case PageAccess::kReadOnly:
      return PS5_KERNEL_PROT_CPU_READ;
    case PageAccess::kReadWrite:
      return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE;
    case PageAccess::kExecuteReadOnly:
      return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_EXEC;
    case PageAccess::kExecuteReadWrite:
      return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_KERNEL_PROT_CPU_EXEC;
    default:
      return 0;
  }
}

int ToPs5ShmProt(PageAccess access) {
  switch (access) {
    case PageAccess::kNoAccess:
      return 0;
    case PageAccess::kReadOnly:
      return PS5_SHM_READ;
    case PageAccess::kReadWrite:
      return PS5_SHM_READ | PS5_SHM_WRITE;
    case PageAccess::kExecuteReadOnly:
      return PS5_SHM_READ | PS5_SHM_EXEC;
    case PageAccess::kExecuteReadWrite:
      return PS5_SHM_READ | PS5_SHM_WRITE | PS5_SHM_EXEC;
    default:
      return 0;
  }
}

PageAccess FromPs5KernelProt(uint32_t prot) {
  const bool r = (prot & PS5_KERNEL_PROT_CPU_READ) != 0;
  const bool w = (prot & PS5_KERNEL_PROT_CPU_WRITE) != 0;
  const bool x = (prot & PS5_KERNEL_PROT_CPU_EXEC) != 0;
  if (!r && !w && !x) {
    return PageAccess::kNoAccess;
  }
  if (x) {
    return w ? PageAccess::kExecuteReadWrite : PageAccess::kExecuteReadOnly;
  }
  return w ? PageAccess::kReadWrite : PageAccess::kReadOnly;
}

struct MappingView {
  uintptr_t base = 0;
  size_t length = 0;
  size_t file_offset = 0;
};

struct ShmBlock {
  size_t start_unit = 0;
  size_t unit_count = 0;
  ps5_shm shm{};
  bool live = false;
};

struct FileMapping {
  uintptr_t base = 0;
  size_t size = 0;
  std::vector<MappingView> views;
  // Per 64 KiB backing unit: -1 = uncommitted, -2 = single-view ps5_vrange_commit,
  // >= 0 = index into shm_blocks.
  std::vector<int32_t> unit_state;
  std::vector<ShmBlock> shm_blocks;
  bool live = false;
};

struct PrivateRegion {
  uintptr_t base = 0;
  size_t size = 0;
  bool live = false;
};

std::mutex g_mutex;
std::vector<FileMapping> g_mappings;
std::vector<PrivateRegion> g_private_regions;

FileMapping* FindMappingByAddress(uintptr_t addr, MappingView** out_view = nullptr) {
  for (auto& fm : g_mappings) {
    if (!fm.live) {
      continue;
    }
    for (auto& v : fm.views) {
      if (addr >= v.base && addr < v.base + v.length) {
        if (out_view) {
          *out_view = &v;
        }
        return &fm;
      }
    }
    if (addr >= fm.base && addr < fm.base + fm.size) {
      if (out_view) {
        *out_view = nullptr;
      }
      return &fm;
    }
  }
  return nullptr;
}

PrivateRegion* FindPrivateRegion(uintptr_t addr) {
  for (auto& r : g_private_regions) {
    if (r.live && addr >= r.base && addr < r.base + r.size) {
      return &r;
    }
  }
  return nullptr;
}

uint32_t ViewsMaskForUnit(const FileMapping& fm, size_t unit) {
  const size_t off = unit * kDirectUnit;
  uint32_t mask = 0;
  for (size_t i = 0; i < fm.views.size() && i < 32; ++i) {
    const auto& v = fm.views[i];
    if (off >= v.file_offset && off + kDirectUnit <= v.file_offset + v.length) {
      mask |= (1u << i);
    }
  }
  return mask;
}

void MaskUncommittedSubpages(uintptr_t unit_vaddr, size_t unit_count, uintptr_t commit_begin,
                             uintptr_t commit_end) {
  const uintptr_t block_begin = unit_vaddr;
  const uintptr_t block_end = unit_vaddr + unit_count * kDirectUnit;
  if (commit_begin > block_begin) {
    (void)sceKernelMprotect(reinterpret_cast<void*>(block_begin), commit_begin - block_begin, 0);
  }
  if (block_end > commit_end) {
    (void)sceKernelMprotect(reinterpret_cast<void*>(commit_end), block_end - commit_end, 0);
  }
}

// only_new: back the units that have no backing yet and leave them without access, touching
// neither the protection of units already backed nor the range as a whole (EnsureCommitted).
bool CommitFileMappingRange(FileMapping& fm, const MappingView& view, uintptr_t addr, size_t length,
                            PageAccess access, bool only_new = false) {
  const uintptr_t page_begin = AlignDown(addr, kPage);
  const uintptr_t page_end = rex::round_up(addr + length, kPage);
  if (page_end > view.base + view.length) {
    return false;
  }

  const size_t rel_begin = AlignDown(page_begin - view.base, kDirectUnit);
  const size_t rel_end = rex::round_up(page_end - view.base, kDirectUnit);
  const size_t u0 = (view.file_offset + rel_begin) / kDirectUnit;
  const size_t u1 = (view.file_offset + rel_end) / kDirectUnit;
  if (u1 > fm.unit_state.size()) {
    return false;
  }

  size_t u = u0;
  while (u < u1) {
    if (fm.unit_state[u] != -1) {
      ++u;
      continue;
    }

    const uint32_t mask = ViewsMaskForUnit(fm, u);
    const bool multi_view = (mask & (mask - 1)) != 0;
    size_t j = u + 1;
    if (!multi_view) {
      while (j < u1 && fm.unit_state[j] == -1) {
        const uint32_t m = ViewsMaskForUnit(fm, j);
        if ((m & (m - 1)) != 0) {
          break;
        }
        ++j;
      }
      const uintptr_t block_vaddr = view.base + (u * kDirectUnit - view.file_offset);
      const size_t block_bytes = (j - u) * kDirectUnit;
      const int rc = ps5_vrange_commit(reinterpret_cast<void*>(block_vaddr), block_bytes,
                                       PS5_SHM_READ | PS5_SHM_WRITE);
      if (rc != 0) {
        REXSYS_ERROR("memory_prospero: ps5_vrange_commit(0x{:X}, 0x{:X}) failed 0x{:08X}",
                     block_vaddr, block_bytes, uint32_t(rc));
        return false;
      }
      for (size_t k = u; k < j; ++k) {
        fm.unit_state[k] = -2;
      }
      if (only_new) {
        (void)sceKernelMprotect(reinterpret_cast<void*>(block_vaddr), block_bytes, 0);
      } else {
        MaskUncommittedSubpages(block_vaddr, j - u, page_begin, page_end);
      }
    } else {
      while (j < u1 && (j - u) < kMaxShmChunkUnits && fm.unit_state[j] == -1 &&
             ViewsMaskForUnit(fm, j) == mask) {
        ++j;
      }
      const size_t block_units = j - u;
      const size_t block_bytes = block_units * kDirectUnit;
      ShmBlock blk{};
      blk.start_unit = u;
      blk.unit_count = block_units;
      const int rc = ps5_shm_create(block_bytes, &blk.shm);
      if (rc != 0) {
        REXSYS_ERROR("memory_prospero: ps5_shm_create(0x{:X}) failed 0x{:08X}", block_bytes,
                     uint32_t(rc));
        return false;
      }
      for (size_t vi = 0; vi < fm.views.size() && vi < 32; ++vi) {
        if (!(mask & (1u << vi))) {
          continue;
        }
        const auto& target_v = fm.views[vi];
        const uintptr_t vaddr = target_v.base + (u * kDirectUnit - target_v.file_offset);
        void* mapped = nullptr;
        const int mrc = ps5_shm_map(&blk.shm, 0, block_bytes, reinterpret_cast<void*>(vaddr),
                                    PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &mapped);
        if (mrc != 0) {
          REXSYS_ERROR("memory_prospero: ps5_shm_map(view={}, 0x{:X}, 0x{:X}) failed 0x{:08X}", vi,
                       vaddr, block_bytes, uint32_t(mrc));
          for (size_t undo = 0; undo < vi; ++undo) {
            if (mask & (1u << undo)) {
              const uintptr_t uv =
                  fm.views[undo].base + (u * kDirectUnit - fm.views[undo].file_offset);
              (void)ps5_shm_unmap(reinterpret_cast<void*>(uv), block_bytes, PS5_SHM_KEEP_RESERVED);
            }
          }
          ps5_shm_destroy(&blk.shm);
          return false;
        }
      }
      blk.live = true;
      const int32_t block_idx = static_cast<int32_t>(fm.shm_blocks.size());
      fm.shm_blocks.push_back(blk);
      for (size_t k = u; k < j; ++k) {
        fm.unit_state[k] = block_idx;
      }
      const uintptr_t primary_vaddr = view.base + (u * kDirectUnit - view.file_offset);
      if (only_new) {
        (void)sceKernelMprotect(reinterpret_cast<void*>(primary_vaddr), block_bytes, 0);
      } else {
        MaskUncommittedSubpages(primary_vaddr, block_units, page_begin, page_end);
      }
    }
    u = j;
  }

  if (only_new) {
    return true;
  }
  const int prot = ToPs5KernelProt(access);
  if (sceKernelMprotect(reinterpret_cast<void*>(page_begin), page_end - page_begin, prot) != 0) {
    REXSYS_ERROR("memory_prospero: sceKernelMprotect(0x{:X}, 0x{:X}, 0x{:X}) failed", page_begin,
                 page_end - page_begin, prot);
    return false;
  }
  return true;
}

}  // namespace

size_t page_size() {
  return kPage;
}

size_t allocation_granularity() {
  return kDirectUnit;
}

bool IsWritableExecutableMemorySupported() {
  return true;
}

void* AllocFixed(void* base_address, size_t length, AllocationType allocation_type,
                 PageAccess access) {
  if (length == 0) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const bool want_reserve = allocation_type == AllocationType::kReserve ||
                            allocation_type == AllocationType::kReserveCommit;
  const bool want_commit = allocation_type == AllocationType::kCommit ||
                           allocation_type == AllocationType::kReserveCommit;

  if (base_address != nullptr) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(base_address);
    MappingView* view = nullptr;
    if (FileMapping* fm = FindMappingByAddress(addr, &view)) {
      if (!view) {
        // Inside the reserved 4.5 GiB arena hole (between guest views).
        if (want_commit) {
          if (ps5_vrange_commit(base_address, length, ToPs5ShmProt(access)) != 0) {
            return nullptr;
          }
        }
        return base_address;
      }
      if (!want_commit) {
        // kReserve inside an existing guest view: if any pages were pre-committed and the caller
        // reserves with kNoAccess (e.g. physical guard page), revoke CPU access on them.
        if (access == PageAccess::kNoAccess) {
          const uintptr_t p0 = AlignDown(addr, kPage);
          const uintptr_t p1 = rex::round_up(addr + length, kPage);
          (void)sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, 0);
        }
        return base_address;
      }
      return CommitFileMappingRange(*fm, *view, addr, length, access) ? base_address : nullptr;
    }

    if (PrivateRegion* pr = FindPrivateRegion(addr)) {
      if (addr + length > pr->base + pr->size) {
        return nullptr;
      }
      if (want_commit && ps5_vrange_commit(base_address, length, ToPs5ShmProt(access)) != 0) {
        return nullptr;
      }
      return base_address;
    }

    if (!want_reserve) {
      return nullptr;
    }
    const uintptr_t aligned_base = AlignDown(addr, kDirectUnit);
    const size_t aligned_size = rex::round_up((addr + length) - aligned_base, kDirectUnit);
    if (ps5_vrange_reserve_at(reinterpret_cast<void*>(aligned_base), aligned_size) != 0) {
      return nullptr;
    }
    if (want_commit && ps5_vrange_commit(base_address, length, ToPs5ShmProt(access)) != 0) {
      (void)ps5_vrange_release(reinterpret_cast<void*>(aligned_base), aligned_size);
      return nullptr;
    }
    g_private_regions.push_back({aligned_base, aligned_size, true});
    return base_address;
  }

  // base_address == nullptr: allocate a new private virtual range outside the GPU window.
  const size_t aligned_size = rex::round_up(length, kDirectUnit);
  void* reserved = nullptr;
  if (ps5_vrange_reserve(aligned_size, nullptr, kDirectUnit, &reserved) != 0 || !reserved) {
    return nullptr;
  }
  if (want_commit && ps5_vrange_commit(reserved, length, ToPs5ShmProt(access)) != 0) {
    (void)ps5_vrange_release(reserved, aligned_size);
    return nullptr;
  }
  g_private_regions.push_back({reinterpret_cast<uintptr_t>(reserved), aligned_size, true});
  return reserved;
}

bool EnsureCommitted(void* base_address, size_t length) {
  if (!base_address || length == 0) {
    return true;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const uintptr_t addr = reinterpret_cast<uintptr_t>(base_address);
  MappingView* view = nullptr;
  FileMapping* fm = FindMappingByAddress(addr, &view);
  if (!fm || !view) {
    // Outside the guest views (private regions, the arena hole): AllocFixed backs those itself.
    return true;
  }
  return CommitFileMappingRange(*fm, *view, addr, length, PageAccess::kNoAccess, /*only_new=*/true);
}

bool DeallocFixed(void* base_address, size_t length, DeallocationType deallocation_type) {
  if (!base_address) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const uintptr_t addr = reinterpret_cast<uintptr_t>(base_address);

  MappingView* view = nullptr;
  if (FileMapping* fm = FindMappingByAddress(addr, &view)) {
    if (length == 0) {
      return true;
    }
    const uintptr_t p0 = AlignDown(addr, kPage);
    const uintptr_t p1 = rex::round_up(addr + length, kPage);
    (void)sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, 0);

    if (view) {
      const uintptr_t u_vbegin = rex::round_up(p0, kDirectUnit);
      const uintptr_t u_vend = AlignDown(p1, kDirectUnit);
      if (u_vend > u_vbegin) {
        const size_t u0 = (view->file_offset + (u_vbegin - view->base)) / kDirectUnit;
        const size_t u1 = (view->file_offset + (u_vend - view->base)) / kDirectUnit;
        size_t u = u0;
        while (u < u1 && u < fm->unit_state.size()) {
          if (fm->unit_state[u] != -2) {
            ++u;
            continue;
          }
          size_t j = u + 1;
          while (j < u1 && j < fm->unit_state.size() && fm->unit_state[j] == -2) {
            ++j;
          }
          const uintptr_t dv = view->base + (u * kDirectUnit - view->file_offset);
          if (ps5_vrange_decommit(reinterpret_cast<void*>(dv), (j - u) * kDirectUnit) == 0) {
            for (size_t k = u; k < j; ++k) {
              fm->unit_state[k] = -1;
            }
          }
          u = j;
        }
      }
    }
    return true;
  }

  if (PrivateRegion* pr = FindPrivateRegion(addr)) {
    if (deallocation_type == DeallocationType::kRelease && addr == pr->base) {
      const bool ok = ps5_vrange_release(reinterpret_cast<void*>(pr->base), pr->size) == 0;
      pr->live = false;
      return ok;
    }
    const size_t decommit_len = length ? length : (pr->base + pr->size - addr);
    return ps5_vrange_decommit(base_address, decommit_len) == 0;
  }

  return false;
}

bool Protect(void* base_address, size_t length, PageAccess access, PageAccess* out_old_access) {
  if (out_old_access) {
    *out_old_access = PageAccess::kNoAccess;
    size_t old_len = 0;
    QueryProtect(base_address, old_len, *out_old_access);
  }
  if (!base_address || length == 0) {
    return false;
  }
  const uintptr_t p0 = AlignDown(reinterpret_cast<uintptr_t>(base_address), kPage);
  const uintptr_t p1 = rex::round_up(reinterpret_cast<uintptr_t>(base_address) + length, kPage);
  const int prot = ToPs5KernelProt(access);
  const int32_t rc = sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, prot);
  if (rc != 0) {
    REXSYS_ERROR("memory_prospero: Protect(0x{:X}, 0x{:X}, 0x{:X}) failed 0x{:08X}", p0, p1 - p0,
                 prot, uint32_t(rc));
    return false;
  }
  return true;
}

bool QueryProtect(void* base_address, size_t& length, PageAccess& access_out) {
  length = 0;
  access_out = PageAccess::kNoAccess;
  if (!base_address) {
    return false;
  }
  void* start = nullptr;
  void* end = nullptr;
  uint32_t prot = 0;
  if (sceKernelQueryMemoryProtection(base_address, &start, &end, &prot) != 0) {
    return false;
  }
  const uintptr_t addr = reinterpret_cast<uintptr_t>(base_address);
  const uintptr_t region_end = reinterpret_cast<uintptr_t>(end);
  if (region_end <= addr) {
    return false;
  }
  length = region_end - addr;
  access_out = FromPs5KernelProt(prot);
  return true;
}

FileMappingHandle CreateFileMappingHandle(const std::filesystem::path& path, size_t length,
                                          PageAccess access, bool commit) {
  (void)path;
  if (length == 0) {
    return kFileMappingHandleInvalid;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  const size_t rounded = rex::round_up(length, kDirectUnit);
  void* base = nullptr;
  const int rc = ps5_vrange_reserve(rounded, nullptr, kDirectUnit, &base);
  if (rc != 0 || !base) {
    REXSYS_ERROR("memory_prospero: ps5_vrange_reserve(0x{:X}) failed 0x{:08X}", rounded,
                 uint32_t(rc));
    return kFileMappingHandleInvalid;
  }

  FileMapping fm;
  fm.base = reinterpret_cast<uintptr_t>(base);
  fm.size = rounded;
  fm.unit_state.assign(rounded / kDirectUnit, -1);
  fm.live = true;

  if (commit) {
    if (ps5_vrange_commit(base, rounded, ToPs5ShmProt(access)) != 0) {
      (void)ps5_vrange_release(base, rounded);
      return kFileMappingHandleInvalid;
    }
    std::fill(fm.unit_state.begin(), fm.unit_state.end(), -2);
  }

  for (size_t i = 0; i < g_mappings.size(); ++i) {
    if (!g_mappings[i].live) {
      g_mappings[i] = std::move(fm);
      return static_cast<FileMappingHandle>(i + 1);
    }
  }
  g_mappings.push_back(std::move(fm));
  return static_cast<FileMappingHandle>(g_mappings.size());
}

void CloseFileMappingHandle(FileMappingHandle handle, const std::filesystem::path& path) {
  (void)path;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live) {
    return;
  }
  for (auto& blk : fm.shm_blocks) {
    if (!blk.live) {
      continue;
    }
    const size_t block_bytes = blk.unit_count * kDirectUnit;
    const size_t off = blk.start_unit * kDirectUnit;
    for (const auto& v : fm.views) {
      if (off >= v.file_offset && off + block_bytes <= v.file_offset + v.length) {
        const uintptr_t vaddr = v.base + (off - v.file_offset);
        (void)ps5_shm_unmap(reinterpret_cast<void*>(vaddr), block_bytes, PS5_SHM_KEEP_RESERVED);
      }
    }
    ps5_shm_destroy(&blk.shm);
    blk.live = false;
  }
  (void)ps5_vrange_release(reinterpret_cast<void*>(fm.base), fm.size);
  fm.views.clear();
  fm.shm_blocks.clear();
  fm.unit_state.clear();
  fm.live = false;
}

void* MapFileView(FileMappingHandle handle, void* base_address, size_t length, PageAccess access,
                  size_t file_offset) {
  (void)access;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return nullptr;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live || file_offset % kDirectUnit != 0) {
    return nullptr;
  }
  if (base_address == nullptr && length == 0) {
    return reinterpret_cast<void*>(fm.base + file_offset);
  }
  if (length == 0 || file_offset + length > fm.size) {
    return nullptr;
  }

  uintptr_t view_base =
      base_address ? reinterpret_cast<uintptr_t>(base_address) : (fm.base + file_offset);
  if (view_base < fm.base || view_base + length > fm.base + fm.size) {
    return nullptr;
  }

  fm.views.push_back({view_base, length, file_offset});
  return reinterpret_cast<void*>(view_base);
}

bool UnmapFileView(FileMappingHandle handle, void* base_address, size_t length) {
  (void)length;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return false;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live) {
    return false;
  }
  const uintptr_t target = reinterpret_cast<uintptr_t>(base_address);
  fm.views.erase(std::remove_if(fm.views.begin(), fm.views.end(),
                                [target](const MappingView& v) { return v.base == target; }),
                 fm.views.end());
  return true;
}

}  // namespace rex::memory
