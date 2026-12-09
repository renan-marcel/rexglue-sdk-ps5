/**
 * @file        base/utf8_prospero.cpp
 * @brief       PS5 (Prospero) code page conversion.
 *
 * The PS5 libc has no iconv, so Shift-JIS (code page 932) cannot be converted by the POSIX path.
 * The POSIX code already returns the input unchanged when no converter exists, and that is the
 * behaviour here. The only caller is the title's debug text output, which then passes the bytes
 * through as they arrive. UTF-8 is unaffected: the platform strings are UTF-8 everywhere else.
 */

#include <rex/platform.h>
#if REX_PLATFORM_PROSPERO

#include <string>

#include <rex/string/text.h>

namespace rex::string {

std::string ShiftJISToUTF8(const std::string_view source) {
  return std::string(source);
}

std::string UTF8ToShiftJIS(const std::string_view source) {
  return std::string(source);
}

}  // namespace rex::string

#endif  // REX_PLATFORM_PROSPERO
