#pragma once

#include <string>
#include <string_view>

namespace encarta {

// Windows-1252 bytes to wide characters. Matches MultiByteToWideChar(1252, 0, ...):
// the five unassigned bytes (81 8D 8F 90 9D) map to the same code point.
std::wstring cp1252_to_wide(std::string_view s);

} // namespace encarta
