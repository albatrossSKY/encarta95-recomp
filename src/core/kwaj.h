#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace encarta {

struct KwajHeader {
    uint16_t comp_method = 0;   // 0=none, 1=XOR 0xFF, 2=SZDD, 3=LZH, 4=MS-ZIP
    uint16_t data_offset = 0;
    uint16_t header_flags = 0;
    bool has_uncomp_len = false;
    uint32_t uncomp_len = 0;
    std::string filename;
    std::string extension;
};

class KwajDecompressor {
public:
    static bool is_kwaj(const uint8_t* data, size_t size);
    static bool parse_header(const uint8_t* data, size_t size, KwajHeader& hdr);

    // Decompresses a KWAJ buffer into `out`. If the input is not KWAJ, returns false.
    static bool decompress(const uint8_t* data, size_t size, std::vector<uint8_t>& out);
    static bool decompress(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
        return decompress(in.data(), in.size(), out);
    }

    // Convenience: if data starts with KWAJ magic, decompresses it; otherwise copies raw bytes.
    static bool decompress_if_needed(const uint8_t* data, size_t size, std::vector<uint8_t>& out);
};

} // namespace encarta
