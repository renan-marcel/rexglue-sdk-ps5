#include "rex/perf/frame_trace.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef REX_SDK_REVISION
#define REX_SDK_REVISION "unknown"
#endif

namespace rex::perf::frame_trace {

std::atomic<bool> g_enabled{false};

namespace {

constexpr char kMagic[8] = {'D', 'S', '2', 'P', 'T', 'R', 'C', '1'};
constexpr uint32_t kVersion = 1;
constexpr size_t kDefaultCapacity = size_t(1) << 16;  // 65536 records = 3 MiB per producing thread
constexpr auto kDrainPeriod = std::chrono::milliseconds(20);

// One single-producer / single-consumer ring per thread that emits. Buffers are never freed, so a
// producer's cached pointer stays valid across sessions (a session only resets the indices).
struct ThreadBuffer {
  ThreadBuffer(uint32_t id, size_t capacity) : thread(id), ring(capacity) {}

  const uint32_t thread;
  std::vector<Record> ring;
  std::atomic<uint64_t> head{0};  // written by the producer only
  std::atomic<uint64_t> tail{0};  // written by the writer only
  std::atomic<uint64_t> dropped{0};            // producer: records refused because the ring was full
  std::atomic<uint64_t> dropped_reported{0};   // writer: how many drops were already written
  std::atomic<uint64_t> first_drop_ns{0};      // producer: time of the first drop in the current run
};

std::mutex g_mutex;  // guards g_buffers, g_file, g_writer and the start/stop state
std::vector<std::unique_ptr<ThreadBuffer>> g_buffers;
size_t g_capacity = kDefaultCapacity;
std::FILE* g_file = nullptr;
std::thread g_writer;
std::atomic<bool> g_writer_run{false};

std::atomic<uint32_t> g_next_thread_id{1};
std::atomic<uint32_t> g_guest_frame{0};
std::atomic<uint32_t> g_present_id{0};
uint64_t g_frame_start_ns = 0;  // only the command thread calls OnGuestSwap

thread_local ThreadBuffer* tls_buffer = nullptr;

ThreadBuffer* CurrentBuffer() {
  if (tls_buffer == nullptr) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_buffers.push_back(std::make_unique<ThreadBuffer>(g_next_thread_id.fetch_add(1), g_capacity));
    tls_buffer = g_buffers.back().get();
  }
  return tls_buffer;
}

std::string EnvOr(const char* name, const char* fallback) {
  const char* v = std::getenv(name);
  return (v && *v) ? std::string(v) : std::string(fallback);
}

std::string JsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) < 0x20) {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string MetaJson() {
  const long long unix_s = static_cast<long long>(std::time(nullptr));
  std::string j = "{";
  j += "\"sdk_sha\":\"" + JsonEscape(REX_SDK_REVISION) + "\"";
  j += ",\"trace_format\":1";
  j += ",\"title_build\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_TITLE_BUILD", "unset")) + "\"";
  j += ",\"workers\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_WORKERS", "unset")) + "\"";
  j += ",\"caches\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_CACHES", "unset")) + "\"";
  j += ",\"internal_resolution\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_RESOLUTION", "unset")) + "\"";
  j += ",\"frame_blend\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_FRAME_BLEND", "unset")) + "\"";
  j += ",\"console\":\"" + JsonEscape(EnvOr("REX_PERF_TRACE_CONSOLE", "unset")) + "\"";
  j += ",\"started_unix\":" + std::to_string(unix_s);
  j += "}";
  return j;
}

// Caller holds g_mutex. Writes every complete record that is buffered, then a LOST record for
// each buffer that dropped records since the last drain.
void DrainLocked() {
  if (!g_file) return;
  for (auto& bp : g_buffers) {
    ThreadBuffer& b = *bp;
    const size_t cap = b.ring.size();
    uint64_t t = b.tail.load(std::memory_order_relaxed);
    const uint64_t h = b.head.load(std::memory_order_acquire);
    for (; t < h; ++t) {
      std::fwrite(&b.ring[t % cap], sizeof(Record), 1, g_file);
    }
    b.tail.store(h, std::memory_order_release);

    const uint64_t dropped = b.dropped.load(std::memory_order_relaxed);
    const uint64_t reported = b.dropped_reported.load(std::memory_order_relaxed);
    if (dropped != reported) {
      Record lost{};
      lost.t_ns = b.first_drop_ns.load(std::memory_order_relaxed);
      lost.value = dropped - reported;
      lost.thread = b.thread;
      lost.type = kLost;
      std::fwrite(&lost, sizeof(lost), 1, g_file);
      b.dropped_reported.store(dropped, std::memory_order_relaxed);
      b.first_drop_ns.store(0, std::memory_order_relaxed);
    }
  }
  std::fflush(g_file);
}

void WriterLoop() {
  while (g_writer_run.load(std::memory_order_acquire)) {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      DrainLocked();
    }
    std::this_thread::sleep_for(kDrainPeriod);
  }
}

