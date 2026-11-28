#include "core/media_decoders.h"
#include "core/kwaj.h"
#include "core/m12_archive.h"

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <msacm.h>
#else
#include <gsm.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace encarta {

namespace {

inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline int16_t rd_i16(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16(p));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
inline int32_t rd_i32(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32(p));
}
inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// WinHelp / SHG compressed unsigned short/long readers
uint16_t rd_cword(const uint8_t*& p, const uint8_t* end) {
    if (p >= end) return 0;
    uint8_t b = *p++;
    if (b & 1) {
        if (p >= end) return b >> 1;
        uint8_t b2 = *p++;
        return static_cast<uint16_t>(((b | (b2 << 8)) >> 1));
    }
    return static_cast<uint16_t>(b >> 1);
}

uint32_t rd_cdword(const uint8_t*& p, const uint8_t* end) {
    if (p + 2 > end) return 0;
    uint16_t w = rd_u16(p);
    p += 2;
    if (w & 1) {
        if (p + 2 > end) return w >> 1;
        uint16_t w2 = rd_u16(p);
        p += 2;
        return ((static_cast<uint32_t>(w2) << 16) | w) >> 1;
    }
    return w >> 1;
}

void shg_rle_decompress(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    size_t p = 0;
    while (p < len) {
        uint8_t ctrl = src[p++];
        if (ctrl & 0x80) {
            size_t count = ctrl & 0x7F;
            if (p + count > len) count = len - p;
            out.insert(out.end(), src + p, src + p + count);
            p += count;
        } else {
            size_t count = ctrl;
            if (p >= len) break;
            uint8_t val = src[p++];
            out.insert(out.end(), count, val);
        }
    }
}

