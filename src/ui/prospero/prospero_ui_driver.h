/**
 * @file        ui/prospero/prospero_ui_driver.h
 * @brief       PS5 UI driver: one display, presented through VK_KHR_display
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <condition_variable>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/driver_registration.h>
#include <rex/module.h>
#include <rex/ui/ui_driver.h>

namespace rex::ui::prospero {

/**
 * The PS5 has no window system. The title owns one display at the size below, and the graphics
 * driver presents to it through a VK_KHR_display surface created from the native window this driver
 * hands out. Dialogs, mouse capture and the window manager calls have no PS5 equivalent here, so
 * they do nothing or report that they are unavailable.
 */
class ProsperoUIDriver final : public IUIDriver {
 public:
  std::string_view GetName() const override;
  [[nodiscard]] Result<void> Initialize(IDriverContext& context) override;
  void Shutdown() override;

  bool HasDisplay() const override;
  [[nodiscard]] Result<void> OpenWindow(const WindowConfig& config) override;
  void CloseUIWindow() override;
  void SetTitle(std::string_view title) override;
  void SetSize(u32 width, u32 height) override;
  void SetLimits(u32 min_width, u32 min_height, ui::AspectRatio ratio) override;
  void SetFullscreen(bool fullscreen, bool exclusive, i32 monitor, u32 mode_width,
                     u32 mode_height) override;
  void RaiseWindow() override;
  void SetCursorShape(bool visible, CursorShape shape) override;
  void SetPointerMode(PointerMode mode) override;
  void CaptureMouse(bool captured) override;
  f32 GetContentScale() const override;
  ui::WindowSize GetWindowSize() const override;
  bool HasFocus() const override;
  void SetTextInputActive(bool active) override;
  [[nodiscard]] Result<NativeWindow> GetNativeWindow() const override;
  bool WaitEvents(IUIEventListener& listener, u32 timeout_ms) override;
  void WakeUp() override;
  [[nodiscard]] Result<u32> ShowMessageBox(MessageType type, std::string_view title,
                                           std::string_view body,
                                           std::span<const std::string> buttons) override;
  [[nodiscard]] Result<std::vector<std::filesystem::path>> ShowFileDialog(
      const ui::FileDialogConfig& config) override;
  std::vector<ui::Monitor> GetDisplays() override;
  std::vector<platform::HostLocale> GetPreferredLocales() override;
  std::string GetClipboardText() override;
  void SetClipboardText(std::string_view text) override;

 private:
  mutable std::mutex mutex_;
  std::condition_variable wake_cv_;
  bool window_open_ = false;
  bool wake_requested_ = false;
  bool quit_requested_ = false;
  std::string clipboard_;
};

/** The module that registers the PS5 UI driver under the name "prospero". */
class ProsperoUIProvider final : public IModule, public IDriverModule {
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

}  // namespace rex::ui::prospero
