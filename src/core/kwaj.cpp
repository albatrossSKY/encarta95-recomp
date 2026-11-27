#include "core/kwaj.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace encarta {

namespace {

constexpr uint8_t kKwajMagic[8] = {'K', 'W', 'A', 'J', 0x88, 0xF0, 0x27, 0xD1};

inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

// MSB-first bitstream reader matching ENCART95.EXE Seg 67:0x12b8
class MsbBitReader {
public:
    MsbBitReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool eof() const { return pos_ >= size_ && bits_ == 0; }

    int read_bits(int n) {
        if (n == 0) return 0;
        while (bits_ < n) {
            if (pos_ >= size_) {
                if (bits_ == 0) return -1;
                // Pad remaining bits with 0 only if we still have partial bits
                buf_ <<= 8;
                bits_ += 8;
                overread_ += 8;
            } else {
                buf_ = (buf_ << 8) | data_[pos_++];
                bits_ += 8;
            }
        }
        if (overread_ >= 8 && bits_ - n < overread_) {
            return -1;
        }
        bits_ -= n;
        return static_cast<int>((buf_ >> bits_) & ((1u << n) - 1u));
    }

    int peek_bits(int n) {
        while (bits_ < n) {
            if (pos_ < size_) {
                buf_ = (buf_ << 8) | data_[pos_++];
                bits_ += 8;
            } else {
                buf_ <<= 8;
                bits_ += 8;
                overread_ += 8;
            }
        }
        return static_cast<int>((buf_ >> (bits_ - n)) & ((1u << n) - 1u));
    }

    void consume(int n) {
        bits_ -= n;
    }

    bool valid_after(int n) const {
        return (bits_ - n) >= overread_;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    uint32_t buf_ = 0;
    int bits_ = 0;
    int overread_ = 0;
};

// Canonical Huffman decoder matching ENCART95.EXE Seg 67:0x10aa / 0x1506
struct HuffTable {
    static constexpr int kMaxBits = 16;
    std::array<uint16_t, kMaxBits + 1> first_code{};
    std::array<uint16_t, kMaxBits + 1> count{};
    std::array<uint16_t, kMaxBits + 1> offset{};
    std::vector<uint16_t> symbols;
    int max_len = 0;
    bool empty = true;