bool decode_dib_raw(const uint8_t* data, size_t size, ImageBGRA& out) {
    if (!data || size < 16) return false;

    size_t info_off = 0;
    size_t bits_off = 0;
    bool has_file_hdr = (data[0] == 'B' && data[1] == 'M');
    if (has_file_hdr) {
        if (size < 26) return false;
        bits_off = rd_u32(data + 10);
        info_off = 14;
    }

    if (info_off + 4 > size) return false;
    uint32_t hdr_size = rd_u32(data + info_off);
    int width = 0, height = 0;
    uint16_t bpp = 0;
    uint32_t compression = 0;
    uint32_t clr_used = 0;
    bool top_down = false;
    size_t pal_off = info_off + hdr_size;
    size_t pal_entry_size = 4;

    if (hdr_size == 12) {
        // BITMAPCOREHEADER
        if (info_off + 12 > size) return false;
        width = rd_u16(data + info_off + 4);
        height = rd_u16(data + info_off + 6);
        bpp = rd_u16(data + info_off + 10);
        pal_entry_size = 3;
    } else if (hdr_size >= 40) {
        if (info_off + 40 > size) return false;
        width = rd_i32(data + info_off + 4);
        height = rd_i32(data + info_off + 8);
        bpp = rd_u16(data + info_off + 14);
        compression = rd_u32(data + info_off + 16);
        clr_used = rd_u32(data + info_off + 32);
        if (height < 0) {
            top_down = true;
            height = -height;
        }
    } else {
        return false;
    }

    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) return false;

    uint32_t num_colors = 0;
    if (bpp <= 8) {
        num_colors = clr_used ? clr_used : (1u << bpp);
        if (num_colors > 256) num_colors = 256;
    }

    uint8_t palette[256][4]{};
    if (num_colors > 0) {
        if (pal_off + num_colors * pal_entry_size > size) {
            num_colors = static_cast<uint32_t>((size > pal_off ? size - pal_off : 0) / pal_entry_size);
        }
        for (uint32_t i = 0; i < num_colors; ++i) {
            const uint8_t* pe = data + pal_off + i * pal_entry_size;
            palette[i][0] = pe[0]; // B
            palette[i][1] = pe[1]; // G
            palette[i][2] = pe[2]; // R
            palette[i][3] = 255;
        }
    }

    if (!has_file_hdr || bits_off == 0 || bits_off >= size) {
        bits_off = pal_off + num_colors * pal_entry_size;
    }
    if (bits_off > size) return false;

    const uint8_t* src = data + bits_off;
    size_t src_len = size - bits_off;

    out.width = width;
    out.height = height;
    out.pixels.assign(static_cast<size_t>(width) * height * 4, 0);

    auto set_px = [&](int x, int y, uint8_t b, uint8_t g, uint8_t r, uint8_t a = 255) {
        if (x < 0 || x >= width || y < 0 || y >= height) return;
        int dy = top_down ? y : (height - 1 - y);
        uint8_t* dst = out.pixels.data() + (static_cast<size_t>(dy) * width + x) * 4;
        dst[0] = b; dst[1] = g; dst[2] = r; dst[3] = a;
    };

    if (compression == 0 /* BI_RGB */) {
        size_t stride = ((static_cast<size_t>(width) * bpp + 31) / 32) * 4;
        for (int y = 0; y < height; ++y) {
            size_t row_off = static_cast<size_t>(y) * stride;
            if (row_off >= src_len) break;
            const uint8_t* row = src + row_off;
            size_t avail = src_len - row_off;

            if (bpp == 8) {
                int cols = static_cast<int>(std::min<size_t>(width, avail));
                for (int x = 0; x < cols; ++x) {
                    const auto& c = palette[row[x]];
                    set_px(x, y, c[0], c[1], c[2], 255);
                }
            } else if (bpp == 4) {
                for (int x = 0; x < width; ++x) {
                    size_t bi = static_cast<size_t>(x) >> 1;
                    if (bi >= avail) break;
                    uint8_t idx = (x & 1) ? (row[bi] & 0x0F) : (row[bi] >> 4);
                    const auto& c = palette[idx];
                    set_px(x, y, c[0], c[1], c[2], 255);
                }
            } else if (bpp == 1) {
                for (int x = 0; x < width; ++x) {
                    size_t bi = static_cast<size_t>(x) >> 3;
                    if (bi >= avail) break;
                    uint8_t idx = (row[bi] >> (7 - (x & 7))) & 1;
                    const auto& c = palette[idx];
                    set_px(x, y, c[0], c[1], c[2], 255);
                }
            } else if (bpp == 24) {
                for (int x = 0; x < width; ++x) {
                    if (static_cast<size_t>(x) * 3 + 2 >= avail) break;
                    set_px(x, y, row[x * 3], row[x * 3 + 1], row[x * 3 + 2], 255);
                }
            } else if (bpp == 32) {
                for (int x = 0; x < width; ++x) {
                    if (static_cast<size_t>(x) * 4 + 3 >= avail) break;
                    set_px(x, y, row[x * 4], row[x * 4 + 1], row[x * 4 + 2], 255);
                }
            } else if (bpp == 16) {
                for (int x = 0; x < width; ++x) {
                    if (static_cast<size_t>(x) * 2 + 1 >= avail) break;
                    uint16_t v = rd_u16(row + x * 2);
                    uint8_t r = static_cast<uint8_t>(((v >> 10) & 31) * 255 / 31);
                    uint8_t g = static_cast<uint8_t>(((v >> 5) & 31) * 255 / 31);
                    uint8_t b = static_cast<uint8_t>((v & 31) * 255 / 31);
                    set_px(x, y, b, g, r, 255);
                }
            }
        }
        return true;
    }

    if (compression == 1 /* BI_RLE8 */ && bpp == 8) {
        // Fill with palette[0] first in case of delta jumps
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                set_px(x, y, palette[0][0], palette[0][1], palette[0][2], 255);

        int x = 0, y = 0;
        size_t p = 0;
        while (p + 1 < src_len && y < height) {
            uint8_t count = src[p++];
            uint8_t val = src[p++];
            if (count > 0) {
                const auto& c = palette[val];
                for (int i = 0; i < count; ++i) {
                    set_px(x++, y, c[0], c[1], c[2], 255);
                }
            } else {
                if (val == 0) { // EOL
                    x = 0;
                    ++y;
                } else if (val == 1) { // EOB
                    break;
                } else if (val == 2) { // Delta
                    if (p + 1 >= src_len) break;
                    x += src[p++];
                    y += src[p++];
                } else { // Absolute mode
                    for (int i = 0; i < val && p < src_len; ++i) {
                        const auto& c = palette[src[p++]];
                        set_px(x++, y, c[0], c[1], c[2], 255);
                    }
                    if (val & 1) {
                        if (p < src_len) ++p; // word align
                    }
                }
            }
        }
        return true;
    }

    if (compression == 2 /* BI_RLE4 */ && bpp == 4) {
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                set_px(x, y, palette[0][0], palette[0][1], palette[0][2], 255);

        int x = 0, y = 0;
        size_t p = 0;
        while (p + 1 < src_len && y < height) {
            uint8_t count = src[p++];
            uint8_t val = src[p++];
            if (count > 0) {
                uint8_t i0 = val >> 4;
                uint8_t i1 = val & 0x0F;
                for (int i = 0; i < count; ++i) {
                    const auto& c = palette[(i & 1) ? i1 : i0];
                    set_px(x++, y, c[0], c[1], c[2], 255);
                }
            } else {
                if (val == 0) {
                    x = 0;
                    ++y;
                } else if (val == 1) {
                    break;
                } else if (val == 2) {
                    if (p + 1 >= src_len) break;
                    x += src[p++];
                    y += src[p++];
                } else {
                    int nbytes = (val + 1) / 2;
                    for (int i = 0; i < val; ++i) {
                        size_t bi = p + (i / 2);
                        if (bi >= src_len) break;
                        uint8_t idx = (i & 1) ? (src[bi] & 0x0F) : (src[bi] >> 4);
                        const auto& c = palette[idx];
                        set_px(x++, y, c[0], c[1], c[2], 255);
                    }
                    p += nbytes;
                    if (nbytes & 1) ++p;
                }
            }
        }
        return true;
    }

    return false;
}

