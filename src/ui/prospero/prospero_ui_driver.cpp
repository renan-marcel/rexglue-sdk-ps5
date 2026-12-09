/**
 * @file        ui/prospero/prospero_ui_driver.cpp
 * @brief       PS5 UI driver: one display, presented through VK_KHR_display
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "ui/prospero/prospero_ui_driver.h"

#include <array>
#include <chrono>
#include <format>
#include <memory>

#include <ps5platform/klog.h>
#include <rex/logging/log_category.h>
#include <rex/platform.h>

extern "C" int sceSystemServiceHideSplashScreen(void);

namespace rex::ui::prospero {

namespace {

// The PS5 video output runs at 1080p for the title. The display mode must match it, and the
// graphics driver fails the surface when no 1920x1080 mode exists.
constexpr u32 kDisplayWidth = 1920;
constexpr u32 kDisplayHeight = 1080;
constexpr f32 kRefreshRate = 60.0f;

std::unique_ptr<IDriver> CreateDriver() {
  return std::make_unique<ProsperoUIDriver>();
}

constexpr std::array<DriverRegistration, 1> kDrivers = {
    DriverRegistration{DriverType::kUI, "prospero", {}, &CreateDriver}};

}  // namespace

std::string_view ProsperoUIDriver::GetName() const {
  return "prospero";
}

Result<void> ProsperoUIDriver::Initialize(IDriverContext&) {
  // Mirror the console log into the stderr capture so the title's log reaches the host log.
  (void)ps5_klog_capture_stderr("[rexglue] ");
  return Ok();
}

void ProsperoUIDriver::Shutdown() {
  CloseUIWindow();
}

bool ProsperoUIDriver::HasDisplay() const {
  return true;
}

Result<void> ProsperoUIDriver::OpenWindow(const WindowConfig& config) {
  std::lock_guard lock(mutex_);
  if (window_open_) {
    return Err(ErrorCategory::kRuntime, "the display is already open");
  }
  if (config.width != kDisplayWidth || config.height != kDisplayHeight) {
    REXUI_INFO("PS5 display: the title asked for {}x{}, the display is {}x{}", config.width,
               config.height, kDisplayWidth, kDisplayHeight);
  }
  window_open_ = true;
  quit_requested_ = false;
  // Hide the system splash screen now that the title has a picture to show.
  (void)sceSystemServiceHideSplashScreen();
  return Ok();
}

void ProsperoUIDriver::CloseUIWindow() {
  {
    std::lock_guard lock(mutex_);
    window_open_ = false;
    quit_requested_ = true;
  }
  wake_cv_.notify_all();
}

void ProsperoUIDriver::SetTitle(std::string_view) {}

void ProsperoUIDriver::SetSize(u32, u32) {
  // The display has one size, so a size request does not change it.
}

void ProsperoUIDriver::SetLimits(u32, u32, ui::AspectRatio) {}

void ProsperoUIDriver::SetFullscreen(bool, bool, i32, u32, u32) {
  // The display is always fullscreen.
}

void ProsperoUIDriver::RaiseWindow() {}

void ProsperoUIDriver::SetCursorShape(bool, CursorShape) {}

void ProsperoUIDriver::SetPointerMode(PointerMode) {}

void ProsperoUIDriver::CaptureMouse(bool) {}

f32 ProsperoUIDriver::GetContentScale() const {
  return 1.0f;
}

ui::WindowSize ProsperoUIDriver::GetWindowSize() const {
  return ui::WindowSize{kDisplayWidth, kDisplayHeight};
}

bool ProsperoUIDriver::HasFocus() const {
  // The title always has the display.
  std::lock_guard lock(mutex_);
  return window_open_;
}

void ProsperoUIDriver::SetTextInputActive(bool) {}

Result<NativeWindow> ProsperoUIDriver::GetNativeWindow() const {
  NativeWindow window;
  window.type = NativeWindow::Type::kDisplayKHR;
  return window;
}

bool ProsperoUIDriver::WaitEvents(IUIEventListener&, u32 timeout_ms) {
  std::unique_lock lock(mutex_);
  if (timeout_ms > 0) {
    wake_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this] { return wake_requested_ || quit_requested_; });
  }
  wake_requested_ = false;
  return !quit_requested_;
}

void ProsperoUIDriver::WakeUp() {
  {
    std::lock_guard lock(mutex_);
    wake_requested_ = true;
  }
  wake_cv_.notify_all();
}

Result<u32> ProsperoUIDriver::ShowMessageBox(MessageType, std::string_view title,
                                             std::string_view body,
                                             std::span<const std::string>) {
  // Without a dialog the message still reaches the log, so it is not lost.
  REXUI_WARN("PS5 message box '{}' not shown: {}", title, body);
  return Err<u32>(ErrorCategory::kNotImplemented, "message boxes are not available on PS5");
}

Result<std::vector<std::filesystem::path>> ProsperoUIDriver::ShowFileDialog(
    const ui::FileDialogConfig&) {
  return Err<std::vector<std::filesystem::path>>(ErrorCategory::kNotImplemented,
                                                 "file dialogs are not available on PS5");
}

std::vector<ui::Monitor> ProsperoUIDriver::GetDisplays() {
  ui::Monitor monitor;
  monitor.index = 0;
  monitor.name = "PS5 display";
  monitor.width = kDisplayWidth;
  monitor.height = kDisplayHeight;
  monitor.refresh_rate = kRefreshRate;
  monitor.content_scale = 1.0f;
  return {monitor};
}

std::vector<platform::HostLocale> ProsperoUIDriver::GetPreferredLocales() {
  // The system language is not read yet, so the title falls back to its default locale.
  return {};
}

std::string ProsperoUIDriver::GetClipboardText() {
  std::lock_guard lock(mutex_);
  return clipboard_;
}

void ProsperoUIDriver::SetClipboardText(std::string_view text) {
  std::lock_guard lock(mutex_);
  clipboard_ = std::string(text);
}

std::string_view ProsperoUIProvider::GetName() const {
  return "rexui-prospero";
}

Result<void> ProsperoUIProvider::Connect(IInterfaceFactory&) {
  return Ok();
}

void ProsperoUIProvider::Disconnect() {}

Result<void> ProsperoUIProvider::Init() {
  return Ok();
}

void ProsperoUIProvider::Shutdown() {}

std::span<const DriverRegistration> ProsperoUIProvider::GetDrivers() const {
  return kDrivers;
}

}  // namespace rex::ui::prospero
