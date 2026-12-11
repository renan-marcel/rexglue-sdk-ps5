/**
 * @file        core/mapped_memory_prospero.cpp
 * @brief       Prospero (PS5) direct-memory-backed MappedMemory
 *
 * Avoids POSIX file mmap (which either fails on title filesystems or charges
 * the title's small flexible-memory budget). Instead, reserves a virtual range
 * via ps5_vrange_reserve and populates 256 KiB direct-memory chunks with pread.
 * Small mappings (<= 64 MiB) and read-write mappings are populated eagerly on
 * Open(); multi-gigabyte ISOs stay sparse and populate chunks on Prefetch().
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/memory/mapped_memory.h>
#include <rex/perf/frame_trace.h>

#include <ps5platform/shm.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

namespace rex::memory {

namespace {

constexpr size_t kChunk = 256 * 1024;
constexpr size_t kEagerThreshold = 64 * 1024 * 1024;

class ProsperoMappedMemory final : public MappedMemory {
 public:
  ProsperoMappedMemory(int fd, Mode mode, uintptr_t region, size_t region_size, size_t file_size,
                       size_t offset, size_t length)
      : MappedMemory(reinterpret_cast<void*>(region), length),
        fd_(fd),
        mode_(mode),
        region_(region),
        region_size_(region_size),
        file_size_(file_size),
        offset_(offset),
        resident_((region_size + kChunk - 1) / kChunk, 0) {}

  ~ProsperoMappedMemory() override { Close(0); }

  void Flush() override {
    std::lock_guard<std::mutex> lock(mutex_);
    FlushLocked();
  }

  void Close(uint64_t truncate_size) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fd_ >= 0 && mode_ == Mode::kReadWrite) {
      FlushLocked();
      if (truncate_size) {
        (void)ftruncate(fd_, static_cast<off_t>(truncate_size));
      }
    }
    if (region_) {
      (void)ps5_vrange_release(reinterpret_cast<void*>(region_), region_size_);
      region_ = 0;
      data_ = nullptr;
    }
    if (fd_ >= 0) {
      close(fd_);
      fd_ = -1;
    }
  }

  bool Prefetch(size_t offset, size_t length) override {
    if (!region_) {
      return false;
    }
    if (length == 0) {
      return true;
    }
    if (offset + length > size_) {
      return false;
    }
    // Frame trace: time spent waiting for the mutex (another thread prefetching), then the reads.
    std::unique_lock<std::mutex> lock;
    {
      rex::perf::frame_trace::ScopedEvent lock_event(rex::perf::frame_trace::kMutexWait);
      lock = std::unique_lock<std::mutex>(mutex_);
    }
    rex::perf::frame_trace::ScopedEvent read_event(rex::perf::frame_trace::kStreamRead);
    const size_t c0 = offset / kChunk;
    const size_t c1 = (offset + length + kChunk - 1) / kChunk;
    const int prot = (mode_ == Mode::kReadWrite) ? (PS5_SHM_READ | PS5_SHM_WRITE) : PS5_SHM_READ;
    for (size_t c = c0; c < c1; ++c) {
      if (resident_[c]) {
        continue;
      }
      const uintptr_t at = region_ + c * kChunk;
      const size_t clen = std::min(kChunk, region_size_ - c * kChunk);
      const int rc =
          ps5_vrange_commit(reinterpret_cast<void*>(at), clen, PS5_SHM_READ | PS5_SHM_WRITE);
      if (rc != 0) {
        std::fprintf(stderr, "mapped_memory_prospero: ps5_vrange_commit failed 0x%08x\n",
                     unsigned(rc));
        return false;
      }
      const size_t foff = offset_ + c * kChunk;
      const size_t want = foff < file_size_ ? std::min(clen, file_size_ - foff) : 0;
      size_t done = 0;
      while (done < want) {
        const ssize_t got = pread(fd_, reinterpret_cast<uint8_t*>(at) + done, want - done,
                                  static_cast<off_t>(foff + done));
        if (got <= 0) {
          std::fprintf(stderr, "mapped_memory_prospero: pread(0x%zx, 0x%zx) failed\n", foff + done,
                       want - done);
          (void)ps5_vrange_decommit(reinterpret_cast<void*>(at), clen);
          return false;
        }
        done += static_cast<size_t>(got);
        read_event.AddValue(static_cast<uint64_t>(got));
      }
      if (prot != (PS5_SHM_READ | PS5_SHM_WRITE)) {
        (void)ps5_vrange_commit(reinterpret_cast<void*>(at), clen, prot);
      }
      resident_[c] = 1;
    }
    return true;
  }

 private:
  void FlushLocked() {
    if (fd_ < 0 || !region_ || mode_ != Mode::kReadWrite) {
      return;
    }
    for (size_t c = 0; c < resident_.size(); ++c) {
      if (!resident_[c]) {
        continue;
      }
      const size_t rel = c * kChunk;
      if (rel >= size_) {
        break;
      }
      const size_t bytes = std::min(kChunk, size_ - rel);
      const uint8_t* src = reinterpret_cast<const uint8_t*>(region_ + rel);
      size_t done = 0;
      while (done < bytes) {
        const ssize_t put =
            pwrite(fd_, src + done, bytes - done, static_cast<off_t>(offset_ + rel + done));
        if (put <= 0) {
          break;
        }
        done += static_cast<size_t>(put);
      }
    }
    (void)fsync(fd_);
  }

  int fd_ = -1;
  Mode mode_;
  uintptr_t region_ = 0;
  size_t region_size_ = 0;
  size_t file_size_ = 0;
  size_t offset_ = 0;
  std::vector<uint8_t> resident_;
  std::mutex mutex_;
};

}  // namespace

std::unique_ptr<MappedMemory> MappedMemory::Open(const std::filesystem::path& path, Mode mode,
                                                 size_t offset, size_t length) {
  const int open_flags = (mode == Mode::kReadWrite) ? O_RDWR : O_RDONLY;
  const int fd = open(path.c_str(), open_flags);
  if (fd < 0) {
    return nullptr;
  }
  struct stat st{};
  if (fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<size_t>(st.st_size) < offset) {
    close(fd);
    return nullptr;
  }
  const size_t fsize = static_cast<size_t>(st.st_size);
  const size_t len = length ? std::min(length, fsize - offset) : (fsize - offset);
  const size_t region_size = std::max<size_t>(((len + kChunk - 1) / kChunk) * kChunk, kChunk);

  void* region = nullptr;
  if (ps5_vrange_reserve(region_size, nullptr, 64 * 1024, &region) != 0 || !region) {
    close(fd);
    return nullptr;
  }

  auto mapped = std::make_unique<ProsperoMappedMemory>(
      fd, mode, reinterpret_cast<uintptr_t>(region), region_size, fsize, offset, len);
  if (mode == Mode::kReadWrite || len <= kEagerThreshold) {
    if (len > 0 && !mapped->Prefetch(0, len)) {
      return nullptr;
    }
  }
  return mapped;
}

std::unique_ptr<ChunkedMappedMemoryWriter> ChunkedMappedMemoryWriter::Open(
    const std::filesystem::path& path, size_t chunk_size, bool low_address_space) {
  (void)path;
  (void)chunk_size;
  (void)low_address_space;
  return nullptr;
}

}  // namespace rex::memory