// MS-ADPCM adaptation table (standard Microsoft ADPCM specification)
constexpr int16_t kMsAdpcmAdaptTable[16] = {
    230, 230, 230, 230, 307, 409, 512, 614,
    768, 614, 512, 409, 307, 230, 230, 230
};
constexpr int16_t kMsAdpcmDefaultCoef1[7] = {256, 512, 0, 192, 240, 460, 392};
constexpr int16_t kMsAdpcmDefaultCoef2[7] = {0, -256, 0, 64, 0, -208, -232};

// IMA ADPCM tables
constexpr int kImaIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};
constexpr int kImaStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

inline float lanczos3(float x) {
    if (x == 0.0f) return 1.0f;
    float ax = std::fabs(x);
    if (ax >= 3.0f) return 0.0f;
    constexpr float kPi = 3.14159265358979323846f;
    float px = kPi * ax;
    return (std::sin(px) / px) * (std::sin(px / 3.0f) / (px / 3.0f));
}

} // namespace

bool MediaDecoders::decode_dib(const uint8_t* data, size_t size, ImageBGRA& out) {
    if (!data || size < 16) return false;
    if (KwajDecompressor::is_kwaj(data, size)) {
        std::vector<uint8_t> decomp;
        if (!KwajDecompressor::decompress(data, size, decomp)) return false;
        return decode_dib_raw(decomp.data(), decomp.size(), out);
    }
    return decode_dib_raw(data, size, out);
}

