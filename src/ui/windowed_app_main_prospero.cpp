/**
 * @file        ui/windowed_app_main_prospero.cpp
 * @brief       Entry point for ReXGlue windowed applications on Prospero (PS5)
 */

#include <rex/platform.h>
static_assert(REX_PLATFORM_PROSPERO, "This file is Prospero-only");

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_prospero.h>

extern "C" {
int sceSystemServiceLoadExec(const char* path, const char* const* argv);
int sceKernelUsleep(uint32_t microseconds);
}

namespace {

[[noreturn]] void ProsperoExitTitle() {
  rex::FlushLogging();
  (void)sceSystemServiceLoadExec("exit", nullptr);
  for (;;) {
    sceKernelUsleep(100000);
  }
}

int RunWindowedApp(int argc, char** argv) {
  auto remaining = rex::cvar::Init(argc, argv);
  rex::cvar::ApplyEnvironment();
  rex::InitLoggingEarly();

  int result = EXIT_FAILURE;
  {
    rex::ui::ProsperoWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      return EXIT_FAILURE;
    }

    std::unique_ptr<rex::ui::WindowedApp> app = rex::ui::GetWindowedAppCreator()(app_context);
    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    const size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    result = app->OnInitialize() ? app_context.RunMainMessageLoop() : EXIT_FAILURE;
    app->InvokeOnDestroy();
  }
  return result;
}

}  // namespace

int main(int argc, char* argv[]) {
  (void)RunWindowedApp(argc, argv);
  ProsperoExitTitle();
}
