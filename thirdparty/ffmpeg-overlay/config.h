#if defined(WIN32) || defined(_WIN32)
#if defined(__aarch64__) || defined(_M_ARM64)
#include "config_windows_aarch64.h"
#else
#include "config_windows_x86_64.h"
#endif
#elif defined(__APPLE__) && defined(__MACH__)
#if defined(__aarch64__) || defined(__arm64__)
#include "config_macos_aarch64.h"
#else
#include "config_macos_x86_64.h"
#endif
#elif defined(__gnu_linux__)
#if defined(__aarch64__)
#include "config_linux_aarch64.h"
#else
#include "config_linux_x86_64.h"
#endif
#elif defined(__ANDROID__)
#if defined(__aarch64__)
#include "config_android_aarch64.h"
#elif defined(__amd64__) || defined(__x86_64__)
#include "config_android_x86_64.h"
#else
#error "android arch unsupported"
#endif
#elif defined(__PROSPERO__)
#include "config_linux_x86_64.h"
#undef HAVE_MALLOC_H
#define HAVE_MALLOC_H 0
#undef HAVE_MEMALIGN
#define HAVE_MEMALIGN 0
#undef HAVE_SYS_SELECT_H
#define HAVE_SYS_SELECT_H 1
#undef HAVE_ARC4RANDOM
#define HAVE_ARC4RANDOM 1
#undef CONFIG_ICONV
#define CONFIG_ICONV 0
#else
#error "no config"
#endif