bool MediaDecoders::decode_shg(const uint8_t* data, size_t size, ImageBGRA& out_img, std::vector<ShgHotspot>& out_hotspots) {
    out_hotspots.clear();
    if (!data || size < 12) return false;
    uint16_t magic = rd_u16(data);
    if (magic != 0x506C && magic != 0x706C) return false; // "lp" or "lP"
    uint16_t num_objs = rd_u16(data + 2);
    if (num_objs == 0 || 4 + num_objs * 4 > size) return false;

    uint32_t obj_off = rd_u32(data + 4);
    if (obj_off + 2 >= size) return false;

    const uint8_t* p = data + obj_off;
    const uint8_t* end = data + size;

    uint8_t pic_type = *p++;
    uint8_t packing = *p++;
    if (pic_type != 5 && pic_type != 6) return false; // 5=DDB, 6=DIB

    uint32_t x_dpi = rd_cdword(p, end); (void)x_dpi;
    uint32_t y_dpi = rd_cdword(p, end); (void)y_dpi;
    uint16_t planes = rd_cword(p, end);
    uint16_t bpp = rd_cword(p, end);
    uint32_t width = rd_cdword(p, end);
    uint32_t height = rd_cdword(p, end);
    uint32_t colors_used = rd_cdword(p, end);
    uint32_t colors_imp = rd_cdword(p, end); (void)colors_imp;
    uint32_t comp_size = rd_cdword(p, end);
    uint32_t hotspot_size = rd_cdword(p, end);
    if (p + 8 > end) return false;
    uint32_t comp_off = rd_u32(p); p += 4;
    uint32_t hotspot_off = rd_u32(p); p += 4;

    if (planes == 0) planes = 1;
    uint32_t pal_count = 0;
    if (pic_type == 6 && bpp <= 8) {
        pal_count = colors_used ? colors_used : (1u << bpp);
        if (pal_count > 256) pal_count = 256;
    }

    if (p + pal_count * 4 > end) return false;
    const uint8_t* pal_ptr = p;

    // Decompress bitmap pixel data
    size_t abs_comp_off = obj_off + comp_off;
    if (abs_comp_off + comp_size > size) return false;
    const uint8_t* cdata = data + abs_comp_off;

    std::vector<uint8_t> step1, pixels;
    if (packing == 0) {
        pixels.assign(cdata, cdata + comp_size);
    } else if (packing == 1) {
        shg_rle_decompress(cdata, comp_size, pixels);
    } else if (packing == 2) {
        M12Archive::lz77_decompress(cdata, comp_size, pixels);
    } else if (packing == 3) {
        M12Archive::lz77_decompress(cdata, comp_size, step1);
        shg_rle_decompress(step1.data(), step1.size(), pixels);
    } else {
        return false;
    }

    // Reconstruct a standard DIB header + palette + pixels and feed decode_dib_raw!
    std::vector<uint8_t> dib;
    dib.resize(40 + pal_count * 4 + pixels.size(), 0);
    auto wr_u16 = [](uint8_t* d, uint16_t v) { d[0] = v & 0xFF; d[1] = v >> 8; };
    auto wr_u32 = [](uint8_t* d, uint32_t v) {
        d[0] = v & 0xFF; d[1] = (v >> 8) & 0xFF; d[2] = (v >> 16) & 0xFF; d[3] = (v >> 24) & 0xFF;
    };
    wr_u32(dib.data() + 0, 40);
    wr_u32(dib.data() + 4, width);
    wr_u32(dib.data() + 8, height);
    wr_u16(dib.data() + 12, planes);
    wr_u16(dib.data() + 14, bpp);
    wr_u32(dib.data() + 16, 0); // BI_RGB
    wr_u32(dib.data() + 32, pal_count);
    if (pal_count > 0) {
        std::memcpy(dib.data() + 40, pal_ptr, pal_count * 4);
    }
    std::memcpy(dib.data() + 40 + pal_count * 4, pixels.data(), pixels.size());

    if (!decode_dib_raw(dib.data(), dib.size(), out_img)) return false;

    // Parse hotspot table if present (format: 1 byte 0x01, uint16 count, uint32 macro_len, count*15-byte structs, strings)
    if (hotspot_size > 7 && obj_off + hotspot_off + hotspot_size <= size) {
        const uint8_t* hp = data + obj_off + hotspot_off;
        const uint8_t* hend = hp + hotspot_size;
        if (hp[0] == 1 && hp + 7 <= hend) {
            uint16_t hcnt = rd_u16(hp + 1);
            uint32_t macro_len = rd_u32(hp + 3);
            const uint8_t* rec = hp + 7;
            const uint8_t* str_base = rec + static_cast<size_t>(hcnt) * 15 + macro_len;
            const uint8_t* sp = str_base;
            for (uint16_t i = 0; i < hcnt && rec + 15 <= hend; ++i, rec += 15) {
                ShgHotspot hs;
                hs.type = rec[0];
                hs.x = rd_u16(rec + 3);
                hs.y = rd_u16(rec + 5);
                hs.width = rd_u16(rec + 7);
                hs.height = rd_u16(rec + 9);
                hs.hash = rd_u32(rec + 11);
                if (sp < hend) {
                    const uint8_t* s1 = sp;
                    while (sp < hend && *sp != 0) ++sp;
                    hs.label.assign(reinterpret_cast<const char*>(s1), sp - s1);
                    if (sp < hend) ++sp;
                    const uint8_t* s2 = sp;
                    while (sp < hend && *sp != 0) ++sp;
                    hs.target.assign(reinterpret_cast<const char*>(s2), sp - s2);
                    if (sp < hend) ++sp;
                }
                out_hotspots.push_back(std::move(hs));
            }
        }
    }
    return true;
}

