/**
 * @file        apu/prospero/prospero_audio_driver.h
 * @brief       PS5 audio output through libSceAudioOut
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <atomic>
#include <thread>

#include <rex/apu/audio_driver.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/driver_registration.h>

namespace rex::apu::prospero {

/**
 * Plays through the PS5 system audio port: 48 kHz, 256-frame grains, 16-bit stereo. The mixer
 * downmixes to the two channels the port takes, so the driver always reports two channels.
 */
class ProsperoAudioDriver final : public IAudioDriver {
 public:
  ~ProsperoAudioDriver() override;

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Initialize(IDriverContext& context) override;
  void Shutdown() override;
  [[nodiscard]] Result<u32> OpenDevice(u32 channels, AudioFill fill) override;
  void CloseDevice() override;
  bool IsDeviceLost() const override;

 private:
  void WorkerLoop();

  int32_t port_ = -1;
  std::atomic<bool> stop_{false};
  std::thread worker_;
  AudioFill fill_;
};

/** The module that registers the PS5 audio driver under the name "prospero". */
class ProsperoAudioProvider final : public IModule, public IDriverModule {
 public:
  REX_MODULE_SERVES(::rex::IDriverModule)

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Connect(IInterfaceFactory& factory) override;
  void Disconnect() override;
  [[nodiscard]] Result<void> Init() override;
  void Shutdown() override;
  IInterface* QueryInterface(std::string_view name, u32 version) override {
    return FindModuleInterface<IDriverModule>(*this, name, version);
  }
  std::span<const DriverRegistration> GetDrivers() const override;
};

}  // namespace rex::apu::prospero
