// Per-frame performance trace: binary records, per-thread ring buffers, an asynchronous writer.
//
// Off by default. Every instrumentation site checks Enabled() first, and only then reads the clock,
// allocates or formats anything. When Enabled() is false the cost is one relaxed atomic load.
//
// Enable with the environment (read by InitFromEnvironment):
//   REX_PERF_TRACE=1            turn the trace on
//   REX_PERF_TRACE_DIR=<dir>    output folder (default "perf_trace"); must be writable
//   REX_PERF_TRACE_TITLE_BUILD, REX_PERF_TRACE_WORKERS, REX_PERF_TRACE_CACHES,
//   REX_PERF_TRACE_RESOLUTION, REX_PERF_TRACE_FRAME_BLEND, REX_PERF_TRACE_CONSOLE
//                               free-form run identification copied into the file header
//
// File format: version 1, identical to tools/perf_trace/format.py in the DS2 repository.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rex::perf::frame_trace {

// Event types. Keep in sync with tools/perf_trace/format.py.
inline constexpr uint32_t kGuestFrame = 1;
inline constexpr uint32_t kSubmitPrep = 2;
inline constexpr uint32_t kGpuBusy = 3;
inline constexpr uint32_t kFenceWait = 4;
inline constexpr uint32_t kPsoCreate = 5;
inline constexpr uint32_t kShaderTranslate = 6;  // reserved: not instrumented yet
inline constexpr uint32_t kStreamRead = 7;
inline constexpr uint32_t kPresent = 8;
inline constexpr uint32_t kLost = 9;
inline constexpr uint32_t kMutexWait = 10;
inline constexpr uint32_t kAcquireWait = 11;

// Flags, meaning depends on the type.
inline constexpr uint32_t kFlagGpuValid = 1u << 0;      // kGpuBusy: real timestamps
inline constexpr uint32_t kFlagPsoSync = 1u << 0;       // kPsoCreate: blocked the calling thread
inline constexpr uint32_t kFlagPresentBlend = 1u << 0;  // kPresent: frame blend used
inline constexpr uint32_t kFlagWaitBlocking = 1u << 0;  // kFenceWait: blocking wait (not a poll)
inline constexpr uint32_t kFlagWaitFailed = 1u << 1;    // kFenceWait: the wait returned an error

// 48-byte record, same layout as format.py: 3 x u64, then 6 x u32.
struct Record {
  uint64_t t_ns;
  uint64_t dur_ns;
  uint64_t value;
  uint32_t thread;
  uint32_t type;
  uint32_t guest_frame;
  uint32_t submission;
  uint32_t present;
  uint32_t flags;
};
static_assert(sizeof(Record) == 48, "frame trace record layout");

extern std::atomic<bool> g_enabled;

inline bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }

// Steady-clock nanoseconds. Call only when Enabled() is true.
uint64_t NowNs();

// Starts the trace if REX_PERF_TRACE is set. Calling it again while running does nothing.
void InitFromEnvironment();

// Stops producers, writes everything still buffered, joins the writer and closes the file.
// Call it before the objects that emit events are destroyed.
void Shutdown();

// Guest frame boundary. Call once per guest swap, from the command thread.
void OnGuestSwap();

// Current guest frame id (0 before the first swap).
uint32_t CurrentGuestFrame();

// Next present attempt id.
uint32_t NextPresentId();

// Adds one event. The guest frame is the current one. Cheap when disabled, but callers should still
// check Enabled() first to skip the clock reads.
void Emit(uint32_t type, uint64_t t_ns, uint64_t dur_ns, uint64_t value, uint32_t submission,
          uint32_t present, uint32_t flags);

// RAII timer: records one event from construction to destruction. Does nothing when disabled.
class ScopedEvent {
 public:
  ScopedEvent(uint32_t type, uint32_t submission = 0, uint32_t present = 0, uint32_t flags = 0)
      : type_(type), submission_(submission), present_(present), flags_(flags) {
    if (Enabled()) {
      active_ = true;
      t0_ = NowNs();
    }
  }
  ~ScopedEvent() {
    if (active_) {
      Emit(type_, t0_, NowNs() - t0_, value_, submission_, present_, flags_);
    }
  }
  ScopedEvent(const ScopedEvent&) = delete;
  ScopedEvent& operator=(const ScopedEvent&) = delete;

  void AddValue(uint64_t v) { value_ += v; }
  void SetSubmission(uint32_t s) { submission_ = s; }
  void SetPresent(uint32_t p) { present_ = p; }
  void AddFlags(uint32_t f) { flags_ |= f; }
  bool active() const { return active_; }

 private:
  uint32_t type_;
  uint32_t submission_;
  uint32_t present_;
  uint32_t flags_;
  uint64_t value_ = 0;
  uint64_t t0_ = 0;
  bool active_ = false;
};

// Test hook: the per-thread ring capacity, in records. Only used before InitFromEnvironment.
void SetCapacityForTesting(size_t records);

// Test hook: writes a trace to `dir` without reading the environment. Returns the file path, or an
// empty string on failure.
bool StartForTesting(const char* dir);

}  // namespace rex::perf::frame_trace