bool MediaDecoders::decode_wav(const uint8_t* data, size_t size, DecodedAudio& out) {
    out = {};
    if (!data || size < 44) return false;
    if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) return false;

    const uint8_t* fmt_ptr = nullptr;
    uint32_t fmt_len = 0;
    const uint8_t* dat_ptr = nullptr;
    uint32_t dat_len = 0;

    size_t pos = 12;
    while (pos + 8 <= size) {
        const uint8_t* ch = data + pos;
        uint32_t clen = rd_u32(ch + 4);
        size_t next_pos = pos + 8 + clen + (clen & 1);
        if (pos + 8 + clen > size) clen = static_cast<uint32_t>(size - (pos + 8));
        if (std::memcmp(ch, "fmt ", 4) == 0) {
            fmt_ptr = ch + 8;
            fmt_len = clen;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            dat_ptr = ch + 8;
            dat_len = clen;
        }
        if (next_pos <= pos) break;
        pos = next_pos;
    }

    if (!fmt_ptr || fmt_len < 16 || !dat_ptr || dat_len == 0) return false;

    uint16_t format_tag = rd_u16(fmt_ptr + 0);
    uint16_t channels = rd_u16(fmt_ptr + 2);
    uint32_t sample_rate = rd_u32(fmt_ptr + 4);
    uint16_t block_align = rd_u16(fmt_ptr + 12);
    uint16_t bits_per_sample = rd_u16(fmt_ptr + 14);
    if (channels == 0 || channels > 2 || sample_rate == 0) return false;

    out.sample_rate = sample_rate;
    out.channels = channels;

    if (format_tag == 0x0001 /* PCM */) {
        if (bits_per_sample == 8) {
            out.samples.resize(dat_len);
            for (uint32_t i = 0; i < dat_len; ++i) {
                out.samples[i] = static_cast<int16_t>((static_cast<int>(dat_ptr[i]) - 128) << 8);
            }
            return true;
        } else if (bits_per_sample == 16) {
            size_t n = dat_len / 2;
            out.samples.resize(n);
            std::memcpy(out.samples.data(), dat_ptr, n * 2);
            return true;
        }
        return false;
    }

    if (format_tag == 0x0002 /* Microsoft ADPCM */) {
        if (block_align < 7 * channels) return false;

        std::vector<int16_t> c1(kMsAdpcmDefaultCoef1, kMsAdpcmDefaultCoef1 + 7);
        std::vector<int16_t> c2(kMsAdpcmDefaultCoef2, kMsAdpcmDefaultCoef2 + 7);
        if (fmt_len >= 22) {
            uint16_t num_coef = rd_u16(fmt_ptr + 20);
            if (num_coef >= 7 && fmt_len >= 22 + num_coef * 4u) {
                c1.resize(num_coef);
                c2.resize(num_coef);
                for (uint16_t i = 0; i < num_coef; ++i) {
                    c1[i] = rd_i16(fmt_ptr + 22 + i * 4);
                    c2[i] = rd_i16(fmt_ptr + 22 + i * 4 + 2);
                }
            }
        }

        size_t num_blocks = dat_len / block_align;
        out.samples.reserve(num_blocks * block_align * 2);

        for (size_t b = 0; b < num_blocks; ++b) {
            const uint8_t* blk = dat_ptr + b * block_align;
            const uint8_t* p = blk;
            const uint8_t* blk_end = blk + block_align;

            int pred[2]{}, delta[2]{}, samp1[2]{}, samp2[2]{};
            for (int ch = 0; ch < channels; ++ch) pred[ch] = std::min<int>(*p++, static_cast<int>(c1.size()) - 1);
            for (int ch = 0; ch < channels; ++ch) { delta[ch] = rd_i16(p); p += 2; }
            for (int ch = 0; ch < channels; ++ch) { samp1[ch] = rd_i16(p); p += 2; }
            for (int ch = 0; ch < channels; ++ch) { samp2[ch] = rd_i16(p); p += 2; }

            // Emit the two preamble samples (samp2 first, then samp1)
            for (int ch = 0; ch < channels; ++ch) out.samples.push_back(static_cast<int16_t>(samp2[ch]));
            for (int ch = 0; ch < channels; ++ch) out.samples.push_back(static_cast<int16_t>(samp1[ch]));

            auto decode_nibble = [&](int ch, uint8_t nib) {
                int snib = (nib & 0x08) ? (static_cast<int>(nib) - 16) : static_cast<int>(nib);
                int predictor = ((samp1[ch] * c1[pred[ch]]) + (samp2[ch] * c2[pred[ch]])) / 256;
                predictor += snib * delta[ch];
                if (predictor > 32767) predictor = 32767;
                if (predictor < -32768) predictor = -32768;
                samp2[ch] = samp1[ch];
                samp1[ch] = predictor;
                delta[ch] = (kMsAdpcmAdaptTable[nib] * delta[ch]) / 256;
                if (delta[ch] < 16) delta[ch] = 16;
                out.samples.push_back(static_cast<int16_t>(predictor));
            };

            if (channels == 1) {
                while (p < blk_end) {
                    uint8_t byte = *p++;
                    decode_nibble(0, (byte >> 4) & 0x0F);
                    decode_nibble(0, byte & 0x0F);
                }
            } else {
                while (p < blk_end) {
                    uint8_t byte = *p++;
                    decode_nibble(0, (byte >> 4) & 0x0F);
                    decode_nibble(1, byte & 0x0F);
                }
            }
        }
        return !out.samples.empty();
    }

    if (format_tag == 0x0011 /* IMA ADPCM */ && channels == 1 && block_align >= 4) {
        size_t num_blocks = dat_len / block_align;
        out.samples.reserve(num_blocks * block_align * 2);
        for (size_t b = 0; b < num_blocks; ++b) {
            const uint8_t* blk = dat_ptr + b * block_align;
            int predictor = rd_i16(blk);
            int index = std::clamp<int>(blk[2], 0, 88);
            out.samples.push_back(static_cast<int16_t>(predictor));
            for (uint16_t i = 4; i < block_align; ++i) {
                uint8_t byte = blk[i];
                for (int k = 0; k < 2; ++k) {
                    int nib = (k == 0) ? (byte & 0x0F) : ((byte >> 4) & 0x0F);
                    int step = kImaStepTable[index];
                    int diff = step >> 3;
                    if (nib & 1) diff += step >> 2;
                    if (nib & 2) diff += step >> 1;
                    if (nib & 4) diff += step;
                    if (nib & 8) predictor -= diff; else predictor += diff;
                    predictor = std::clamp(predictor, -32768, 32767);
                    index = std::clamp(index + kImaIndexTable[nib], 0, 88);
                    out.samples.push_back(static_cast<int16_t>(predictor));
                }
            }
        }
        return !out.samples.empty();
    }

