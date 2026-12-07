#include <rex/platform.h>
#include <rex/platform/dynlib.h>

static_assert(REX_PLATFORM_LINUX || REX_PLATFORM_MAC || REX_PLATFORM_PROSPERO,
              "This file is POSIX-only");

#if !REX_PLATFORM_PROSPERO
#include <dlfcn.h>
#endif

namespace rex::platform {

DynamicLibrary::~DynamicLibrary() {
  Close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept : handle_(other.handle_) {
  other.handle_ = nullptr;
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
  if (this != &other) {
    Close();
    handle_ = other.handle_;
    other.handle_ = nullptr;
  }
  return *this;
}

bool DynamicLibrary::Load(const std::filesystem::path& path, SymbolResolution mode) {
#if REX_PLATFORM_PROSPERO
  (void)path;
  (void)mode;
  return false;
#else
  Close();
  int flags = (mode == SymbolResolution::kImmediate) ? RTLD_NOW : RTLD_LAZY;
  handle_ = dlopen(path.c_str(), flags);
  return handle_ != nullptr;
#endif
}

void DynamicLibrary::Close() {
#if !REX_PLATFORM_PROSPERO
  if (handle_) {
    dlclose(handle_);
    handle_ = nullptr;
  }
#else
  handle_ = nullptr;
#endif
}

void* DynamicLibrary::GetRawSymbol(const char* name) const {
#if REX_PLATFORM_PROSPERO
  (void)name;
  return nullptr;
#else
  if (!handle_)
    return nullptr;
  return dlsym(handle_, name);
#endif
}

}  // namespace rex::platform
