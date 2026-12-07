// SPDX-License-Identifier: BSD-3-Clause

#include <array>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <system_error>
#include <thread>

#include <sys/mman.h>
#include <unistd.h>

#include <rex/memory/endian.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>

#if !defined(REXGLUE_PROSPERO_HOST_TEST)
static_assert(REX_PLATFORM_PS5 && REX_ARCH_AMD64 && !REX_PLATFORM_LINUX);
#endif

namespace {

constexpr std::size_t kPhysicalBaseOffset = 0x100000000ull;
constexpr std::size_t kPhysicalSize = 512ull << 20;
constexpr std::size_t kGuestReservationSize = kPhysicalBaseOffset + kPhysicalSize;

REX_FUNC(IncrementGuestWord) {
  // Exercise the same function signature and big-endian memory helpers as recompilations.
  const u32 value = rex::memory::load_and_swap<u32>(base);
  ctx.r3.u64 = value + 1;
  rex::memory::store_and_swap(base, static_cast<u32>(ctx.r3.u64));
}

bool CheckRecompiledCallingConvention() {
  alignas(u32) std::array<u8, sizeof(u32)> guest_word = {0x12, 0x34, 0x56, 0x78};
  PPCContext context{};
  PPCFunc* function = IncrementGuestWord;
  function(context, guest_word.data());
  return context.r3.u64 == 0x12345679 && guest_word == std::array<u8, 4>{0x12, 0x34, 0x56, 0x79};
}

bool CheckThreadLocalStorage() {
  static thread_local int value = 7;
  value = 11;
  bool worker_ok = false;
  std::thread worker([&worker_ok] {
    worker_ok = value == 7;
    value = 23;
  });
  worker.join();
  return worker_ok && value == 11;
}

bool CheckExceptions() {
  try {
    throw std::runtime_error("exception probe");
  } catch (const std::runtime_error&) {
    return true;
  }
}

bool CheckGuestReservation(long page_size) {
  if (page_size <= 0) {
    std::fputs("Could not determine page size\n", stderr);
    return false;
  }
  const auto page = static_cast<std::size_t>(page_size);
  if (kPhysicalBaseOffset % page != 0) {
    std::fputs("Guest physical base is incompatible with host page alignment\n", stderr);
    return false;
  }

  void* mapping = mmap(nullptr, kGuestReservationSize, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mapping == MAP_FAILED) {
    std::perror("mmap guest reservation");
    return false;
  }

  auto* physical = static_cast<u8*>(mapping) + kPhysicalBaseOffset;
  bool ok = false;
  if (mprotect(physical, page, PROT_READ | PROT_WRITE) == 0) {
    auto* word = reinterpret_cast<volatile u8*>(physical);
    *word = 0x5A;
    ok = *word == 0x5A;
  } else {
    std::perror("mprotect physical view");
  }

  if (munmap(mapping, kGuestReservationSize) != 0) {
    std::perror("munmap guest reservation");
    return false;
  }
  return ok;
}

bool Report(const char* name, bool ok) {
  std::printf("%s=%s\n", name, ok ? "pass" : "fail");
  return ok;
}

}  // namespace

int main() {
  const long page_size = sysconf(_SC_PAGESIZE);
  std::printf("target=%s page_size=%ld guest_reservation_bytes=%zu\n",
              REX_PLATFORM_PS5 ? "prospero" : "linux-host", page_size, kGuestReservationSize);

  bool ok = Report("ppc_abi_big_endian", CheckRecompiledCallingConvention());
  try {
    ok = Report("thread_local_storage", CheckThreadLocalStorage()) && ok;
  } catch (const std::system_error& error) {
    std::fprintf(stderr, "thread test failed: %s\n", error.what());
    ok = Report("thread_local_storage", false);
  }
  ok = Report("exceptions", CheckExceptions()) && ok;
  ok = Report("guest_address_reservation", CheckGuestReservation(page_size)) && ok;
  return ok ? 0 : 1;
}
