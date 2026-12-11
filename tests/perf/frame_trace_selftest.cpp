// Self-test for rex/perf/frame_trace. Standalone: no SDK runtime needed.
//
//   clang++-20 -std=c++23 -Wall -Wextra -Werror -Iinclude -DREX_SDK_REVISION='"test"' \
//     tests/perf/frame_trace_selftest.cpp src/core/frame_trace.cpp -o selftest
//   ./selftest disabled <dir>      checks that nothing is written while disabled
//   ./selftest basic <dir>         guest frames, two threads, every record kept
//   ./selftest overflow <dir>      tiny ring: every emitted record is written or counted as LOST
//
// Each mode prints the trace path. tools/perf_trace reads the same file (see the DS2 repo).
#include <rex/perf/frame_trace.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace ft = rex::perf::frame_trace;

namespace {

int failures = 0;

#define CHECK(expr)                                                        \
  do {                                                                     \
    if (!(expr)) {                                                         \
      std::fprintf(stderr, "CHECK failed: %s (line %d)\n", #expr, __LINE__); \
      ++failures;                                                          \
    }                                                                      \
  } while (0)

// Reads back the records of a finished trace, without depending on the Python tools.
struct Parsed {
  uint32_t version = 0;
  uint32_t record_size = 0;
  std::string meta;
  std::vector<ft::Record> records;
};

Parsed Parse(const std::filesystem::path& path) {
  Parsed p;
  std::FILE* f = std::fopen(path.string().c_str(), "rb");
  if (!f) return p;
  char magic[8];
  CHECK(std::fread(magic, 1, 8, f) == 8);
  CHECK(std::memcmp(magic, "DS2PTRC1", 8) == 0);
  uint32_t meta_len = 0;
  CHECK(std::fread(&p.version, 4, 1, f) == 1);
  CHECK(std::fread(&p.record_size, 4, 1, f) == 1);
  CHECK(std::fread(&meta_len, 4, 1, f) == 1);
  p.meta.resize(meta_len);
  CHECK(std::fread(p.meta.data(), 1, meta_len, f) == meta_len);
  ft::Record r{};
  while (std::fread(&r, sizeof(r), 1, f) == 1) {
    p.records.push_back(r);
  }
  std::fclose(f);
  return p;
}

std::filesystem::path OnlyTraceIn(const std::filesystem::path& dir) {
  std::filesystem::path found;
  int count = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    found = e.path();
    ++count;
  }
  return count == 1 ? found : std::filesystem::path();
}

int RunDisabled(const std::filesystem::path& dir) {
  CHECK(!ft::Enabled());
  ft::Emit(ft::kSubmitPrep, 1, 2, 0, 1, 0, 0);
  ft::OnGuestSwap();
  {
    ft::ScopedEvent e(ft::kFenceWait);
    CHECK(!e.active());
  }
  ft::Shutdown();  // no-op when nothing was started
  CHECK(!std::filesystem::exists(dir) || std::filesystem::is_empty(dir));
  return failures;
}

int RunBasic(const std::filesystem::path& dir) {
  CHECK(ft::StartForTesting(dir.string().c_str()));
  CHECK(ft::Enabled());

  // Six swaps -> five GUEST_FRAME intervals (the first swap only opens frame 1).
  for (int i = 0; i < 6; ++i) {
    ft::OnGuestSwap();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  CHECK(ft::CurrentGuestFrame() == 6);

  // Two producer threads, each with its own ring.
  constexpr int kPerThread = 500;
  auto producer = [] {
    for (int i = 0; i < kPerThread; ++i) {
      ft::ScopedEvent e(ft::kSubmitPrep, 7);
      ft::Emit(ft::kGpuBusy, ft::NowNs(), 1000, 0, 7, 0, ft::kFlagGpuValid);
    }
  };
  std::thread t1(producer), t2(producer);
  t1.join();
  t2.join();

  ft::Shutdown();
  CHECK(!ft::Enabled());

  const auto path = OnlyTraceIn(dir);
  CHECK(!path.empty());
  const Parsed p = Parse(path);
  CHECK(p.version == 1);
  CHECK(p.record_size == 48);
  CHECK(p.meta.find("\"sdk_sha\":\"test\"") != std::string::npos);

  int guest = 0, submit = 0, gpu = 0, lost = 0;
  for (const auto& r : p.records) {
    if (r.type == ft::kGuestFrame) {
      ++guest;
      CHECK(r.dur_ns > 0);
    } else if (r.type == ft::kSubmitPrep) {
      ++submit;
      CHECK(r.submission == 7);
    } else if (r.type == ft::kGpuBusy) {
      ++gpu;
      CHECK(r.flags & ft::kFlagGpuValid);
    } else if (r.type == ft::kLost) {
      ++lost;
    }
  }
  CHECK(guest == 5);
  CHECK(submit == 2 * kPerThread);
  CHECK(gpu == 2 * kPerThread);
  CHECK(lost == 0);
  // Guest frame ids are attached to the intervals: 1..5.
  for (const auto& r : p.records) {
    if (r.type == ft::kGuestFrame) {
      CHECK(r.guest_frame >= 1 && r.guest_frame <= 5);
    }
  }
  std::printf("basic: %zu records, path %s\n", p.records.size(), path.string().c_str());
  return failures;
}

int RunOverflow(const std::filesystem::path& dir) {
  ft::SetCapacityForTesting(8);  // tiny ring: most of the burst must be dropped
  CHECK(ft::StartForTesting(dir.string().c_str()));

  constexpr uint64_t kBurst = 20000;
  for (uint64_t i = 0; i < kBurst; ++i) {
    ft::Emit(ft::kSubmitPrep, i + 1, 1, 0, 1, 0, 0);
  }
  ft::Shutdown();

  const auto path = OnlyTraceIn(dir);
  CHECK(!path.empty());
  const Parsed p = Parse(path);
  uint64_t written = 0, dropped = 0;
  for (const auto& r : p.records) {
    if (r.type == ft::kLost) {
      dropped += r.value;
    } else {
      ++written;
    }
  }
  // Nothing vanishes silently: every emitted record is either in the file or counted as LOST.
  CHECK(written + dropped == kBurst);
  CHECK(dropped > 0);  // a burst of 20000 into 8 slots must overflow at least once
  std::printf("overflow: written %llu, dropped %llu of %llu\n",
              static_cast<unsigned long long>(written), static_cast<unsigned long long>(dropped),
              static_cast<unsigned long long>(kBurst));
  return failures;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: selftest <disabled|basic|overflow> <dir>\n");
    return 2;
  }
  const std::string mode = argv[1];
  const std::filesystem::path dir = argv[2];
  std::filesystem::remove_all(dir);
  int rc;
  if (mode == "disabled") {
    rc = RunDisabled(dir);
  } else if (mode == "basic") {
    rc = RunBasic(dir);
  } else if (mode == "overflow") {
    rc = RunOverflow(dir);
  } else {
    std::fprintf(stderr, "unknown mode\n");
    return 2;
  }
  std::printf("%s: %s (%d failures)\n", mode.c_str(), rc == 0 ? "PASS" : "FAIL", failures);
  return rc == 0 ? 0 : 1;
}
