/**
 * @file        apu/prospero/prospero_audio_driver.cpp
 * @brief       PS5 audio output through libSceAudioOut
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "apu/prospero/prospero_audio_driver.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <span>

#include <rex/apu/audio_driver.h>
#include <rex/driver.h>
#include <rex/driver_context.h>
#include <rex/driver_registration.h>
#include <rex/logging/log_category.h>
#include <rex/platform/perf.h>

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate,
                    uint32_t format);
int sceAudioOutOutput(int32_t port, const void* samples);
int sceAudioOutClose(int32_t port);
int sceKernelUsleep(uint32_t microseconds);
}

namespace rex::apu::prospero {

namespace {

// The system user (0xff) on the main port (type 0, index 0).
constexpr int32_t kSystemUser = 0xff;
// Format 1 is 16-bit PCM, interleaved.
constexpr uint32_t kFormatPcm16 = 1;
constexpr u32 kOutputChannels = 2;
// libSceAudioOut reports this when the library was already initialised by the system.
constexpr int kAudioAlreadyInitialised = static_cast<int>(0x8026000e);
// One grain in microseconds, used to pace when the port is not usable.
constexpr uint32_t kGrainMicroseconds = 5333;

std::unique_ptr<IDriver> CreateDriver() {
  return std::make_unique<ProsperoAudioDriver>();
}

constexpr std::array<DriverRegistration, 1> kDrivers = {
    DriverRegistration{DriverType::kAudio, "prospero", {}, &CreateDriver}};

}  // namespace

ProsperoAudioDriver::~ProsperoAudioDriver() {
  CloseDevice();
}

std::string_view ProsperoAudioDriver::GetName() const {
  return "prospero";
}

Result<void> ProsperoAudioDriver::Initialize(IDriverContext&) {
  const int init = sceAudioOutInit();
  if (init < 0 && init != kAudioAlreadyInitialised) {
    return Err(ErrorCategory::kPlatform,
               std::format("sceAudioOutInit failed: 0x{:08X}", static_cast<u32>(init)));
  }
  return Ok();
}

void ProsperoAudioDriver::Shutdown() {
  CloseDevice();
}

Result<u32> ProsperoAudioDriver::OpenDevice(u32, AudioFill fill) {
  CloseDevice();
  const int32_t port = sceAudioOutOpen(kSystemUser, 0, 0, kAudioChannelSamples, kAudioSampleRate,
                                       kFormatPcm16);
  if (port < 0) {
    return Err<u32>(ErrorCategory::kPlatform,
                    std::format("sceAudioOutOpen failed: 0x{:08X}", static_cast<u32>(port)));
  }
  port_ = port;
  fill_ = std::move(fill);
  stop_.store(false, std::memory_order_release);
  worker_ = std::thread([this] { WorkerLoop(); });
  return kOutputChannels;
}

void ProsperoAudioDriver::CloseDevice() {
  if (worker_.joinable()) {
    stop_.store(true, std::memory_order_release);
    worker_.join();
  }
  if (port_ >= 0) {
    (void)sceAudioOutClose(port_);
    port_ = -1;
  }
  fill_ = nullptr;
}

bool ProsperoAudioDriver::IsDeviceLost() const {
  // The system port stays open until it is closed here, so it cannot be lost underneath the driver.
  return false;
}

void ProsperoAudioDriver::WorkerLoop() {
  std::array<f32, kAudioChannelSamples * kOutputChannels> samples{};
  std::array<int16_t, kAudioChannelSamples * kOutputChannels> grain{};
  bool logged_output_error = false;
  while (!stop_.load(std::memory_order_acquire)) {
    fill_(std::span<f32>(samples), kOutputChannels);
    for (size_t i = 0; i < samples.size(); ++i) {
      const f32 clamped = std::clamp(samples[i], -1.0f, 1.0f);
      grain[i] = static_cast<int16_t>(clamped * 32767.0f);
    }
    if (sceAudioOutOutput(port_, grain.data()) < 0) {
      if (!logged_output_error) {
        REXAPU_WARN("PS5 audio: sceAudioOutOutput failed, pacing by sleep");
        logged_output_error = true;
      }
      sceKernelUsleep(kGrainMicroseconds);
    }
  }
}

std::string_view ProsperoAudioProvider::GetName() const {
  return "rexapu-prospero";
}

Result<void> ProsperoAudioProvider::Connect(IInterfaceFactory&) {
  rex::memory::SetTagName(rex::apu::kAPU, "APU");
  for (const char* name : {"audio_frame_latency_us", "buffer_queue_depth"}) {
    if (auto counter = rex::platform::RegisterCounter(name); !counter) {
      REXAPU_WARN("{}", counter.error().message);
    }
  }
  return Ok();
}

void ProsperoAudioProvider::Disconnect() {}

Result<void> ProsperoAudioProvider::Init() {
  return Ok();
}

void ProsperoAudioProvider::Shutdown() {}

std::span<const DriverRegistration> ProsperoAudioProvider::GetDrivers() const {
  return kDrivers;
}

}  // namespace rex::apu::prospero
