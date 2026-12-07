/**
 * @file        rex/ui/windowed_app_context_prospero.h
 * @brief       Prospero (PS5) UI loop context
 */

#pragma once

#include <rex/platform.h>

#if REX_PLATFORM_PROSPERO

#include <condition_variable>
#include <mutex>

#include <rex/ui/windowed_app_context.h>

namespace rex::ui {

class ProsperoWindowedAppContext final : public WindowedAppContext {
 public:
  ProsperoWindowedAppContext() = default;
  ~ProsperoWindowedAppContext() override;

  bool Initialize();
  int RunMainMessageLoop();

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

#endif  // REX_PLATFORM_PROSPERO
