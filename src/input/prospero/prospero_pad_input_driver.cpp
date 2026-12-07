/**
 * @file        input/prospero/prospero_pad_input_driver.cpp
 * @brief       Prospero (PS5) libScePad DualSense input driver
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/input/input.h>
#include <rex/input/prospero/prospero_pad_input_driver.h>
#include <rex/logging.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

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

namespace rex::input::prospero {

namespace {

constexpr size_t kMaxPads = 4;
constexpr uint64_t kBaseDeviceId = 0x50533530ull;  // "PS50"
constexpr int32_t kVibrationCompatible = 2;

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

int16_t ConvertAxis(uint8_t raw, bool invert) {
  int32_t centered = static_cast<int32_t>(raw) - 128;
  if (invert) {
    centered = -centered;
  }
  int32_t scaled = centered * 256;
  if (scaled > 32767) {
    scaled = 32767;
  } else if (scaled < -32768) {
    scaled = -32768;
  }
  return static_cast<int16_t>(scaled);
}

class ProsperoPadInputDriver final : public InputDriver {
 public:
  ProsperoPadInputDriver() : InputDriver(nullptr, 0) {
    for (auto& slot : slots_) {
      ResetSlot(slot);
    }
  }

  ~ProsperoPadInputDriver() override {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& slot : slots_) {
      if (slot.handle >= 0 && slot.owned) {
        (void)scePadClose(slot.handle);
      }
      ResetSlot(slot);
    }
  }

  X_STATUS Setup() override {
    std::lock_guard<std::mutex> lock(mutex_);
    (void)sceUserServiceInitialize(nullptr);
    if (scePadInit() < 0) {
      REXLOG_WARN("ProsperoPad: scePadInit failed");
      return X_STATUS_SUCCESS;
    }
    service_ready_ = true;
    int32_t initial_user = -1;
    if (sceUserServiceGetInitialUser(&initial_user) >= 0 && initial_user >= 0) {
      (void)OpenSlotLocked(0, initial_user);
    }
    ScanUsersLocked(true);
    return X_STATUS_SUCCESS;
  }

  void EnumerateDevices(std::vector<DeviceInfo>& out) override {
    std::lock_guard<std::mutex> lock(mutex_);
    ScanUsersLocked(false);
    for (size_t i = 0; i < kMaxPads; ++i) {
      if (slots_[i].handle < 0) {
        continue;
      }
      DeviceInfo info;
      info.id = static_cast<DeviceId>(kBaseDeviceId + i);
      info.name = "DualSense Wireless Controller";
      info.guid = "prospero-pad-" + std::to_string(i);
      info.synthetic = false;
      out.push_back(std::move(info));
    }
  }

  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override {
    std::lock_guard<std::mutex> lock(mutex_);
    PadSlot* slot = SlotForDeviceLocked(id);
    if (!slot || slot->handle < 0) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }

    Ps5PadSample samples[64]{};
    const int count = scePadRead(slot->handle, samples, 64);
    if (count < 0) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    for (int i = 0; i < count && i < 64; ++i) {
      const Ps5PadSample& s = samples[i];
      slot->connected = (s.connected != 0);
      if (slot->connected && !(s.buttons & kPadIntercepted)) {
        slot->last = s;
      }
    }
    if (!slot->connected) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }

    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = ++slot->packet_number;
      if (is_active()) {
        const uint32_t b = slot->last.buttons;
        uint16_t xb = 0;
        if (b & kPadCross)
          xb |= X_INPUT_GAMEPAD_A;
        if (b & kPadCircle)
          xb |= X_INPUT_GAMEPAD_B;
        if (b & kPadSquare)
          xb |= X_INPUT_GAMEPAD_X;
        if (b & kPadTriangle)
          xb |= X_INPUT_GAMEPAD_Y;
        if (b & kPadL1)
          xb |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
        if (b & kPadR1)
          xb |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
        if (b & kPadL3)
          xb |= X_INPUT_GAMEPAD_LEFT_THUMB;
        if (b & kPadR3)
          xb |= X_INPUT_GAMEPAD_RIGHT_THUMB;
        if (b & kPadOptions)
          xb |= X_INPUT_GAMEPAD_START;
        if (b & kPadTouchPad)
          xb |= X_INPUT_GAMEPAD_BACK;
        if (b & kPadUp)
          xb |= X_INPUT_GAMEPAD_DPAD_UP;
        if (b & kPadDown)
          xb |= X_INPUT_GAMEPAD_DPAD_DOWN;
        if (b & kPadLeft)
          xb |= X_INPUT_GAMEPAD_DPAD_LEFT;
        if (b & kPadRight)
          xb |= X_INPUT_GAMEPAD_DPAD_RIGHT;

        out_state->gamepad.buttons = xb;
        out_state->gamepad.left_trigger = slot->last.l2;
        out_state->gamepad.right_trigger = slot->last.r2;
        out_state->gamepad.thumb_lx = ConvertAxis(slot->last.left_x, false);
        out_state->gamepad.thumb_ly = ConvertAxis(slot->last.left_y, true);
        out_state->gamepad.thumb_rx = ConvertAxis(slot->last.right_x, false);
        out_state->gamepad.thumb_ry = ConvertAxis(slot->last.right_y, true);
      }
    }
    return X_ERROR_SUCCESS;
  }

  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                 X_INPUT_CAPABILITIES* out_caps) override {
    (void)flags;
    std::lock_guard<std::mutex> lock(mutex_);
    PadSlot* slot = SlotForDeviceLocked(id);
    if (!slot || slot->handle < 0) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    if (out_caps) {
      std::memset(out_caps, 0, sizeof(*out_caps));
      out_caps->type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
      out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
      out_caps->gamepad.buttons = 0xF3FF;
      out_caps->gamepad.left_trigger = 0xFF;
      out_caps->gamepad.right_trigger = 0xFF;
      out_caps->gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
      out_caps->gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
      out_caps->gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
      out_caps->gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
      out_caps->vibration.left_motor_speed = 0xFFFFu;
      out_caps->vibration.right_motor_speed = 0xFFFFu;
    }
    return X_ERROR_SUCCESS;
  }

  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override {
    std::lock_guard<std::mutex> lock(mutex_);
    PadSlot* slot = SlotForDeviceLocked(id);
    if (!slot || slot->handle < 0) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    uint8_t motors[2] = {0, 0};
    if (vibration && is_active()) {
      motors[0] = static_cast<uint8_t>(uint16_t(vibration->left_motor_speed) >> 8);
      motors[1] = static_cast<uint8_t>(uint16_t(vibration->right_motor_speed) >> 8);
    }
    (void)scePadSetVibration(slot->handle, motors);
    return X_ERROR_SUCCESS;
  }

  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                              X_INPUT_KEYSTROKE* out_keystroke) override {
    (void)flags;
    (void)out_keystroke;
    std::lock_guard<std::mutex> lock(mutex_);
    PadSlot* slot = SlotForDeviceLocked(id);
    return (slot && slot->handle >= 0) ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
  }

 private:
  struct PadSlot {
    int32_t user_id = -1;
    int32_t handle = -1;
    bool owned = false;
    bool connected = true;
    uint32_t packet_number = 0;
    Ps5PadSample last{};
  };

  static void ResetSlot(PadSlot& slot) {
    slot = PadSlot{};
    slot.last.left_x = 128;
    slot.last.left_y = 128;
    slot.last.right_x = 128;
    slot.last.right_y = 128;
  }

  PadSlot* SlotForDeviceLocked(DeviceId id) {
    const uint64_t raw_id = static_cast<uint64_t>(id);
    if (raw_id < kBaseDeviceId || raw_id >= kBaseDeviceId + kMaxPads) {
      return nullptr;
    }
    return &slots_[static_cast<size_t>(raw_id - kBaseDeviceId)];
  }

  bool OpenSlotLocked(size_t index, int32_t user_id) {
    PadSlot& slot = slots_[index];
    ResetSlot(slot);
    bool owned = true;
    int32_t handle = scePadOpen(user_id, 0, 0, nullptr);
    if (handle < 0) {
      owned = false;
      handle = scePadGetHandle(user_id, 0, 0);
    }
    if (handle < 0) {
      return false;
    }
    (void)scePadSetVibrationMode(handle, kVibrationCompatible);
    slot.user_id = user_id;
    slot.handle = handle;
    slot.owned = owned;
    slot.connected = true;
    REXLOG_INFO("ProsperoPad: opened controller slot {} for user {} (handle={})", index, user_id,
                handle);
    return true;
  }

  void ScanUsersLocked(bool force) {
    if (!service_ready_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && now < next_scan_) {
      return;
    }
    next_scan_ = now + std::chrono::seconds(1);

    if (slots_[0].handle < 0) {
      int32_t initial_user = -1;
      if (sceUserServiceGetInitialUser(&initial_user) >= 0 && initial_user >= 0) {
        (void)OpenSlotLocked(0, initial_user);
      }
    }

    Ps5UserList list{{-1, -1, -1, -1}};
    if (sceUserServiceGetLoginUserIdList(&list) < 0) {
      return;
    }
    for (size_t s = 1; s < kMaxPads; ++s) {
      if (slots_[s].handle < 0) {
        continue;
      }
      bool still_in = false;
      for (int32_t u : list.user_id) {
        if (u >= 0 && u == slots_[s].user_id) {
          still_in = true;
          break;
        }
      }
      if (!still_in) {
        if (slots_[s].owned) {
          (void)scePadClose(slots_[s].handle);
        }
        ResetSlot(slots_[s]);
      }
    }
    for (int32_t u : list.user_id) {
      if (u < 0) {
        continue;
      }
      bool known = false;
      for (const auto& slot : slots_) {
        if (slot.handle >= 0 && slot.user_id == u) {
          known = true;
          break;
        }
      }
      if (known) {
        continue;
      }
      for (size_t s = 0; s < kMaxPads; ++s) {
        if (slots_[s].handle < 0) {
          (void)OpenSlotLocked(s, u);
          break;
        }
      }
    }
  }

  std::mutex mutex_;
  bool service_ready_ = false;
  std::chrono::steady_clock::time_point next_scan_{};
  std::array<PadSlot, kMaxPads> slots_{};
};

}  // namespace

std::unique_ptr<InputDriver> CreateProsperoPadInputDriver() {
  return std::make_unique<ProsperoPadInputDriver>();
}

}  // namespace rex::input::prospero
