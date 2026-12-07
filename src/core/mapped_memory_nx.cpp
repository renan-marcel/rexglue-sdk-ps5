/**
 * @file        core/mapped_memory_nx.cpp
 * @brief       Horizon (NX) read-only file mapping: reserved region + explicit Prefetch (N2)
 *
 * Horizon has no file mmap and cannot resume from a fault, so a mapping is a reserved
 * nn::os address region the size of the file; Prefetch(offset, length) commits the 256 KB
 * chunks covering the range (AllocateMemoryPages) and fills them with nn::fs::ReadFile.
 * Every reader of data() on NX calls Prefetch first (disc_image_* NX branches).
 * Resident chunks stay resident (no eviction yet: memory grows with the bytes the game reads;
 * N2 NOTES "not done").  Only Mode::kRead is supported; kReadWrite returns nullptr.
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_NX, "This file is Horizon-only");

#include <rex/memory/mapped_memory.h>

#include <nn/fs.h>
#include <nn/os/os_VirtualAddressMemoryApi.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

namespace rex::memory {

namespace {
constexpr size_t kChunk = 256 * 1024;

class NxMappedMemory final : public MappedMemory {
 public:
  NxMappedMemory(nn::fs::FileHandle h, uintptr_t region, size_t region_size, size_t file_size,
                 size_t offset, size_t length)
      : MappedMemory(reinterpret_cast<void*>(region), length),
        handle_(h), region_(region), region_size_(region_size), file_size_(file_size),
        offset_(offset), resident_((region_size + kChunk - 1) / kChunk, 0) {}

  ~NxMappedMemory() override { Close(); }

  void Close(uint64_t) override { Close(); }

  bool Prefetch(size_t offset, size_t length) override {
    if (!region_) return false;
    if (length == 0) return true;
    if (offset + length > size_) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    size_t c0 = offset / kChunk, c1 = (offset + length + kChunk - 1) / kChunk;
    for (size_t c = c0; c < c1; ++c) {
      if (resident_[c]) continue;
      const uintptr_t at = region_ + c * kChunk;
      const size_t clen = std::min(kChunk, region_size_ - c * kChunk);
      nn::Result r = nn::os::AllocateMemoryPages(at, clen);
      if (r.IsFailure()) {
        std::fprintf(stderr, "mapped_memory_nx: AllocateMemoryPages failed 0x%08x\n",
                     r.GetInnerValueForDebug());
        return false;
      }
      const size_t foff = offset_ + c * kChunk;
      const size_t want = foff < file_size_ ? std::min(clen, file_size_ - foff) : 0;
      size_t got = 0;
      if (want) {
        r = nn::fs::ReadFile(&got, handle_, int64_t(foff), reinterpret_cast<void*>(at), want);
        if (r.IsFailure() || got != want) {
          std::fprintf(stderr, "mapped_memory_nx: ReadFile(0x%zx, 0x%zx) failed 0x%08x got 0x%zx\n",
                       foff, want, r.GetInnerValueForDebug(), got);
          nn::os::FreeMemoryPages(at, clen);
          return false;
        }
      }
      resident_[c] = 1;
      resident_bytes_ += clen;
    }
    return true;
  }

 private:
  void Close() {
    if (!region_) return;
    for (size_t c = 0; c < resident_.size(); ++c) {
      if (resident_[c]) {
        nn::os::FreeMemoryPages(region_ + c * kChunk, std::min(kChunk, region_size_ - c * kChunk));
      }
    }
    nn::os::FreeAddressRegion(region_);
    nn::fs::CloseFile(handle_);
    region_ = 0;
    data_ = nullptr;
  }

  nn::fs::FileHandle handle_;
  uintptr_t region_;
  size_t region_size_;
  size_t file_size_;
  size_t offset_;
  std::vector<uint8_t> resident_;
  size_t resident_bytes_ = 0;
  std::mutex mutex_;
};
}  // namespace

std::unique_ptr<MappedMemory> MappedMemory::Open(const std::filesystem::path& path, Mode mode,
                                                 size_t offset, size_t length) {
  if (mode != Mode::kRead) {
    std::fprintf(stderr, "mapped_memory_nx: read-write mapping unsupported (%s)\n", path.c_str());
    return nullptr;
  }
  nn::fs::FileHandle h;
  if (nn::fs::OpenFile(&h, path.c_str(), nn::fs::OpenMode_Read).IsFailure()) {
    return nullptr;
  }
  int64_t fsize = 0;
  if (nn::fs::GetFileSize(&fsize, h).IsFailure() || size_t(fsize) < offset) {
    nn::fs::CloseFile(h);
    return nullptr;
  }
  const size_t len = length ? std::min(length, size_t(fsize) - offset) : size_t(fsize) - offset;
  const size_t region_size = std::max<size_t>((len + kChunk - 1) / kChunk * kChunk, kChunk);
  uintptr_t region = 0;
  nn::Result r = nn::os::AllocateAddressRegion(&region, region_size);
  if (r.IsFailure()) {
    std::fprintf(stderr, "mapped_memory_nx: AllocateAddressRegion(0x%zx) failed 0x%08x\n",
                 region_size, r.GetInnerValueForDebug());
    nn::fs::CloseFile(h);
    return nullptr;
  }
  return std::unique_ptr<MappedMemory>(
      new NxMappedMemory(h, region, region_size, size_t(fsize), offset, len));
}

std::unique_ptr<ChunkedMappedMemoryWriter> ChunkedMappedMemoryWriter::Open(
    const std::filesystem::path& path, size_t chunk_size, bool low_address_space) {
  (void)path;
  (void)chunk_size;
  (void)low_address_space;
  return nullptr;
}

}  // namespace rex::memory
