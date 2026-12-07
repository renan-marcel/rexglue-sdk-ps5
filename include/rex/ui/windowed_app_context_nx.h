/**
 * @file        rex/ui/windowed_app_context_nx.h
 * @brief       Horizon (NX) UI loop + nn::vi window (N2, 2026-10-06)
 *
 * The thread that constructs NXWindowedAppContext is the UI thread; it must call RunMainLoop()
 * (pending UI functions, coalesced paint requests) until QuitFromUIThread().  One window: an
 * nn::vi layer on the default display, presented through VK_NN_vi_surface.
 */

#pragma once

#include <rex/platform.h>

#if REX_PLATFORM_NX

#include <atomic>
#include <condition_variable>
#include <mutex>

#include <rex/ui/windowed_app_context.h>

namespace rex::ui {

class NXWindowedAppContext final : public WindowedAppContext {
 public:
  NXWindowedAppContext() = default;
  ~NXWindowedAppContext() override;

  // Runs until QuitFromUIThread. Wakes on posted functions; otherwise ticks every 16 ms.
  void RunMainLoop();

 protected:
  void NotifyUILoopOfPendingFunctions() override;
  void PlatformQuitFromUIThread() override;

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool pending_ = false;
  bool quit_ = false;
};

}  // namespace rex::ui

#endif  // REX_PLATFORM_NX
