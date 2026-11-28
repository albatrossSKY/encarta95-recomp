#include "core/text_codec.h"

namespace encarta {

namespace {

// Code points for bytes 0x80..0x9F; every other byte maps to itself.
constexpr wchar_t kCp1252High[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
};

} // namespace

std::wstring cp1252_to_wide(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back((c >= 0x80 && c <= 0x9F) ? kCp1252High[c - 0x80] : static_cast<wchar_t>(c));
    }
    return out;
}

} // namespace encarta