#ifndef _WIN32
    if (format_tag == 0x0031 /* GSM 6.10, WAV49 framing: Atlas place pronunciations */) {
        constexpr size_t kBlockBytes = 65;    // two frames packed into 32.5 bytes each
        constexpr size_t kFrameSamples = 160;
        if (channels != 1 || dat_len < kBlockBytes) return false;

        gsm state = gsm_create();
        if (!state) return false;
        int wav49 = 1;
        gsm_option(state, GSM_OPT_WAV49, &wav49);

        size_t num_blocks = dat_len / kBlockBytes;
        out.samples.resize(num_blocks * kFrameSamples * 2);
        bool ok = true;
        for (size_t b = 0; b < num_blocks && ok; ++b) {
            gsm_byte blk[kBlockBytes];
            std::memcpy(blk, dat_ptr + b * kBlockBytes, kBlockBytes);
            gsm_signal* dst = out.samples.data() + b * kFrameSamples * 2;
            // The first call consumes 33 bytes, the second the remaining 32.
            ok = gsm_decode(state, blk, dst) == 0 && gsm_decode(state, blk + 33, dst + kFrameSamples) == 0;
        }
        gsm_destroy(state);
        if (!ok) out.samples.clear();
        return ok;
    }
#else
    // Native Windows 11 ACM fallback (decodes GSM 6.10 0x0031 Atlas place pronunciations cleanly!)
    if (fmt_len >= sizeof(WAVEFORMATEX) && dat_len > 0) {
        std::vector<uint8_t> src_fmt_buf(fmt_ptr, fmt_ptr + fmt_len);
        auto* src_wf = reinterpret_cast<WAVEFORMATEX*>(src_fmt_buf.data());

        WAVEFORMATEX dst_wf{};
        dst_wf.wFormatTag = WAVE_FORMAT_PCM;
        dst_wf.nChannels = channels;
        dst_wf.nSamplesPerSec = sample_rate;
        dst_wf.wBitsPerSample = 16;
        dst_wf.nBlockAlign = static_cast<WORD>(channels * 2);
        dst_wf.nAvgBytesPerSec = sample_rate * dst_wf.nBlockAlign;
        dst_wf.cbSize = 0;

        HACMSTREAM has = nullptr;
        if (acmStreamOpen(&has, nullptr, src_wf, &dst_wf, nullptr, 0, 0, ACM_STREAMOPENF_NONREALTIME) == 0 && has) {
            DWORD dst_bytes = 0;
            if (acmStreamSize(has, dat_len, &dst_bytes, ACM_STREAMSIZEF_SOURCE) == 0 && dst_bytes > 0) {
                std::vector<uint8_t> dst_buf(dst_bytes + 4096, 0);
                ACMSTREAMHEADER hdr{};
                hdr.cbStruct = sizeof(hdr);
                hdr.pbSrc = const_cast<LPBYTE>(dat_ptr);
                hdr.cbSrcLength = dat_len;
                hdr.pbDst = dst_buf.data();
                hdr.cbDstLength = static_cast<DWORD>(dst_buf.size());
                if (acmStreamPrepareHeader(has, &hdr, 0) == 0) {
                    if (acmStreamConvert(has, &hdr, ACM_STREAMCONVERTF_BLOCKALIGN | ACM_STREAMCONVERTF_START | ACM_STREAMCONVERTF_END) == 0 &&
                        hdr.cbDstLengthUsed >= 2) {
                        size_t n_samp = hdr.cbDstLengthUsed / 2;
                        out.samples.resize(n_samp);
                        std::memcpy(out.samples.data(), dst_buf.data(), n_samp * 2);
                    }
                    acmStreamUnprepareHeader(has, &hdr, 0);
                }
            }
            acmStreamClose(has, 0);
            if (!out.samples.empty()) return true;
        }
    }
