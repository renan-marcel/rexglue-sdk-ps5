/**
 * @file        base/memory_prospero.cpp
 * @brief       PS5 (Prospero) virtual memory and the multi-view direct-memory guest arena.
 *
 * The 4.5 GiB guest arena is reserved outside the GPU window with ps5_vrange_reserve and costs
 * nothing until a 64 KiB unit is committed. Units are backed from direct memory on demand.
 *
 * Guest ranges that are not aliased (0x00000000..0x7EFFFFFF) use ps5_vrange_commit and
 * ps5_vrange_decommit directly. Aliased ranges (the 0x80/0x90 XEX views and the 0x100/0x7F/0xA0/
 * 0xC0/0xE0 physical RAM views) allocate a ps5_shm block and map the same physical memory into
 * every registered view at a fixed address. Page protection and write-watch faults run at the
 * console's 16 KiB kernel page granularity through sceKernelMprotect and
 * sceKernelQueryMemoryProtection.
 */

#include <rex/platform.h>
#if REX_PLATFORM_PROSPERO

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#include <ps5platform/kernel.h>
#include <ps5platform/shm.h>

#include <rex/logging/log_category.h>
#include <rex/math.h>
#include <rex/memory/virtual_memory.h>

namespace rex::memory {

namespace {

constexpr size_t kPage = PS5_KERNEL_PAGE_SIZE;                          // 16 KiB
constexpr size_t kUnit = PS5_KERNEL_DIRECT_ALIGNMENT;                   // 64 KiB backing unit
constexpr size_t kMaxShmBlockUnits = (16 * 1024 * 1024) / kUnit;       // 16 MiB shm blocks

// unit_state values. Non-negative values index FileMapping::shm_blocks.
constexpr int32_t kUnitUncommitted = -1;
constexpr int32_t kUnitSingleView = -2;  // committed with a plain ps5_vrange_commit

constexpr size_t kMaxViews = 32;  // one bit per view in the shm view masks

constexpr uintptr_t AlignDown(uintptr_t value, size_t alignment) {
  return value & ~static_cast<uintptr_t>(alignment - 1);
}

constexpr uintptr_t AlignUp(uintptr_t value, size_t alignment) {
  return rex::RoundUp(value, alignment);
}

int ToKernelProt(PageAccess access) {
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
  }
  return 0;
}

int ToShmProt(PageAccess access) {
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
  }
  return 0;
}

PageAccess FromKernelProt(uint32_t prot) {
  const bool read = (prot & PS5_KERNEL_PROT_CPU_READ) != 0;
  const bool write = (prot & PS5_KERNEL_PROT_CPU_WRITE) != 0;
  const bool exec = (prot & PS5_KERNEL_PROT_CPU_EXEC) != 0;
  if (!read && !write && !exec) {
    return PageAccess::kNoAccess;
  }
  if (exec) {
    return write ? PageAccess::kExecuteReadWrite : PageAccess::kExecuteReadOnly;
  }
  return write ? PageAccess::kReadWrite : PageAccess::kReadOnly;
}

// A window of a file mapping at a host address. Several views may cover the same file offset.
struct MappingView {
  uintptr_t base = 0;
  size_t length = 0;
  size_t file_offset = 0;
};

// One ps5_shm block, shared by every view that covers its units.
struct ShmBlock {
  size_t start_unit = 0;
  size_t unit_count = 0;
  ps5_shm shm{};
  bool live = false;
};

// A shared memory object: a reserved range of host address space backed per 64 KiB unit.
struct FileMapping {
  uintptr_t base = 0;
  size_t size = 0;
  std::vector<MappingView> views;
  std::vector<int32_t> unit_state;  // one entry per unit, see kUnit* above
  std::vector<ShmBlock> shm_blocks;
  bool live = false;
};

// A range reserved on its own, outside any file mapping.
struct PrivateRegion {
  uintptr_t base = 0;
  size_t size = 0;
  bool live = false;
};

