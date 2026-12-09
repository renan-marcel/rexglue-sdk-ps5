/**
 * @file        texpack/main.cpp
 * @brief       rex-texpack: builds and checks custom texture packs from runtime dumps
 *
 * Experimental. Works on files only: any editor or upscaler can produce the edited images, the
 * tool never calls one.
 *
 * @copyright   Copyright (c) 2026 Recapix
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cstdio>
#include <format>
#include <filesystem>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include <CLI/CLI.hpp>

#include "gpu/custom_texture/dumper.h"
#include "gpu/custom_texture/file_io.h"
#include "gpu/custom_texture/pack_builder.h"

namespace {

// Writes the formatted text and a newline, as std::println does. Used because the host standard
// library may not provide <print>.
template <typename... Args>
void Println(FILE* stream, std::format_string<Args...> fmt, Args&&... args) {
  const std::string text = std::format(fmt, std::forward<Args>(args)...);
  std::fputs(text.c_str(), stream);
  std::fputc('\n', stream);
}

template <typename... Args>
void Println(std::format_string<Args...> fmt, Args&&... args) {
  Println(stdout, fmt, std::forward<Args>(args)...);
}

}  // namespace

namespace ct = rex::gpu::custom_texture;

namespace {

int RunBuild(const std::filesystem::path& dump, const std::filesystem::path& input,
             const std::filesystem::path& output, const std::string& name,
             const std::string& profile_path, const std::string& format, const std::string& mips,
             const std::string& mip_filter, bool skip_hash) {
  ct::BuildOptions options;
  options.dump_directory = dump;
  options.input_directory = input;
  options.output_directory = output;
  options.name = name;
  options.verify_dump_hashes = !skip_hash;
  if (!profile_path.empty()) {
    auto text = ct::ReadWholeFile(profile_path);
    if (!text) {
      Println(stderr, "error: {}", text.error());
      return 2;
    }
    auto profile = ct::ParseBuildProfile(
        std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
    if (!profile) {
      Println(stderr, "error: {}: {}", profile_path, profile.error());
      return 2;
    }
    options.profile = std::move(*profile);
  }
  // Command line settings override the profile defaults, rules still apply on top.
  if (!format.empty()) {
    if (format == "auto") {
      options.profile.defaults.format.reset();
    } else if (auto parsed = ct::ParseFormat(format); parsed && ct::IsPackFormat(*parsed)) {
      options.profile.defaults.format = parsed;
    } else {
      Println(stderr, "error: --format must be auto or BC1 to BC7");
      return 2;
    }
  }
  if (!mips.empty()) {
    auto parsed = ct::ParseMipMode(mips);
    if (!parsed) {
      Println(stderr, "error: --mips must be generate, keep or none");
      return 2;
    }
    options.profile.defaults.mips = *parsed;
  }
  if (!mip_filter.empty()) {
    auto parsed = ct::ParseMipFilter(mip_filter);
    if (!parsed) {
      Println(stderr, "error: --mip-filter must be color, linear or normal");
      return 2;
    }
    options.profile.defaults.mip_filter = *parsed;
  }

  auto report = ct::BuildPack(options);
  if (!report) {
    Println(stderr, "error: {}", report.error());
    return 2;
  }
  for (const ct::BuildItem& item : report->items) {
    switch (item.result) {
      case ct::BuildItem::Result::kBuilt:
        Println("built   {} {}: {}", ct::FormatTextureId(item.id), item.file, item.message);
        break;
      case ct::BuildItem::Result::kFailed:
        Println(stderr, "FAILED  {} {}: {}", ct::FormatTextureId(item.id), item.file,
                     item.message);
        break;
      case ct::BuildItem::Result::kNoSource:
        break;
    }
  }
  Println("{} built, {} failed, {} dumps without an edited image; wrote {}", report->built,
               report->failed, report->no_source,
               (output / std::string(ct::kPackManifestName)).string());
  return report->failed ? 1 : 0;
}

int RunVerifyPack(const std::filesystem::path& pack) {
  std::vector<std::string> warnings;
  auto checks = ct::VerifyPack(pack, &warnings);
  for (const std::string& warning : warnings) {
    Println(stderr, "warning: {}", warning);
  }
  if (!checks) {
    Println(stderr, "error: {}", checks.error());
    return 2;
  }
  rex::u32 failed = 0;
  for (const ct::PackCheck& check : *checks) {
    if (check.error.empty()) {
      Println("ok      {} {}", ct::FormatTextureId(check.id), check.file);
    } else {
      ++failed;
      Println(stderr, "INVALID {} {}: {}", ct::FormatTextureId(check.id), check.file,
                   check.error);
    }
  }
  Println("{} entries, {} invalid, {} skipped while parsing", checks->size(), failed,
               warnings.size());
  return failed || !warnings.empty() ? 1 : 0;
}

int RunVerifyDump(const std::filesystem::path& dump) {
  std::error_code error;
  rex::u32 complete = 0, invalid = 0, orphans = 0;
  std::vector<std::filesystem::path> paths;
  for (std::filesystem::directory_iterator it(dump, error), end; !error && it != end;
       it.increment(error)) {
    paths.push_back(it->path());
  }
  if (error) {
    Println(stderr, "error: cannot list {}: {}", dump.string(), error.message());
    return 2;
  }
  std::sort(paths.begin(), paths.end());
  for (const std::filesystem::path& path : paths) {
    auto id = ct::ParseTextureId(path.stem().string());
    if (!id) {
      continue;
    }
    if (path.extension() == ".toml") {
      if (auto valid = ct::TextureDumper::ValidateDump(dump, *id, true)) {
        ++complete;
      } else {
        ++invalid;
        Println(stderr, "INVALID {}: {}", path.filename().string(), valid.error());
      }
    } else if (path.extension() == ".dds" &&
               !std::filesystem::exists(dump / (path.stem().string() + ".toml"))) {
      // An image without a manifest is from an interrupted dump, the runtime writes it again.
      ++orphans;
      Println(stderr, "INCOMPLETE {}: no manifest", path.filename().string());
    }
  }
  Println("{} complete dumps, {} invalid, {} incomplete", complete, invalid, orphans);
  return invalid || orphans ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  CLI::App app{
      "rex-texpack: builds ReXGlue custom texture packs from texture dumps (experimental)"};
  app.require_subcommand(1);

  std::string dump, input, output, name, profile, format, mips, mip_filter;
  bool skip_hash = false;
  CLI::App* build = app.add_subcommand(
      "build", "Convert edited or upscaled dumps (<id>.png, .dds, .tga, .hdr...) into a pack");
  build->add_option("--dump", dump, "Folder the runtime dumped textures to")->required();
  build->add_option("--input", input, "Folder of edited images named after the dump ids")
      ->required();
  build->add_option("--output", output, "Pack folder to write, pack.toml and textures/")
      ->required();
  build->add_option("--name", name, "Pack name recorded in pack.toml");
  build->add_option("--profile", profile, "TOML profile with [default] and [[rule]] settings");
  build->add_option("--format", format,
                    "Default pack format: auto, BC1, BC2, BC3, BC4, BC5, BC6H "
                    "or BC7");
  build->add_option("--mips", mips, "Default levels: generate, keep or none");
  build->add_option("--mip-filter", mip_filter, "Default mip filter: color, linear or normal");
  build->add_flag("--skip-dump-hash", skip_hash, "Check dump sizes only, not their hashes");

  std::string pack;
  CLI::App* verify_pack = app.add_subcommand("verify-pack", "Check every file of a pack");
  verify_pack->add_option("--pack", pack, "Pack folder holding pack.toml")->required();

  std::string verify_dump_dir;
  CLI::App* verify_dump =
      app.add_subcommand("verify-dump", "Check dump manifests and find incomplete dumps");
  verify_dump->add_option("--dump", verify_dump_dir, "Dump folder")->required();

  CLI11_PARSE(app, argc, argv);

  if (build->parsed()) {
    return RunBuild(dump, input, output, name, profile, format, mips, mip_filter, skip_hash);
  }
  if (verify_pack->parsed()) {
    return RunVerifyPack(pack);
  }
  if (verify_dump->parsed()) {
    return RunVerifyDump(verify_dump_dir);
  }
  return 2;
}
