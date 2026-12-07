/**
 * @file        ui/window_prospero.cpp
 * @brief       Prospero (PS5) VK_KHR_display window and UI loop
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <rex/logging.h>
#include <rex/ui/surface_prospero.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context_prospero.h>

#include <ps5platform/klog.h>

#include <atomic>
#include <chrono>
#include <cstdlib>

extern "C" int sceSystemServiceHideSplashScreen(void);

namespace rex::ui {

ProsperoWindowedAppContext::~ProsperoWindowedAppContext() = default;

bool ProsperoWindowedAppContext::Initialize() {
  (void)ps5_klog_capture_stderr("[Dead Space 2] ");
  (void)sceSystemServiceHideSplashScreen();
  return true;
}

void ProsperoWindowedAppContext::NotifyUILoopOfPendingFunctions() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
  }
  cv_.notify_one();
}

void ProsperoWindowedAppContext::PlatformQuitFromUIThread() {
  std::lock_guard<std::mutex> lock(mutex_);
  quit_ = true;
}

int ProsperoWindowedAppContext::RunMainMessageLoop() {
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait_for(lock, std::chrono::milliseconds(8), [this] { return pending_ || quit_; });
      pending_ = false;
      if (quit_) {
        return EXIT_SUCCESS;
      }
    }
    ExecutePendingFunctionsFromUIThread();
    if (HasQuitFromUIThread()) {
      return EXIT_SUCCESS;
    }
  }
}

namespace {
constexpr uint32_t kDisplayWidth = 1920;
constexpr uint32_t kDisplayHeight = 1080;
}  // namespace

class WindowProspero final : public Window {
 public:
  WindowProspero(WindowedAppContext& app_context, const std::string_view title, uint32_t w,
                 uint32_t h)
      : Window(app_context, title, w ? w : kDisplayWidth, h ? h : kDisplayHeight),
        width_(kDisplayWidth),
        height_(kDisplayHeight) {}

  ~WindowProspero() override { EnterDestructor(); }

  void* GetNativeWindowHandle() const override {
    return reinterpret_cast<void*>(static_cast<uintptr_t>(1));
  }

 protected:
  bool OpenImpl() override {
    WindowDestructionReceiver destruction_receiver(this);
    OnActualSizeUpdate(width_, height_, destruction_receiver);
    if (destruction_receiver.IsWindowDestroyed()) {
      return true;
    }
    OnFocusUpdate(true, destruction_receiver);
    REXLOG_INFO("WindowProspero: VK_KHR_display target open ({}x{})", width_, height_);
    return true;
  }

  void RequestCloseImpl() override {
    WindowDestructionReceiver destruction_receiver(this);
    OnBeforeClose(destruction_receiver);
    if (destruction_receiver.IsWindowDestroyed()) {
      return;
    }
    OnAfterClose();
  }

  std::unique_ptr<Surface> CreateSurfaceImpl(Surface::TypeFlags allowed_types) override {
    if (!(allowed_types & Surface::kTypeFlag_DisplayKHR)) {
      return nullptr;
    }
    return std::make_unique<DisplayKHRSurface>(width_, height_);
  }

  void RequestPaintImpl() override {
    if (paint_pending_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    app_context().CallInUIThreadDeferred([this] {
      paint_pending_.store(false, std::memory_order_release);
      OnPaint();
    });
  }

 private:
  uint32_t width_;
  uint32_t height_;
  std::atomic<bool> paint_pending_{false};
};

std::unique_ptr<Window> Window::Create(WindowedAppContext& app_context,
                                       const std::string_view title, uint32_t desired_logical_width,
                                       uint32_t desired_logical_height) {
  return std::make_unique<WindowProspero>(app_context, title, desired_logical_width,
                                          desired_logical_height);
}

}  // namespace rex::ui
