/**
 * @file        audio/prospero/prospero_audio_system.cpp
 * @brief       Prospero (PS5) libSceAudioOut 48 kHz 256-sample stereo PCM16 driver
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/audio/audio_driver.h>
#include <rex/audio/conversion.h>
#include <rex/audio/downmix.h>
#include <rex/audio/prospero/prospero_audio_system.h>
#include <rex/logging.h>
#include <rex/thread.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate,
                    uint32_t format);
int sceAudioOutOutput(int32_t port, const void* samples);
int sceAudioOutClose(int32_t port);
int sceKernelUsleep(uint32_t microseconds);
}

namespace rex::audio::prospero {

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kGuestChannels = 6;
constexpr uint32_t kChannelSamples = 256;
constexpr uint32_t kGuestFrameFloats = kGuestChannels * kChannelSamples;
constexpr int kAudioAlreadyInitialised = static_cast<int>(0x8026000e);

class ProsperoAudioDriver final : public AudioDriver {
 public:
  ProsperoAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore)
      : AudioDriver(memory), semaphore_(semaphore) {}

  bool Initialize() {
    const int init_rc = sceAudioOutInit();
    if (init_rc < 0 && init_rc != kAudioAlreadyInitialised) {
      REXAPU_WARN("ProsperoAudio: sceAudioOutInit returned 0x{:08X}; running timed null drain",
                  uint32_t(init_rc));
    } else {
      // System user (0xff), main port (0), 256 frames, 48 kHz, 16-bit stereo (format=1).
      port_ = sceAudioOutOpen(0xff, 0, 0, kChannelSamples, kRate, 1);
      if (port_ < 0) {
        REXAPU_WARN("ProsperoAudio: sceAudioOutOpen returned 0x{:08X}; running timed null drain",
                    uint32_t(port_));
        port_ = -1;
      } else {
        REXAPU_INFO("ProsperoAudio: opened 48 kHz stereo PCM16 output on port {}", port_);
      }
    }

    worker_ = std::thread([this] { WorkerLoop(); });
    return true;
  }

  ~ProsperoAudioDriver() override {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
      worker_.join();
    }
    if (port_ >= 0) {
      (void)sceAudioOutOutput(port_, nullptr);
      (void)sceAudioOutClose(port_);
      port_ = -1;
    }
    for (float* f : queued_) {
      delete[] f;
    }
    for (float* f : free_list_) {
      delete[] f;
    }
  }

  void SubmitFrame(uint32_t frame_ptr) override {
    const float* in = memory_->TranslateVirtual<const float*>(frame_ptr);
    float* frame = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!free_list_.empty()) {
        frame = free_list_.back();
        free_list_.pop_back();
      } else {
        frame = new float[kGuestFrameFloats];
      }
    }
    std::memcpy(frame, in, kGuestFrameFloats * sizeof(float));
    {
      std::lock_guard<std::mutex> lock(mutex_);
      queued_.push_back(frame);
    }
  }

 private:
  void WorkerLoop() {
    alignas(64) int16_t grain[kChannelSamples * 2]{};
    float mix[kChannelSamples * 2]{};
    bool logged_output_error = false;

    while (!stop_.load(std::memory_order_acquire)) {
      float* frame = nullptr;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!queued_.empty()) {
          frame = queued_.front();
          queued_.pop_front();
        }
      }

      if (frame) {
        conversion::sequential_6_BE_to_interleaved_2_LE(mix, frame, kChannelSamples,
                                                        GetStereoFold(), GetOutputGain());
        for (uint32_t i = 0; i < kChannelSamples * 2; ++i) {
          const float clamped = std::clamp(mix[i], -1.0f, 1.0f);
          grain[i] = static_cast<int16_t>(clamped * 32767.0f);
        }
        {
          std::lock_guard<std::mutex> lock(mutex_);
          free_list_.push_back(frame);
        }
        semaphore_->Release(1, nullptr);
      } else {
        std::memset(grain, 0, sizeof(grain));
      }

      if (port_ >= 0) {
        if (sceAudioOutOutput(port_, grain) < 0) {
          if (!logged_output_error) {
            REXAPU_WARN("ProsperoAudio: sceAudioOutOutput failed; pacing via sleep");
            logged_output_error = true;
          }
          sceKernelUsleep(5333);
        }
      } else {
        sceKernelUsleep(5333);
      }
    }
  }

  rex::thread::Semaphore* semaphore_ = nullptr;
  int32_t port_ = -1;
  std::atomic<bool> stop_{false};
  std::thread worker_;
  std::mutex mutex_;
  std::deque<float*> queued_;
  std::vector<float*> free_list_;
};

}  // namespace

std::unique_ptr<AudioSystem> ProsperoAudioSystem::Create(
    runtime::FunctionDispatcher* function_dispatcher) {
  return std::make_unique<ProsperoAudioSystem>(function_dispatcher);
}

ProsperoAudioSystem::ProsperoAudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : AudioSystem(function_dispatcher) {}

ProsperoAudioSystem::~ProsperoAudioSystem() = default;

X_STATUS ProsperoAudioSystem::CreateDriver(size_t index, rex::thread::Semaphore* semaphore,
                                           AudioDriver** out_driver) {
  (void)index;
  auto* driver = new ProsperoAudioDriver(memory_, semaphore);
  if (!driver->Initialize()) {
    delete driver;
    return X_STATUS_UNSUCCESSFUL;
  }
  *out_driver = driver;
  return X_STATUS_SUCCESS;
}

void ProsperoAudioSystem::DestroyDriver(AudioDriver* driver) {
  delete driver;
}

}  // namespace rex::audio::prospero
