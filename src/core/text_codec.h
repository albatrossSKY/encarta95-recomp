#pragma once

#include <string>
#include <string_view>

namespace encarta {

// Windows-1252 bytes to wide characters. Matches MultiByteToWideChar(1252, 0, ...):
// the five unassigned bytes (81 8D 8F 90 9D) map to the same code point.
std::wstring cp1252_to_wide(std::string_view s);

// UTF-8 <-> wide strings (UTF-16 where wchar_t is 2 bytes, UTF-32 otherwise).
// Invalid input becomes U+FFFD, like MultiByteToWideChar(CP_UTF8, 0, ...).
std::wstring utf8_to_wide(std::string_view s);
std::string wide_to_utf8(std::wstring_view w);

} // namespace encarta