#endif

    return false;
}

ImageBGRA MediaDecoders::upscale_restore(const ImageBGRA& src, int dst_w, int dst_h, float sharpen) {
    if (!src.valid() || dst_w <= 0 || dst_h <= 0) return {};
    if (dst_w == src.width && dst_h == src.height) {
        ImageBGRA copy = src;
        if (sharpen > 0.01f) apply_unsharp_restore(copy, sharpen);
        return copy;
    }

    // Separable Lanczos-3 horizontal pass -> intermediate float buffer
    std::vector<float> tmp(static_cast<size_t>(dst_w) * src.height * 4, 0.0f);
    float sx = static_cast<float>(src.width) / dst_w;
    float sy = static_cast<float>(src.height) / dst_h;
    float rx = std::max(1.0f, sx);
    float ry = std::max(1.0f, sy);

    for (int dx = 0; dx < dst_w; ++dx) {
        float cx = (dx + 0.5f) * sx - 0.5f;
        int x0 = static_cast<int>(std::floor(cx - 3.0f * rx));
        int x1 = static_cast<int>(std::ceil(cx + 3.0f * rx));
        float wsum = 0.0f;
        float weights[32]{};
        int count = 0;
        int xs = std::max(0, x0);
        int xe = std::min(src.width - 1, x1);
        for (int x = xs; x <= xe && count < 32; ++x) {
            float w = lanczos3((x - cx) / rx);
            weights[count++] = w;
            wsum += w;
        }
        float inv_w = (wsum > 1e-6f) ? (1.0f / wsum) : 1.0f;
        for (int y = 0; y < src.height; ++y) {
            float b = 0, g = 0, r = 0, a = 0;
            const uint8_t* row = src.pixels.data() + static_cast<size_t>(y) * src.width * 4;
            for (int i = 0; i < count; ++i) {
                const uint8_t* px = row + static_cast<size_t>(xs + i) * 4;
                float w = weights[i];
                b += px[0] * w; g += px[1] * w; r += px[2] * w; a += px[3] * w;
            }
            float* dst = tmp.data() + (static_cast<size_t>(y) * dst_w + dx) * 4;
            dst[0] = b * inv_w; dst[1] = g * inv_w; dst[2] = r * inv_w; dst[3] = a * inv_w;
        }
    }

    // Vertical pass
    ImageBGRA out;
    out.width = dst_w;
    out.height = dst_h;
    out.pixels.resize(static_cast<size_t>(dst_w) * dst_h * 4);

    for (int dy = 0; dy < dst_h; ++dy) {
        float cy = (dy + 0.5f) * sy - 0.5f;
        int y0 = static_cast<int>(std::floor(cy - 3.0f * ry));
        int y1 = static_cast<int>(std::ceil(cy + 3.0f * ry));
        float wsum = 0.0f;
        float weights[32]{};
        int count = 0;
        int ys = std::max(0, y0);
        int ye = std::min(src.height - 1, y1);
        for (int y = ys; y <= ye && count < 32; ++y) {
            float w = lanczos3((y - cy) / ry);
            weights[count++] = w;
            wsum += w;
        }
        float inv_w = (wsum > 1e-6f) ? (1.0f / wsum) : 1.0f;
        uint8_t* out_row = out.pixels.data() + static_cast<size_t>(dy) * dst_w * 4;
        for (int x = 0; x < dst_w; ++x) {
            float b = 0, g = 0, r = 0, a = 0;
            for (int i = 0; i < count; ++i) {
                const float* px = tmp.data() + (static_cast<size_t>(ys + i) * dst_w + x) * 4;
                float w = weights[i];
                b += px[0] * w; g += px[1] * w; r += px[2] * w; a += px[3] * w;
            }
            out_row[x * 4 + 0] = clamp_u8(static_cast<int>(std::lround(b * inv_w)));
            out_row[x * 4 + 1] = clamp_u8(static_cast<int>(std::lround(g * inv_w)));
            out_row[x * 4 + 2] = clamp_u8(static_cast<int>(std::lround(r * inv_w)));
            out_row[x * 4 + 3] = clamp_u8(static_cast<int>(std::lround(a * inv_w)));
        }
    }

    if (sharpen > 0.01f) {
        apply_unsharp_restore(out, sharpen);
    }
    return out;
}

void MediaDecoders::apply_unsharp_restore(ImageBGRA& img, float amount) {
    if (!img.valid() || img.width < 3 || img.height < 3 || amount <= 0.0f) return;
    std::vector<uint8_t> orig = img.pixels;
    int w = img.width;
    int h = img.height;
    for (int y = 1; y < h - 1; ++y) {
        for (int x = 1; x < w - 1; ++x) {
            size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            for (int c = 0; c < 3; ++c) {
                int center = orig[idx + c];
                int blur = (
                    orig[idx - w * 4 - 4 + c] + 2 * orig[idx - w * 4 + c] + orig[idx - w * 4 + 4 + c] +
                    2 * orig[idx - 4 + c]     + 4 * center                + 2 * orig[idx + 4 + c] +
                    orig[idx + w * 4 - 4 + c] + 2 * orig[idx + w * 4 + c] + orig[idx + w * 4 + 4 + c]
                ) >> 4;
                int detail = center - blur;
                // Soft threshold avoids amplifying flat-area noise
                if (std::abs(detail) <= 2) continue;
                int val = center + static_cast<int>(std::lround(detail * amount));
                img.pixels[idx + c] = clamp_u8(val);
            }
        }
    }
}

} // namespace encarta
