/**
 * @file        hid/prospero/prospero_pad_input_driver.h
 * @brief       PS5 controllers through libScePad
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <memory>
#include <span>
#include <string_view>

#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/driver_registration.h>
#include <rex/hid/input_driver.h>
#include <rex/module.h>

namespace rex::hid::prospero {

/**
 * Reads the DualSense controllers of the logged-in users through libScePad. Each user's first pad
 * gets a slot; the slots are reported as device ids, and a pad that leaves its user is dropped.
 */
class ProsperoInputDriver final : public IInputDriver {
 public:
  ProsperoInputDriver();
  ~ProsperoInputDriver() override;

  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Initialize(IDriverContext& context) override;
  void Shutdown() override;

  u64 GetDeviceRevision() const override;
  void EnumerateDevices(std::vector<PadDevice>& out) override;
  [[nodiscard]] Result<PadState> GetDeviceState(PadDeviceID id) override;
  [[nodiscard]] Result<PadCapabilities> GetDeviceCapabilities(PadDeviceID id) override;
  [[nodiscard]] Result<void> SetDeviceVibration(PadDeviceID id,
                                                const PadVibration& vibration) override;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

/** The module that registers the PS5 input driver under the name "prospero". */
class ProsperoInputProvider final : public IModule, public IDriverModule {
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

}  // namespace rex::hid::prospero