bool Start(const std::string& dir) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_writer_run.load(std::memory_order_acquire)) return true;

  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const auto stamp = static_cast<long long>(std::time(nullptr));
  const std::filesystem::path path =
      std::filesystem::path(dir) / ("trace_" + std::to_string(stamp) + ".ds2trace");
  g_file = std::fopen(path.string().c_str(), "wb");
  if (!g_file) {
    std::fprintf(stderr, "frame trace: cannot open %s\n", path.string().c_str());
    return false;
  }

  const std::string meta = MetaJson();
  const uint32_t version = kVersion;
  const uint32_t record_size = sizeof(Record);
  const uint32_t meta_len = static_cast<uint32_t>(meta.size());
  std::fwrite(kMagic, 1, sizeof(kMagic), g_file);
  std::fwrite(&version, sizeof(version), 1, g_file);
  std::fwrite(&record_size, sizeof(record_size), 1, g_file);
  std::fwrite(&meta_len, sizeof(meta_len), 1, g_file);
  std::fwrite(meta.data(), 1, meta.size(), g_file);

  // Session reset. Producers are disabled here, so the indices can be set without racing them.
  for (auto& bp : g_buffers) {
    const uint64_t h = bp->head.load(std::memory_order_acquire);
    bp->tail.store(h, std::memory_order_release);
    bp->dropped_reported.store(bp->dropped.load(std::memory_order_relaxed), std::memory_order_relaxed);
    bp->first_drop_ns.store(0, std::memory_order_relaxed);
  }
  g_guest_frame.store(0, std::memory_order_relaxed);
  g_present_id.store(0, std::memory_order_relaxed);
  g_frame_start_ns = 0;

  g_writer_run.store(true, std::memory_order_release);
  g_writer = std::thread(WriterLoop);
  g_enabled.store(true, std::memory_order_release);
  std::fprintf(stderr, "frame trace: writing %s\n", path.string().c_str());
  return true;
}

}  // namespace

uint64_t NowNs() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void InitFromEnvironment() {
  const std::string on = EnvOr("REX_PERF_TRACE", "0");
  if (on != "1" && on != "true") return;
  Start(EnvOr("REX_PERF_TRACE_DIR", "perf_trace"));
}

void Shutdown() {
  std::thread writer;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_writer_run.load(std::memory_order_acquire)) return;
    g_enabled.store(false, std::memory_order_release);
    g_writer_run.store(false, std::memory_order_release);
    writer = std::move(g_writer);
  }
  if (writer.joinable()) writer.join();

  std::lock_guard<std::mutex> lock(g_mutex);
  DrainLocked();
  if (g_file) {
    std::fclose(g_file);
    g_file = nullptr;
  }
}

void OnGuestSwap() {
  if (!Enabled()) return;
  const uint64_t now = NowNs();
  if (g_frame_start_ns == 0) {
    g_guest_frame.store(1, std::memory_order_relaxed);
  } else {
    // The interval belongs to the frame that is ending, so emit it before advancing the id.
    Emit(kGuestFrame, g_frame_start_ns, now - g_frame_start_ns, 0, 0, 0, 0);
    g_guest_frame.fetch_add(1, std::memory_order_relaxed);
  }
  g_frame_start_ns = now;
}

uint32_t CurrentGuestFrame() { return g_guest_frame.load(std::memory_order_relaxed); }

uint32_t NextPresentId() { return g_present_id.fetch_add(1, std::memory_order_relaxed) + 1; }

void Emit(uint32_t type, uint64_t t_ns, uint64_t dur_ns, uint64_t value, uint32_t submission,
          uint32_t present, uint32_t flags) {
  if (!Enabled()) return;
  ThreadBuffer* b = CurrentBuffer();
  const size_t cap = b->ring.size();
  const uint64_t h = b->head.load(std::memory_order_relaxed);
  const uint64_t t = b->tail.load(std::memory_order_acquire);
  if (h - t >= cap) {
    // Full: refuse the record, count it, and remember when the run of drops started.
    const uint64_t prev = b->dropped.fetch_add(1, std::memory_order_relaxed);
    if (prev == b->dropped_reported.load(std::memory_order_relaxed)) {
      b->first_drop_ns.store(t_ns, std::memory_order_relaxed);
    }
    return;
  }
  Record& r = b->ring[h % cap];
  r.t_ns = t_ns;
  r.dur_ns = dur_ns;
  r.value = value;
  r.thread = b->thread;
  r.type = type;
  r.guest_frame = g_guest_frame.load(std::memory_order_relaxed);
  r.submission = submission;
  r.present = present;
  r.flags = flags;
  b->head.store(h + 1, std::memory_order_release);
}

void SetCapacityForTesting(size_t records) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_capacity = records ? records : kDefaultCapacity;
}

bool StartForTesting(const char* dir) { return Start(dir); }

}  // namespace rex::perf::frame_trace
