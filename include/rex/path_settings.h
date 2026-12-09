/**
 * @file        path_settings.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <filesystem>

#include <rex/platform.h>
#include <rex/setting.h>

namespace rex {

/** The app.* paths that modules read, built on app.root and app.name. */
class REX_API PathSettings final : public SettingOwner {
 public:
  PathSettings();

  REX_SETTING(std::filesystem::path, config_file, "{app.root}/{app.name}.toml", "Config file",
              kInitOnly, kNoSave);
  // The PS5 title folder is read-only, so its writable data lives under /data/<app>.
  REX_SETTING(std::filesystem::path, user_root,
              REX_PLATFORM_PROSPERO ? "/data/{app.name}" : "{app.root}/user",
              "Saves and per player data", kInitOnly);
  // A writable config layered over config_file. Only the PS5 loads it, and its in-game settings
  // save there, so the read-only title config is not written.
  REX_SETTING(std::filesystem::path, user_config_file, "{app.user_root}/{app.name}.toml",
              "User config layered over config_file on PS5", kInitOnly, kNoSave);
  REX_SETTING(std::filesystem::path, cache_root, "{app.user_root}/cache",
              "Shader and pipeline caches, no shader storage when empty", kInitOnly);
};

/** Returns the path settings. The first call registers them. */
REX_API PathSettings& GetPathSettings();

#define REX_PATHS() ::rex::GetPathSettings()

}  // namespace rex
