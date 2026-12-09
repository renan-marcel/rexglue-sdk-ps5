/**
 * @file        base/mapped_memory_prospero.cpp
 * @brief       PS5 (Prospero) file mapping backed by direct memory, not POSIX mmap.
 *
 * File mmap either fails on the title filesystems or charges the title's small flexible-memory
 * budget. Instead, a virtual range is reserved with ps5_vrange_reserve and filled in 256 KiB
 * chunks with pread. Small mappings (up to 64 MiB) and read-write mappings are filled on Open();
 * larger read-only files stay sparse and fill chunks on Prefetch().
 */

#include <rex/platform.h>
#if REX_PLATFORM_PROSPERO

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <fcntl.h>
#include <ps5platform/shm.h>
#include <sys/stat.h>
#include <unistd.h>

#include <rex/logging/log_category.h>
#include <rex/memory/virtual_memory.h>

namespace rex::memory {

namespace {

constexpr size_t kChunkSize = 256 * 1024;
constexpr size_t kEagerFillLimit = 64 * 1024 * 1024;
constexpr size_t kReserveAlignment = 64 * 1024;

// pread can be interrupted by a signal; retry the same range instead of failing the mapping.
ssize_t ReadRetrying(int fd, uint8_t* dst, size_t count, off_t offset) {
  for (;;) {
    const ssize_t got = pread(fd, dst, count, offset);
    if (got >= 0 || errno != EINTR) {
      return got;
    }
  }
}

ssize_t WriteRetrying(int fd, const uint8_t* src, size_t count, off_t offset) {
  for (;;) {
    const ssize_t put = pwrite(fd, src, count, offset);
    if (put >= 0 || errno != EINTR) {
      return put;
    }
  }
}

class PS5MappedMemory final : public MappedMemory {
 public:
  PS5MappedMemory(int fd, Mode mode, uintptr_t region, size_t region_size, size_t file_size,
                  size_t file_offset, size_t length)
      : MappedMemory(reinterpret_cast<void*>(region), length),
        fd_(fd),
        mode_(mode),
        region_(region),
        region_size_(region_size),
        file_size_(file_size),
        file_offset_(file_offset),
        resident_((region_size + kChunkSize - 1) / kChunkSize, 0) {}

  ~PS5MappedMemory() override { Close(0); }

  void Flush() override {
    std::lock_guard lock(mutex_);
    WriteBackLocked();
  }

  void Close(u64 truncate_size) override {
    std::lock_guard lock(mutex_);
    if (fd_ >= 0 && mode_ == Mode::kReadWrite) {
      WriteBackLocked();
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

  /** Fills the chunks that cover [offset, offset + length) from the file. */
  bool Prefetch(size_t offset, size_t length) {
    if (!region_) {
      return false;
    }
    if (length == 0) {
      return true;
    }
    if (offset + length > size_) {
      return false;
    }
    std::lock_guard lock(mutex_);
    const size_t first = offset / kChunkSize;
    const size_t last = (offset + length + kChunkSize - 1) / kChunkSize;
    for (size_t chunk = first; chunk < last; ++chunk) {
      if (!resident_[chunk] && !FillChunkLocked(chunk)) {
        return false;
      }
    }
    return true;
  }

 private:
  // Backs one chunk with direct memory and reads its file bytes into it. The chunk is writable
  // while it is filled, then drops to read-only when the mapping is read-only.
  bool FillChunkLocked(size_t chunk) {
    const uintptr_t at = region_ + chunk * kChunkSize;
    const size_t chunk_bytes = std::min(kChunkSize, region_size_ - chunk * kChunkSize);
    const int rc = ps5_vrange_commit(reinterpret_cast<void*>(at), chunk_bytes,
                                     PS5_SHM_READ | PS5_SHM_WRITE);
    if (rc != 0) {
      REXSYS_ERROR("PS5 mapped memory: ps5_vrange_commit(0x{:X}, 0x{:X}) failed: 0x{:08X}", at,
                   chunk_bytes, static_cast<unsigned>(rc));
      return false;
    }

    const size_t file_pos = file_offset_ + chunk * kChunkSize;
    const size_t want =
        file_pos < file_size_ ? std::min(chunk_bytes, file_size_ - file_pos) : size_t{0};
    size_t done = 0;
    while (done < want) {
      const ssize_t got = ReadRetrying(fd_, reinterpret_cast<uint8_t*>(at) + done, want - done,
                                       static_cast<off_t>(file_pos + done));
      if (got <= 0) {
        REXSYS_ERROR("PS5 mapped memory: pread(0x{:X}, 0x{:X}) failed", file_pos + done,
                     want - done);
        (void)ps5_vrange_decommit(reinterpret_cast<void*>(at), chunk_bytes);
        return false;
      }
      done += static_cast<size_t>(got);
    }

    if (mode_ == Mode::kRead) {
      (void)ps5_vrange_commit(reinterpret_cast<void*>(at), chunk_bytes, PS5_SHM_READ);
    }
    resident_[chunk] = 1;
    return true;
  }

  // Writes every resident chunk back to the file and syncs it. Read-only mappings have nothing to
  // write back.
  void WriteBackLocked() {
    if (fd_ < 0 || !region_ || mode_ != Mode::kReadWrite) {
      return;
    }
    for (size_t chunk = 0; chunk < resident_.size(); ++chunk) {
      if (!resident_[chunk]) {
        continue;
      }
      const size_t rel = chunk * kChunkSize;
      if (rel >= size_) {
        break;
      }
      const size_t bytes = std::min(kChunkSize, size_ - rel);
      const auto* src = reinterpret_cast<const uint8_t*>(region_ + rel);
      size_t done = 0;
      while (done < bytes) {
        const ssize_t put = WriteRetrying(fd_, src + done, bytes - done,
                                          static_cast<off_t>(file_offset_ + rel + done));
        if (put <= 0) {
          REXSYS_ERROR("PS5 mapped memory: pwrite(0x{:X}, 0x{:X}) failed",
                       file_offset_ + rel + done, bytes - done);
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
  size_t file_offset_ = 0;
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
  const size_t file_size = static_cast<size_t>(st.st_size);
  const size_t mapped_length = length ? std::min(length, file_size - offset) : file_size - offset;
  const size_t region_size =
      std::max<size_t>(((mapped_length + kChunkSize - 1) / kChunkSize) * kChunkSize, kChunkSize);

  void* region = nullptr;
  if (ps5_vrange_reserve(region_size, nullptr, kReserveAlignment, &region) != 0 || !region) {
    close(fd);
    return nullptr;
  }

  auto mapped = std::make_unique<PS5MappedMemory>(fd, mode, reinterpret_cast<uintptr_t>(region),
                                                  region_size, file_size, offset, mapped_length);
  if (mode == Mode::kReadWrite || mapped_length <= kEagerFillLimit) {
    if (mapped_length > 0 && !mapped->Prefetch(0, mapped_length)) {
      return nullptr;
    }
  }
  return mapped;
}

std::unique_ptr<ChunkedMappedMemoryWriter> ChunkedMappedMemoryWriter::Open(
    const std::filesystem::path& path, size_t chunk_size, bool low_address_space) {
  // The chunked writer appends to several files at once and has no PS5 implementation yet.
  REXSYS_WARN("ChunkedMappedMemoryWriter is not implemented on PS5: {}", path.string());
  (void)chunk_size;
  (void)low_address_space;
  return nullptr;
}

}  // namespace rex::memory

#endif  // REX_PLATFORM_PROSPERO
