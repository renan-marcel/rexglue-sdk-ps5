/**
 * @file        hid/prospero/prospero_pad_input_driver.cpp
 * @brief       PS5 controllers through libScePad
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "hid/prospero/prospero_pad_input_driver.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>

#include <rex/driver.h>
#include <rex/logging/log_category.h>

extern "C" {
struct Ps5UserList {
  int32_t user_id[4];
};
int sceUserServiceInitialize(const void* params);
int sceUserServiceGetInitialUser(int32_t* user_id);
int sceUserServiceGetLoginUserIdList(Ps5UserList* list);
int scePadInit(void);
int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void* params);
int scePadGetHandle(int32_t user_id, int32_t port_type, int32_t index);
int scePadRead(int32_t handle, void* samples, int32_t capacity);
int scePadClose(int32_t handle);
int scePadSetVibrationMode(int32_t handle, int32_t mode);
int scePadSetVibration(int32_t handle, const void* vibration);
}

namespace rex::hid::prospero {

namespace {

constexpr size_t kMaxPads = 4;
// Device ids are "PS50" plus the slot index.
constexpr u64 kBaseDeviceId = 0x50533530ull;
// Vibration mode 2 is the compatible mode, which takes the motor bytes directly.
constexpr int32_t kVibrationCompatible = 2;
constexpr int32_t kSampleBatch = 64;
// Full-resolution values reported as the capabilities of a DualSense.
constexpr u16 kSupportedButtons = 0xFBFF;  // Every PadButton except the guide button.
constexpr u8 kFullTrigger = 255;
constexpr i16 kFullStick = 32767;
constexpr u16 kFullMotor = 0xFFFF;
// DualSense USB ids.
constexpr u16 kSonyVendor = 0x054C;
constexpr u16 kDualSenseProduct = 0x0CE6;
constexpr std::chrono::seconds kUserScanInterval{1};

// The sample the PS5 pad library writes on each poll (120 bytes).
enum Ps5PadButtons : uint32_t {
  kPadL3 = 0x000002,
  kPadR3 = 0x000004,
  kPadOptions = 0x000008,
  kPadUp = 0x000010,
  kPadRight = 0x000020,
  kPadDown = 0x000040,
  kPadLeft = 0x000080,
  kPadL1 = 0x000400,
  kPadR1 = 0x000800,
  kPadTriangle = 0x001000,
  kPadCircle = 0x002000,
  kPadCross = 0x004000,
  kPadSquare = 0x008000,
  kPadTouchPad = 0x100000,
  // Set while another application has the pad, such as the system overlay. Those samples do not
  // reach the title.
  kPadIntercepted = 0x80000000u,
};

struct Ps5PadSample {
  uint32_t buttons;
  uint8_t left_x;
  uint8_t left_y;
  uint8_t right_x;
  uint8_t right_y;
  uint8_t l2;
  uint8_t r2;
  uint8_t reserved[66];
  int32_t connected;
  uint64_t timestamp_us;
  uint8_t extension[16];
  uint8_t connected_count;
  uint8_t remaining[15];
};
static_assert(sizeof(Ps5PadSample) == 120, "PS5 pad samples must be 120 bytes");
static_assert(offsetof(Ps5PadSample, connected) == 0x4C, "connected offset must be 0x4C");
static_assert(offsetof(Ps5PadSample, timestamp_us) == 0x50, "timestamp_us offset must be 0x50");

// Maps a centered 0..255 stick axis to a signed 16-bit axis. The vertical axes are inverted so up
// is positive, as on the other pads.
i16 ConvertAxis(uint8_t raw, bool invert) {
  i32 centered = static_cast<i32>(raw) - 128;
  if (invert) {
    centered = -centered;
  }
  return static_cast<i16>(std::clamp(centered * 256, -32768, 32767));
}

u16 ConvertButtons(uint32_t b) {
  u16 out = 0;
  if (b & kPadCross) {
    out |= kPadA;
  }
  if (b & kPadCircle) {
    out |= kPadB;
  }
  if (b & kPadSquare) {
    out |= kPadX;
  }
  if (b & kPadTriangle) {
    out |= kPadY;
  }
  if (b & kPadL1) {
    out |= kPadLeftShoulder;
  }
  if (b & kPadR1) {
    out |= kPadRightShoulder;
  }
  if (b & kPadL3) {
    out |= kPadLeftThumb;
  }
  if (b & kPadR3) {
    out |= kPadRightThumb;
  }
  if (b & kPadOptions) {
    out |= kPadStart;
  }
  if (b & kPadTouchPad) {
    out |= kPadBack;
  }
  if (b & kPadUp) {
    out |= kPadDPadUp;
  }
  if (b & kPadDown) {
    out |= kPadDPadDown;
  }
  if (b & kPadLeft) {
    out |= kPadDPadLeft;
  }
  if (b & kPadRight) {
    out |= kPadDPadRight;
  }
  return out;
}

// One controller. A slot is open while handle is valid.
struct PadSlot {
  int32_t user_id = -1;
  int32_t handle = -1;
  // True when this driver opened the handle and must close it. A handle taken from the system
  // belongs to the system.
  bool owned = false;
  bool connected = true;
  Ps5PadSample last{};
};

void ResetSlot(PadSlot& slot) {
  slot = PadSlot{};
  slot.last.left_x = 128;
  slot.last.left_y = 128;
  slot.last.right_x = 128;
  slot.last.right_y = 128;
}

PadDeviceID DeviceIdForSlot(size_t index) {
  return PadDeviceID{kBaseDeviceId + index};
}

// Returns the slot a device id names, or null when the id is not one of the pads.
PadSlot* SlotForDevice(std::array<PadSlot, kMaxPads>& slots, PadDeviceID id) {
  if (id.value < kBaseDeviceId || id.value >= kBaseDeviceId + kMaxPads) {
    return nullptr;
  }
  return &slots[static_cast<size_t>(id.value - kBaseDeviceId)];
}

std::unique_ptr<IDriver> CreateDriver() {
  return std::make_unique<ProsperoInputDriver>();
}

constexpr std::array<DriverRegistration, 1> kDrivers = {
    DriverRegistration{DriverType::kInput, "prospero", {}, &CreateDriver}};

}  // namespace

struct ProsperoInputDriver::State {
  std::mutex mutex;
  bool service_ready = false;
  std::chrono::steady_clock::time_point next_scan{};
  std::array<PadSlot, kMaxPads> slots{};
  // Changes whenever a controller is added or removed, so the input system enumerates again.
  std::atomic<u64> revision{0};

  void OpenSlot(size_t index, int32_t user_id) {
    PadSlot& slot = slots[index];
    ResetSlot(slot);
    bool owned = true;
    int32_t handle = scePadOpen(user_id, 0, 0, nullptr);
    if (handle < 0) {
      // The user already has a pad open, so take the handle the system holds for it.
      owned = false;
      handle = scePadGetHandle(user_id, 0, 0);
    }
    if (handle < 0) {
      return;
    }
    (void)scePadSetVibrationMode(handle, kVibrationCompatible);
    slot.user_id = user_id;
    slot.handle = handle;
    slot.owned = owned;
    slot.connected = true;
    revision.fetch_add(1, std::memory_order_acq_rel);
    REXHID_INFO("PS5 pad: opened slot {} for user {} (handle {})", index, user_id, handle);
  }

  void CloseSlot(size_t index) {
    PadSlot& slot = slots[index];
    if (slot.handle < 0) {
      return;
    }
    if (slot.owned) {
      (void)scePadClose(slot.handle);
    }
    ResetSlot(slot);
    revision.fetch_add(1, std::memory_order_acq_rel);
  }

  void OpenInitialUser() {
    int32_t initial_user = -1;
    if (sceUserServiceGetInitialUser(&initial_user) >= 0 && initial_user >= 0) {
      OpenSlot(0, initial_user);
    }
  }

  // Opens a slot for each newly logged-in user and closes the slots of users who left. Scanning
  // is rate limited unless forced.
  void ScanUsers(bool force) {
    if (!service_ready) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && now < next_scan) {
      return;
    }
    next_scan = now + kUserScanInterval;
    if (slots[0].handle < 0) {
      OpenInitialUser();
    }
    Ps5UserList list{{-1, -1, -1, -1}};
    if (sceUserServiceGetLoginUserIdList(&list) < 0) {
      return;
    }
    // Slot 0 belongs to the initial user and is kept.
    for (size_t s = 1; s < kMaxPads; ++s) {
      if (slots[s].handle < 0) {
        continue;
      }
      const int32_t user = slots[s].user_id;
      const bool still_in = std::ranges::find(list.user_id, user) != std::end(list.user_id);
      if (!still_in) {
        CloseSlot(s);
      }
    }
    for (const int32_t user : list.user_id) {
      if (user < 0) {
        continue;
      }
      const bool known = std::ranges::any_of(
          slots, [user](const PadSlot& slot) { return slot.handle >= 0 && slot.user_id == user; });
      if (known) {
        continue;
      }
      for (size_t s = 0; s < kMaxPads; ++s) {
        if (slots[s].handle < 0) {
          OpenSlot(s, user);
          break;
        }
      }
    }
  }
};

ProsperoInputDriver::ProsperoInputDriver() : state_(std::make_unique<State>()) {}

ProsperoInputDriver::~ProsperoInputDriver() {
  Shutdown();
}

std::string_view ProsperoInputDriver::GetName() const {
  return "prospero";
}

Result<void> ProsperoInputDriver::Initialize(IDriverContext&) {
  std::lock_guard lock(state_->mutex);
  (void)sceUserServiceInitialize(nullptr);
  if (scePadInit() < 0) {
    // Without the pad library the title runs with no controllers, as the other input drivers do.
    REXHID_WARN("PS5 pad: scePadInit failed, no controllers will be read");
    return Ok();
  }
  state_->service_ready = true;
  state_->OpenInitialUser();
  state_->ScanUsers(true);
  return Ok();
}

void ProsperoInputDriver::Shutdown() {
  if (!state_) {
    return;
  }
  std::lock_guard lock(state_->mutex);
  for (size_t s = 0; s < kMaxPads; ++s) {
    state_->CloseSlot(s);
  }
  state_->service_ready = false;
}

u64 ProsperoInputDriver::GetDeviceRevision() const {
  return state_->revision.load(std::memory_order_acquire);
}

void ProsperoInputDriver::EnumerateDevices(std::vector<PadDevice>& out) {
  out.clear();
  std::lock_guard lock(state_->mutex);
  state_->ScanUsers(false);
  for (size_t i = 0; i < kMaxPads; ++i) {
    if (state_->slots[i].handle < 0) {
      continue;
    }
    PadDevice device;
    device.id = DeviceIdForSlot(i);
    device.name = "DualSense Wireless Controller";
    device.info.type = PadType::kPS5;
    device.info.vendor = kSonyVendor;
    device.info.product = kDualSenseProduct;
    out.push_back(std::move(device));
  }
}

Result<PadState> ProsperoInputDriver::GetDeviceState(PadDeviceID id) {
  std::lock_guard lock(state_->mutex);
  PadSlot* slot = SlotForDevice(state_->slots, id);
  if (!slot || slot->handle < 0) {
    return Err<PadState>(ErrorCategory::kNotFound, "PS5 pad is not connected");
  }
  std::array<Ps5PadSample, kSampleBatch> samples{};
  const int32_t count = scePadRead(slot->handle, samples.data(), kSampleBatch);
  if (count < 0) {
    return Err<PadState>(ErrorCategory::kNotFound, "PS5 pad is not connected");
  }
  // Keep the newest sample the title may see. A sample flagged as intercepted is skipped, so the
  // title keeps the last state it had instead of seeing the overlay's presses.
  for (int32_t i = 0; i < count && i < kSampleBatch; ++i) {
    const Ps5PadSample& sample = samples[static_cast<size_t>(i)];
    slot->connected = sample.connected != 0;
    if (slot->connected && !(sample.buttons & kPadIntercepted)) {
      slot->last = sample;
    }
  }
  if (!slot->connected) {
    return Err<PadState>(ErrorCategory::kNotFound, "PS5 pad is not connected");
  }
  PadState state;
  state.buttons = ConvertButtons(slot->last.buttons);
  state.left_trigger = slot->last.l2;
  state.right_trigger = slot->last.r2;
  state.thumb_lx = ConvertAxis(slot->last.left_x, false);
  state.thumb_ly = ConvertAxis(slot->last.left_y, true);
  state.thumb_rx = ConvertAxis(slot->last.right_x, false);
  state.thumb_ry = ConvertAxis(slot->last.right_y, true);
  return state;
}

Result<PadCapabilities> ProsperoInputDriver::GetDeviceCapabilities(PadDeviceID id) {
  std::lock_guard lock(state_->mutex);
  const PadSlot* slot = SlotForDevice(state_->slots, id);
  if (!slot || slot->handle < 0) {
    return Err<PadCapabilities>(ErrorCategory::kNotFound, "PS5 pad is not connected");
  }
  PadCapabilities caps;
  caps.supported.buttons = kSupportedButtons;
  caps.supported.left_trigger = kFullTrigger;
  caps.supported.right_trigger = kFullTrigger;
  caps.supported.thumb_lx = kFullStick;
  caps.supported.thumb_ly = kFullStick;
  caps.supported.thumb_rx = kFullStick;
  caps.supported.thumb_ry = kFullStick;
  caps.motors.left_motor = kFullMotor;
  caps.motors.right_motor = kFullMotor;
  return caps;
}

Result<void> ProsperoInputDriver::SetDeviceVibration(PadDeviceID id,
                                                     const PadVibration& vibration) {
  std::lock_guard lock(state_->mutex);
  const PadSlot* slot = SlotForDevice(state_->slots, id);
  if (!slot || slot->handle < 0) {
    return Err(ErrorCategory::kNotFound, "PS5 pad is not connected");
  }
  // The pad takes one byte per motor, the high byte of the title's 16-bit speed.
  const std::array<uint8_t, 2> motors = {static_cast<uint8_t>(vibration.left_motor >> 8),
                                         static_cast<uint8_t>(vibration.right_motor >> 8)};
  if (scePadSetVibration(slot->handle, motors.data()) < 0) {
    return Err(ErrorCategory::kPlatform, "the PS5 pad refused the vibration");
  }
  return Ok();
}

std::string_view ProsperoInputProvider::GetName() const {
  return "rexhid-prospero";
}

Result<void> ProsperoInputProvider::Connect(IInterfaceFactory&) {
  return Ok();
}

void ProsperoInputProvider::Disconnect() {}

Result<void> ProsperoInputProvider::Init() {
  return Ok();
}

void ProsperoInputProvider::Shutdown() {}

std::span<const DriverRegistration> ProsperoInputProvider::GetDrivers() const {
  return kDrivers;
}

}  // namespace rex::hid::prospero