std::mutex g_mutex;
std::vector<FileMapping> g_mappings;  // handle N is g_mappings[N - 1]
std::vector<PrivateRegion> g_private_regions;

FileMapping* FindMappingByAddress(uintptr_t addr, MappingView** out_view = nullptr) {
  for (auto& fm : g_mappings) {
    if (!fm.live) {
      continue;
    }
    for (auto& view : fm.views) {
      if (addr >= view.base && addr < view.base + view.length) {
        if (out_view) {
          *out_view = &view;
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
  for (auto& region : g_private_regions) {
    if (region.live && addr >= region.base && addr < region.base + region.size) {
      return &region;
    }
  }
  return nullptr;
}

// Bit i is set when view i covers the whole unit.
uint32_t ViewsMaskForUnit(const FileMapping& fm, size_t unit) {
  const size_t offset = unit * kUnit;
  uint32_t mask = 0;
  for (size_t i = 0; i < fm.views.size() && i < kMaxViews; ++i) {
    const auto& view = fm.views[i];
    if (offset >= view.file_offset && offset + kUnit <= view.file_offset + view.length) {
      mask |= (1u << i);
    }
  }
  return mask;
}

bool IsSingleView(uint32_t mask) {
  return (mask & (mask - 1)) == 0;
}

// Makes the parts of a freshly committed block outside [commit_begin, commit_end) inaccessible,
// so only the pages the caller asked for are visible.
void MaskUncommittedSubpages(uintptr_t block_begin_addr, size_t unit_count, uintptr_t commit_begin,
                             uintptr_t commit_end) {
  const uintptr_t block_end = block_begin_addr + unit_count * kUnit;
  if (commit_begin > block_begin_addr) {
    (void)sceKernelMprotect(reinterpret_cast<void*>(block_begin_addr),
                            commit_begin - block_begin_addr, 0);
  }
  if (block_end > commit_end) {
    (void)sceKernelMprotect(reinterpret_cast<void*>(commit_end), block_end - commit_end, 0);
  }
}

// Backs the units covering [addr, addr + length) inside one view, then sets their protection.
// With only_new, the units already backed keep their protection, and the new ones stay
// inaccessible until the caller commits them.
bool CommitFileMappingRange(FileMapping& fm, const MappingView& view, uintptr_t addr, size_t length,
                            PageAccess access, bool only_new = false) {
  const uintptr_t page_begin = AlignDown(addr, kPage);
  const uintptr_t page_end = AlignUp(addr + length, kPage);
  if (page_end > view.base + view.length) {
    return false;
  }

  const size_t rel_begin = AlignDown(page_begin - view.base, kUnit);
  const size_t rel_end = AlignUp(page_end - view.base, kUnit);
  const size_t first = (view.file_offset + rel_begin) / kUnit;
  const size_t last = (view.file_offset + rel_end) / kUnit;
  if (last > fm.unit_state.size()) {
    return false;
  }

  size_t unit = first;
  while (unit < last) {
    if (fm.unit_state[unit] != kUnitUncommitted) {
      ++unit;
      continue;
    }

    const uint32_t mask = ViewsMaskForUnit(fm, unit);
    size_t end = unit + 1;
    if (IsSingleView(mask)) {
      // Extend the run over neighbouring single-view units so they take one commit call.
      while (end < last && fm.unit_state[end] == kUnitUncommitted &&
             IsSingleView(ViewsMaskForUnit(fm, end))) {
        ++end;
      }
      const uintptr_t block_addr = view.base + (unit * kUnit - view.file_offset);
      const size_t block_bytes = (end - unit) * kUnit;
      const int rc = ps5_vrange_commit(reinterpret_cast<void*>(block_addr), block_bytes,
                                       PS5_SHM_READ | PS5_SHM_WRITE);
      if (rc != 0) {
        REXSYS_ERROR("PS5 memory: ps5_vrange_commit(0x{:X}, 0x{:X}) failed 0x{:08X}", block_addr,
                     block_bytes, static_cast<uint32_t>(rc));
        return false;
      }
      for (size_t k = unit; k < end; ++k) {
        fm.unit_state[k] = kUnitSingleView;
      }
      if (only_new) {
        (void)sceKernelMprotect(reinterpret_cast<void*>(block_addr), block_bytes, 0);
      } else {
        MaskUncommittedSubpages(block_addr, end - unit, page_begin, page_end);
      }
    } else {
      // Units seen by several views share one shm block, mapped into each of those views.
      while (end < last && (end - unit) < kMaxShmBlockUnits &&
             fm.unit_state[end] == kUnitUncommitted && ViewsMaskForUnit(fm, end) == mask) {
        ++end;
      }
      const size_t block_units = end - unit;
      const size_t block_bytes = block_units * kUnit;

      ShmBlock block{};
      block.start_unit = unit;
      block.unit_count = block_units;
      const int rc = ps5_shm_create(block_bytes, &block.shm);
      if (rc != 0) {
        REXSYS_ERROR("PS5 memory: ps5_shm_create(0x{:X}) failed 0x{:08X}", block_bytes,
                     static_cast<uint32_t>(rc));
        return false;
      }

      size_t mapped_views = 0;
      bool ok = true;
      for (size_t vi = 0; vi < fm.views.size() && vi < kMaxViews; ++vi) {
        if (!(mask & (1u << vi))) {
          continue;
        }
        const auto& target = fm.views[vi];
        const uintptr_t vaddr = target.base + (unit * kUnit - target.file_offset);
        void* mapped = nullptr;
        const int mrc = ps5_shm_map(&block.shm, 0, block_bytes, reinterpret_cast<void*>(vaddr),
                                    PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &mapped);
        if (mrc != 0) {
          REXSYS_ERROR("PS5 memory: ps5_shm_map(view={}, 0x{:X}, 0x{:X}) failed 0x{:08X}", vi,
                       vaddr, block_bytes, static_cast<uint32_t>(mrc));
          ok = false;
          break;
        }
        ++mapped_views;
      }
      if (!ok) {
        // Undo the views that were mapped, then drop the block.
        for (size_t vi = 0, done = 0; vi < fm.views.size() && done < mapped_views; ++vi) {
          if (!(mask & (1u << vi))) {
            continue;
          }
          const uintptr_t vaddr = fm.views[vi].base + (unit * kUnit - fm.views[vi].file_offset);
          (void)ps5_shm_unmap(reinterpret_cast<void*>(vaddr), block_bytes, PS5_SHM_KEEP_RESERVED);
          ++done;
        }
        ps5_shm_destroy(&block.shm);
        return false;
      }

      block.live = true;
      const auto block_index = static_cast<int32_t>(fm.shm_blocks.size());
      fm.shm_blocks.push_back(block);
      for (size_t k = unit; k < end; ++k) {
        fm.unit_state[k] = block_index;
      }
      const uintptr_t primary = view.base + (unit * kUnit - view.file_offset);
      if (only_new) {
        (void)sceKernelMprotect(reinterpret_cast<void*>(primary), block_bytes, 0);
      } else {
        MaskUncommittedSubpages(primary, block_units, page_begin, page_end);
      }
    }
    unit = end;
  }

  if (only_new) {
    return true;
  }
  const int prot = ToKernelProt(access);
  if (sceKernelMprotect(reinterpret_cast<void*>(page_begin), page_end - page_begin, prot) != 0) {
    REXSYS_ERROR("PS5 memory: sceKernelMprotect(0x{:X}, 0x{:X}, 0x{:X}) failed", page_begin,
                 page_end - page_begin, prot);
    return false;
  }
  return true;
}

}  // namespace

size_t GetPageSize() {
  return kPage;
}

size_t GetAllocationGranularity() {
  return kUnit;
}

bool IsWritableExecutableMemorySupported() {
  return true;
}

void* AllocFixed(void* base_address, size_t length, AllocationType allocation_type,
                 PageAccess access) {
  if (length == 0) {
    return nullptr;
  }
  std::lock_guard lock(g_mutex);
  const bool want_reserve = allocation_type == AllocationType::kReserve ||
                            allocation_type == AllocationType::kReserveCommit;
  const bool want_commit = allocation_type == AllocationType::kCommit ||
                           allocation_type == AllocationType::kReserveCommit;

  if (base_address != nullptr) {
    const auto addr = reinterpret_cast<uintptr_t>(base_address);
    MappingView* view = nullptr;
    if (FileMapping* fm = FindMappingByAddress(addr, &view)) {
      if (!view) {
        // Inside the arena hole between guest views: back it directly.
        if (want_commit && ps5_vrange_commit(base_address, length, ToShmProt(access)) != 0) {
          return nullptr;
        }
        return base_address;
      }
      if (!want_commit) {
        // Reserving inside a guest view with no access (a guard page) revokes CPU access on any
        // pages that were already backed.
        if (access == PageAccess::kNoAccess) {
          const uintptr_t p0 = AlignDown(addr, kPage);
          const uintptr_t p1 = AlignUp(addr + length, kPage);
          (void)sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, 0);
        }
        return base_address;
      }
      return CommitFileMappingRange(*fm, *view, addr, length, access) ? base_address : nullptr;
    }

    if (PrivateRegion* region = FindPrivateRegion(addr)) {
      if (addr + length > region->base + region->size) {
        return nullptr;
      }
      if (want_commit && ps5_vrange_commit(base_address, length, ToShmProt(access)) != 0) {
        return nullptr;
      }
      return base_address;
    }

    if (!want_reserve) {
      return nullptr;
    }
    const uintptr_t aligned_base = AlignDown(addr, kUnit);
    const size_t aligned_size = AlignUp((addr + length) - aligned_base, kUnit);
    if (ps5_vrange_reserve_at(reinterpret_cast<void*>(aligned_base), aligned_size) != 0) {
      return nullptr;
    }
    if (want_commit && ps5_vrange_commit(base_address, length, ToShmProt(access)) != 0) {
      (void)ps5_vrange_release(reinterpret_cast<void*>(aligned_base), aligned_size);
      return nullptr;
    }
    g_private_regions.push_back({aligned_base, aligned_size, true});
    return base_address;
  }

  // No address requested: reserve a new private range outside the GPU window.
  const size_t aligned_size = AlignUp(length, kUnit);
  void* reserved = nullptr;
  if (ps5_vrange_reserve(aligned_size, nullptr, kUnit, &reserved) != 0 || !reserved) {
    return nullptr;
  }
  if (want_commit && ps5_vrange_commit(reserved, length, ToShmProt(access)) != 0) {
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
  std::lock_guard lock(g_mutex);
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
  std::lock_guard lock(g_mutex);
  const auto addr = reinterpret_cast<uintptr_t>(base_address);

  MappingView* view = nullptr;
  if (FileMapping* fm = FindMappingByAddress(addr, &view)) {
    if (length == 0) {
      return true;
    }
    const uintptr_t p0 = AlignDown(addr, kPage);
    const uintptr_t p1 = AlignUp(addr + length, kPage);
    (void)sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, 0);

    if (view) {
      // Give back the single-view units that lie wholly inside the range.
      const uintptr_t unit_begin = AlignUp(p0, kUnit);
      const uintptr_t unit_end = AlignDown(p1, kUnit);
      if (unit_end > unit_begin) {
        const size_t first = (view->file_offset + (unit_begin - view->base)) / kUnit;
        const size_t last = (view->file_offset + (unit_end - view->base)) / kUnit;
        size_t unit = first;
        while (unit < last && unit < fm->unit_state.size()) {
          if (fm->unit_state[unit] != kUnitSingleView) {
            ++unit;
            continue;
          }
          size_t end = unit + 1;
          while (end < last && end < fm->unit_state.size() &&
                 fm->unit_state[end] == kUnitSingleView) {
            ++end;
          }
          const uintptr_t block_addr = view->base + (unit * kUnit - view->file_offset);
          if (ps5_vrange_decommit(reinterpret_cast<void*>(block_addr), (end - unit) * kUnit) ==
              0) {
            for (size_t k = unit; k < end; ++k) {
              fm->unit_state[k] = kUnitUncommitted;
            }
          }
          unit = end;
        }
      }
    }
    return true;
  }

  if (PrivateRegion* region = FindPrivateRegion(addr)) {
    if (deallocation_type == DeallocationType::kRelease && addr == region->base) {
      const bool ok = ps5_vrange_release(reinterpret_cast<void*>(region->base), region->size) == 0;
      region->live = false;
      return ok;
    }
    const size_t decommit_length = length ? length : (region->base + region->size - addr);
    return ps5_vrange_decommit(base_address, decommit_length) == 0;
  }

  return false;
}

bool Protect(void* base_address, size_t length, PageAccess access, PageAccess* out_old_access) {
  if (out_old_access) {
    size_t old_length = 0;
    if (!QueryProtect(base_address, old_length, *out_old_access)) {
      *out_old_access = PageAccess::kNoAccess;
    }
  }
  if (!base_address || length == 0) {
    return false;
  }
  const auto begin = reinterpret_cast<uintptr_t>(base_address);
  const uintptr_t p0 = AlignDown(begin, kPage);
  const uintptr_t p1 = AlignUp(begin + length, kPage);
  const int prot = ToKernelProt(access);
  const int32_t rc = sceKernelMprotect(reinterpret_cast<void*>(p0), p1 - p0, prot);
  if (rc != 0) {
    REXSYS_ERROR("PS5 memory: Protect(0x{:X}, 0x{:X}, 0x{:X}) failed 0x{:08X}", p0, p1 - p0, prot,
                 static_cast<uint32_t>(rc));
    return false;
  }
  return true;
}

bool QueryProtect(void* base_address, size_t& length, PageAccess& out_access) {
  length = 0;
  out_access = PageAccess::kNoAccess;
  if (!base_address) {
    return false;
  }
  void* start = nullptr;
  void* end = nullptr;
  uint32_t prot = 0;
  if (sceKernelQueryMemoryProtection(base_address, &start, &end, &prot) != 0) {
    return false;
  }
  const auto addr = reinterpret_cast<uintptr_t>(base_address);
  const auto region_end = reinterpret_cast<uintptr_t>(end);
  if (region_end <= addr) {
    return false;
  }
  length = region_end - addr;
  out_access = FromKernelProt(prot);
  return true;
}

FileMappingHandle CreateFileMappingHandle(const std::filesystem::path& path, size_t length,
                                          PageAccess access, bool commit) {
  (void)path;  // The PS5 has no named shared memory objects; the handle alone identifies it.
  if (length == 0) {
    return kFileMappingHandleInvalid;
  }
  std::lock_guard lock(g_mutex);
  const size_t rounded = AlignUp(length, kUnit);
  void* base = nullptr;
  const int rc = ps5_vrange_reserve(rounded, nullptr, kUnit, &base);
  if (rc != 0 || !base) {
    REXSYS_ERROR("PS5 memory: ps5_vrange_reserve(0x{:X}) failed 0x{:08X}", rounded,
                 static_cast<uint32_t>(rc));
    return kFileMappingHandleInvalid;
  }

  FileMapping fm;
  fm.base = reinterpret_cast<uintptr_t>(base);
  fm.size = rounded;
  fm.unit_state.assign(rounded / kUnit, kUnitUncommitted);
  fm.live = true;

  if (commit) {
    if (ps5_vrange_commit(base, rounded, ToShmProt(access)) != 0) {
      (void)ps5_vrange_release(base, rounded);
      return kFileMappingHandleInvalid;
    }
    std::fill(fm.unit_state.begin(), fm.unit_state.end(), kUnitSingleView);
  }

  // Reuse a closed slot before growing the table, so handles stay small.
  for (size_t i = 0; i < g_mappings.size(); ++i) {
    if (!g_mappings[i].live) {
      g_mappings[i] = std::move(fm);
      return static_cast<FileMappingHandle>(i + 1);
    }
  }
  g_mappings.push_back(std::move(fm));
  return static_cast<FileMappingHandle>(g_mappings.size());
}

std::filesystem::path CreateFileMappingName(std::string_view prefix) {
  // prefix, process ID, underscore, then a per-process counter in hex. The same shape as the
  // POSIX names, so RemoveStaleFileMappings can recognise them.
  static std::atomic<uint32_t> counter{0};
  char suffix[32];
  std::snprintf(suffix, sizeof(suffix), "%d_%08x", static_cast<int>(getpid()),
                counter.fetch_add(1, std::memory_order_relaxed));
  return std::filesystem::path(std::string(prefix) + suffix);
}

void RemoveStaleFileMappings([[maybe_unused]] std::string_view prefix) {
  // Nothing is left behind across runs on the PS5: its direct memory is released with the title.
}

void CloseFileMappingHandle(FileMappingHandle handle, const std::filesystem::path& path) {
  (void)path;
  std::lock_guard lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live) {
    return;
  }
  for (auto& block : fm.shm_blocks) {
    if (!block.live) {
      continue;
    }
    const size_t block_bytes = block.unit_count * kUnit;
    const size_t offset = block.start_unit * kUnit;
    for (const auto& view : fm.views) {
      if (offset >= view.file_offset && offset + block_bytes <= view.file_offset + view.length) {
        const uintptr_t vaddr = view.base + (offset - view.file_offset);
        (void)ps5_shm_unmap(reinterpret_cast<void*>(vaddr), block_bytes, PS5_SHM_KEEP_RESERVED);
      }
    }
    ps5_shm_destroy(&block.shm);
    block.live = false;
  }
  (void)ps5_vrange_release(reinterpret_cast<void*>(fm.base), fm.size);
  fm.views.clear();
  fm.shm_blocks.clear();
  fm.unit_state.clear();
  fm.live = false;
}

void* MapFileView(FileMappingHandle handle, void* base_address, size_t length,
                  PageAccess access, size_t file_offset) {
  (void)access;  // Access is applied when units are committed, not when a view is added.
  std::lock_guard lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return nullptr;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live || file_offset % kUnit != 0) {
    return nullptr;
  }
  if (base_address == nullptr && length == 0) {
    return reinterpret_cast<void*>(fm.base + file_offset);
  }
  if (length == 0 || file_offset + length > fm.size) {
    return nullptr;
  }

  const uintptr_t view_base =
      base_address ? reinterpret_cast<uintptr_t>(base_address) : (fm.base + file_offset);
  // Compare against the remaining space so a huge length cannot wrap past the end.
  if (view_base < fm.base || view_base - fm.base > fm.size || length > fm.size - (view_base - fm.base)) {
    return nullptr;
  }

  fm.views.push_back({view_base, length, file_offset});
  return reinterpret_cast<void*>(view_base);
}

bool UnmapFileView(FileMappingHandle handle, void* base_address, size_t length) {
  (void)length;
  std::lock_guard lock(g_mutex);
  if (handle <= 0 || static_cast<size_t>(handle) > g_mappings.size()) {
    return false;
  }
  FileMapping& fm = g_mappings[static_cast<size_t>(handle - 1)];
  if (!fm.live) {
    return false;
  }
  const auto target = reinterpret_cast<uintptr_t>(base_address);
  fm.views.erase(std::remove_if(fm.views.begin(), fm.views.end(),
                                [target](const MappingView& view) { return view.base == target; }),
                 fm.views.end());
  return true;
}

}  // namespace rex::memory

#endif  // REX_PLATFORM_PROSPERO