    bool build(const std::vector<uint8_t>& lens) {
        first_code.fill(0);
        count.fill(0);
        offset.fill(0);
        symbols.clear();
        max_len = 0;
        empty = true;

        int total = 0;
        for (uint8_t l : lens) {
            if (l > kMaxBits) return false;
            if (l > 0) {
                count[l]++;
                total++;
                if (l > max_len) max_len = l;
            }
        }
        if (total == 0) return true;
        empty = false;

        uint32_t code = 0;
        uint16_t off = 0;
        for (int b = 1; b <= max_len; ++b) {
            code <<= 1;
            first_code[b] = static_cast<uint16_t>(code);
            offset[b] = off;
            code += count[b];
            off = static_cast<uint16_t>(off + count[b]);
        }

        symbols.resize(total);
        auto next_off = offset;
        for (size_t sym = 0; sym < lens.size(); ++sym) {
            uint8_t l = lens[sym];
            if (l > 0) {
                symbols[next_off[l]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    int decode(MsbBitReader& br) const {
        if (empty) return 0;
        uint32_t code = 0;
        for (int len = 1; len <= max_len; ++len) {
            int bit = br.read_bits(1);
            if (bit < 0) return -1;
            code = (code << 1) | static_cast<uint32_t>(bit);
            if (count[len] > 0 && code >= first_code[len]) {
                uint32_t idx = code - first_code[len];
                if (idx < count[len]) {
                    return symbols[offset[len] + idx];
                }
            }
        }
        return -1;
    }
};

// 1:1 reimplementation of ENCART95.EXE Seg 67:0x1380 (read_lens)
bool read_kwaj_lens(MsbBitReader& br, int type, int num_syms, std::vector<uint8_t>& lens) {
    lens.assign(num_syms, 0);
    switch (type) {
        case 0: {
            int bits = 0;
            int tmp = num_syms;
            while ((tmp >>= 1) != 0) ++bits;
            std::fill(lens.begin(), lens.end(), static_cast<uint8_t>(bits));
            return true;
        }
        case 1: {
            int v = br.read_bits(4);
            if (v < 0) return false;
            uint8_t prev = static_cast<uint8_t>(v);
            lens[0] = prev;
            for (int i = 1; i < num_syms; ++i) {
                int b1 = br.read_bits(1);
                if (b1 < 0) return false;
                if (b1 != 0) {
                    int b2 = br.read_bits(1);
                    if (b2 < 0) return false;
                    if (b2 == 0) {
                        prev = static_cast<uint8_t>((prev + 1) & 0x0F);
                    } else {
                        int nv = br.read_bits(4);
                        if (nv < 0) return false;
                        prev = static_cast<uint8_t>(nv);
                    }
                }
                lens[i] = prev;
            }
            return true;
        }
        case 2: {
            int v = br.read_bits(4);
            if (v < 0) return false;
            uint8_t prev = static_cast<uint8_t>(v);
            lens[0] = prev;
            for (int i = 1; i < num_syms; ++i) {
                int sel = br.read_bits(2);
                if (sel < 0) return false;
                if (sel == 3) {
                    int nv = br.read_bits(4);
                    if (nv < 0) return false;
                    prev = static_cast<uint8_t>(nv);
                } else {
                    prev = static_cast<uint8_t>((prev + (sel - 1)) & 0x0F);
                }
                lens[i] = prev;
            }
            return true;
        }
        case 3: {
            int pairs = (num_syms + 1) / 2;
            for (int i = 0; i < pairs; ++i) {
                int byte = br.read_bits(8);
                if (byte < 0) return false;
                lens[i * 2] = static_cast<uint8_t>((byte >> 4) & 0x0F);
                if (i * 2 + 1 < num_syms) {
                    lens[i * 2 + 1] = static_cast<uint8_t>(byte & 0x0F);
                }
            }
            return true;
        }
        default:
            return false;
    }
}

bool decompress_szdd(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    uint8_t win[4096];
    std::memset(win, 0x20, sizeof(win));
    int wpos = 4096 - 16;
    size_t pos = 0;
    while (pos < len) {
        uint8_t flags = src[pos++];
        for (int bit = 0; bit < 8 && pos < len; ++bit) {
            if (flags & (1 << bit)) {
                uint8_t b = src[pos++];
                out.push_back(b);
                win[wpos] = b;
                wpos = (wpos + 1) & 4095;
            } else {
                if (pos + 1 >= len) break;
                uint8_t b1 = src[pos++];
                uint8_t b2 = src[pos++];
                int match_pos = b1 | ((b2 & 0xF0) << 4);
                int match_len = (b2 & 0x0F) + 3;
                for (int i = 0; i < match_len; ++i) {
                    uint8_t b = win[(match_pos + i) & 4095];
                    out.push_back(b);
                    win[wpos] = b;
                    wpos = (wpos + 1) & 4095;
                }
            }
        }
    }
    return true;
}

// 1:1 reimplementation of ENCART95.EXE Seg 67:0x16c0..0x1c0c (KWAJ Method 3 LZH)
bool decompress_lzh(const uint8_t* src, size_t len, const KwajHeader& hdr, std::vector<uint8_t>& out) {
    if (len < 3) return false;

    int t_ml1    = (src[0] >> 4) & 0x0F;
    int t_ml2    = (src[0]     ) & 0x0F;
    int t_litlen = (src[1] >> 4) & 0x0F;
    int t_off    = (src[1]     ) & 0x0F;
    int t_lit    = (src[2] >> 4) & 0x0F;

    MsbBitReader br(src + 3, len - 3);

    std::vector<uint8_t> lens;
    HuffTable h_ml1, h_ml2, h_litlen, h_off, h_lit;

    if (!read_kwaj_lens(br, t_ml1, 16, lens) || !h_ml1.build(lens)) return false;
    if (!read_kwaj_lens(br, t_ml2, 16, lens) || !h_ml2.build(lens)) return false;
    if (!read_kwaj_lens(br, t_litlen, 32, lens) || !h_litlen.build(lens)) return false;
    if (!read_kwaj_lens(br, t_off, 64, lens) || !h_off.build(lens)) return false;
    if (!read_kwaj_lens(br, t_lit, 256, lens) || !h_lit.build(lens)) return false;

    if (hdr.has_uncomp_len && hdr.uncomp_len > 0) {
        out.reserve(hdr.uncomp_len);
    }

    uint8_t win[4096];
    std::memset(win, 0x20, sizeof(win));
    int wpos = 0;
    bool use_ml2 = false;

    while (true) {
        if (hdr.has_uncomp_len && out.size() >= hdr.uncomp_len) break;

        int type = use_ml2 ? h_ml2.decode(br) : h_ml1.decode(br);
        if (type < 0) break;

        if (type > 0) {
            // LZ match (length = type + 2)
            use_ml2 = false;
            int off_hi = h_off.decode(br);
            if (off_hi < 0) break;
            int off_lo = br.read_bits(6);
            if (off_lo < 0) break;
            int dist = (off_hi << 6) | off_lo;
            int src_pos = (wpos - dist) & 0x0FFF;
            int match_len = type + 2;

            for (int i = 0; i < match_len; ++i) {
                if (hdr.has_uncomp_len && out.size() >= hdr.uncomp_len) break;
                uint8_t b = win[(src_pos + i) & 0x0FFF];
                out.push_back(b);
                win[wpos] = b;
                wpos = (wpos + 1) & 0x0FFF;
            }
        } else {
            // Literal run (length = sym + 1, range 1..32)
            int lsym = h_litlen.decode(br);
            if (lsym < 0) break;
            int lit_len = lsym + 1;
            use_ml2 = (lit_len != 32);

            for (int i = 0; i < lit_len; ++i) {
                if (hdr.has_uncomp_len && out.size() >= hdr.uncomp_len) break;
                int ch = h_lit.decode(br);
                if (ch < 0) return !out.empty();
                uint8_t b = static_cast<uint8_t>(ch);
                out.push_back(b);
                win[wpos] = b;
                wpos = (wpos + 1) & 0x0FFF;
            }
        }
    }
    return true;
}

} // namespace

bool KwajDecompressor::is_kwaj(const uint8_t* data, size_t size) {
    return data && size >= 14 && std::memcmp(data, kKwajMagic, 8) == 0;
}

bool KwajDecompressor::parse_header(const uint8_t* data, size_t size, KwajHeader& hdr) {
    if (!is_kwaj(data, size)) return false;
    hdr = {};
    hdr.comp_method = rd_u16(data + 8);
    hdr.data_offset = rd_u16(data + 10);
    hdr.header_flags = rd_u16(data + 12);
    if (hdr.data_offset > size) return false;

    size_t p = 14;
    if (hdr.header_flags & 0x0001) {
        if (p + 4 > size) return false;
        hdr.has_uncomp_len = true;
        hdr.uncomp_len = rd_u32(data + p);
        p += 4;
    }
    if (hdr.header_flags & 0x0002) {
        if (p + 2 > size) return false;
        p += 2;
    }
    if (hdr.header_flags & 0x0004) {
        if (p + 2 > size) return false;
        uint16_t extra = rd_u16(data + p);
        p += 2 + extra;
        if (p > size) return false;
    }
    if (hdr.header_flags & 0x0008) {
        size_t start = p;
        while (p < size && data[p] != 0) ++p;
        hdr.filename.assign(reinterpret_cast<const char*>(data + start), p - start);
        if (p < size) ++p;
    }
    if (hdr.header_flags & 0x0010) {
        size_t start = p;
        while (p < size && data[p] != 0) ++p;
        hdr.extension.assign(reinterpret_cast<const char*>(data + start), p - start);
        if (p < size) ++p;
    }
    return true;
}

bool KwajDecompressor::decompress(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    KwajHeader hdr;
    if (!parse_header(data, size, hdr)) return false;
    out.clear();

    const uint8_t* payload = data + hdr.data_offset;
    size_t payload_len = size - hdr.data_offset;

    switch (hdr.comp_method) {
        case 0: // Stored uncompressed
            out.assign(payload, payload + payload_len);
            return true;
        case 1: // Stored XOR 0xFF
            out.resize(payload_len);
            for (size_t i = 0; i < payload_len; ++i) out[i] = payload[i] ^ 0xFF;
            return true;
        case 2: // SZDD LZSS
            return decompress_szdd(payload, payload_len, out);
        case 3: // LZH (LZ + 5 canonical Huffman tables)
            return decompress_lzh(payload, payload_len, hdr, out);
        default:
            return false;
    }
}

bool KwajDecompressor::decompress_if_needed(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    if (is_kwaj(data, size)) {
        return decompress(data, size, out);
    }
    out.assign(data, data + size);
    return true;
}

} // namespace encarta
