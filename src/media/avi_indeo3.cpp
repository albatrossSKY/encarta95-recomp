#include "media/avi_indeo3.h"
#include "core/kwaj.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace encarta {

namespace {

inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
inline uint64_t rd_u64(const uint8_t* p) {
    uint64_t lo = rd_u32(p);
    uint64_t hi = rd_u32(p + 4);
    return lo | (hi << 32);
}
inline void wr_u16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}
inline void wr_u32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}
inline void wr_u64(uint8_t* p, uint64_t v) {
    wr_u32(p, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    wr_u32(p + 4, static_cast<uint32_t>(v >> 32));
}

inline uint32_t replicate32_le(uint32_t a) {
    a &= 0x00FF00FFu;
    return a | (a << 8);
}
inline uint64_t replicate64_le(uint64_t a) {
    a &= 0x00FF00FF00FF00FFull;
    return a | (a << 8);
}
inline void avg32(uint8_t* dst, const uint8_t* a, const uint8_t* b) {
    wr_u32(dst, ((rd_u32(a) + rd_u32(b)) >> 1) & 0x7F7F7F7Fu);
}
inline void avg64(uint8_t* dst, const uint8_t* a, const uint8_t* b) {
    wr_u64(dst, ((rd_u64(a) + rd_u64(b)) >> 1) & 0x7F7F7F7F7F7F7F7Full);
}
inline void fill64(uint8_t* dst, uint64_t pix, int n, int pitch) {
    for (int i = 0; i < n; ++i, dst += pitch) {
        wr_u64(dst, pix);
    }
}
inline void copy_block4(uint8_t* dst, const uint8_t* src, int pitch, int h) {
    for (int i = 0; i < h; ++i, dst += pitch, src += pitch) {
        std::memcpy(dst, src, 4);
    }
}
inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

constexpr uint32_t kOsHdrId = 0x46524D48u; // 'FRMH'
constexpr uint16_t kBs8BitPel  = 1u << 1;
constexpr uint16_t kBsKeyframe = 1u << 2;
constexpr uint16_t kBsMvYHalf  = 1u << 4;
constexpr uint16_t kBsMvXHalf  = 1u << 5;
constexpr int      kBsBufBit   = 9;

enum : uint8_t {
    kRleF9 = 249,
    kRleFA = 250,
    kRleFB = 251,
    kRleFC = 252,
    kRleFD = 253,
    kRleFE = 254,
    kRleFF = 255
};

enum : int {
    kHSplit = 0,
    kVSplit = 1,
    kIntraNull = 2,
    kInterData = 3
};

} // namespace

// ============================================================================
// Indeo3Tables: Loads authentic 1994 Intel VQ codebooks from IR32.DL_ on ISO
// ============================================================================

bool Indeo3Tables::init(const IsoFilesystem& fs) {
    ready_ = false;
    std::vector<uint8_t> raw, dll;
    if (!fs.read_file("AAMSSTP/SYSTEM/IR32.DL_", raw)) return false;
    if (KwajDecompressor::is_kwaj(raw.data(), raw.size())) {
        if (!KwajDecompressor::decompress(raw, dll)) return false;
    } else {
        dll = std::move(raw);
    }

    // Locate the 24 self-describing Intel Indeo 3.2 VQ tables inside IR32.DLL via Table 0 header signature:
    // [num_dyads=195] (0,0), (2,2), (-2,-2), (-1,3), (1,-3)
    static constexpr uint8_t kSig[11] = {
        195, 0x00, 0x00, 0x02, 0x02, 0xFE, 0xFE, 0xFF, 0x03, 0x01, 0xFD
    };
    size_t pos = std::string::npos;
    for (size_t i = 0; i + sizeof(kSig) <= dll.size(); ++i) {
        if (std::memcmp(dll.data() + i, kSig, sizeof(kSig)) == 0) {
            pos = i;
            break;
        }
    }
    if (pos == std::string::npos) return false;

    for (int t = 0; t < 24; ++t) {
        if (pos >= dll.size()) return false;
        uint8_t num_dyads = dll[pos++];
        if (num_dyads == 0 || pos + static_cast<size_t>(num_dyads) * 2 + 1 > dll.size()) return false;

        auto& tab = vq_tables_[t];
        tab.num_dyads = num_dyads;
        tab.deltas_4x4.resize(num_dyads);
        tab.deltas_8x8.resize(num_dyads);

        for (int k = 0; k < num_dyads; ++k) {
            int a = static_cast<int8_t>(dll[pos++]);
            int b = static_cast<int8_t>(dll[pos++]);
            // Exact Intel softSIMD packed arithmetic deltas (borrow-compensated!)
            tab.deltas_4x4[k] = static_cast<uint16_t>((b * 256) + a);
            int32_t m10 = (b * (1 << 24)) + (b * (1 << 16)) + (a * (1 << 8)) + a;
            tab.deltas_8x8[k] = static_cast<uint32_t>(m10);
        }

        int8_t sq = static_cast<int8_t>(dll[pos++]);
        tab.swap_quads = (sq < 0);
        int qabs = std::abs(static_cast<int>(sq));
        tab.quad_exp = static_cast<uint8_t>(std::max(1, qabs));
    }

    // Build Intel Indeo 3.2 requantization table (prevents 7-bit wrap overflow on cross-quant prediction)
    static constexpr int8_t kOffsets[8] = {1, 1, 2, -3, -3, 3, 4, 4};
    static constexpr int8_t kDeltas[8]  = {0, 1, 0,  4,  4, 1, 0, 1};
    for (int i = 0; i < 8; ++i) {
        int step = i + 2;
        for (int j = 0; j < 128; ++j) {
            int val = ((j + kOffsets[i]) / step) * step + kDeltas[i];
            requant_tab_[i][j] = static_cast<uint8_t>(std::clamp(val, 0, 127));
        }
    }
    requant_tab_[0][127] = 126;
    requant_tab_[1][119] = 118;
    requant_tab_[1][120] = 118;
    requant_tab_[2][126] = 124;
    requant_tab_[2][127] = 124;
    requant_tab_[6][124] = 120;
    requant_tab_[6][125] = 120;
    requant_tab_[6][126] = 120;
    requant_tab_[6][127] = 120;
    requant_tab_[1][7]   = 10;
    requant_tab_[4][8]   = 10;

    ready_ = true;
    return true;
}

// ============================================================================
// AviIndeo3Player: RIFF AVI Demuxer + Indeo 3.2 Decoder
// ============================================================================

void AviIndeo3Player::close() {
    avi_data_.clear();
    video_frames_.clear();
    audio_pcm_ = {};
    for (auto& pl : planes_) {
        pl.buf[0].clear();
        pl.buf[1].clear();
        pl.width = pl.height = pl.pitch = 0;
    }
    width_ = height_ = 0;
    fps_ = 10.0;
    open_ = false;
    decoded_frame_idx_ = SIZE_MAX;
}

bool AviIndeo3Player::open(std::vector<uint8_t> avi_bytes, const Indeo3Tables& tables) {
    close();
    last_error_.clear();
    if (!tables.is_ready()) {
        last_error_ = "Indeo 3.2 tables not initialized from IR32.DL_";
        return false;
    }
    if (avi_bytes.size() < 64 || std::memcmp(avi_bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(avi_bytes.data() + 8, "AVI ", 4) != 0) {
        last_error_ = "Not a valid RIFF AVI file";
        return false;
    }

    tables_ = &tables;
    avi_data_ = std::move(avi_bytes);

    uint16_t aud_fmt = 0;
    uint16_t aud_channels = 1;
    uint32_t aud_rate = 22050;
    uint16_t aud_bits = 8;
    uint16_t aud_block_align = 1;
    std::vector<uint8_t> aud_strf;
    std::vector<uint8_t> raw_audio;

    // Parse RIFF chunks recursively (hdrl/strl + movi)
    auto parse_list = [&](auto&& self, size_t start, size_t end, const char* cur_stream_type) -> void {
        std::string stype = cur_stream_type ? cur_stream_type : "";
        size_t p = start;
        while (p + 8 <= end) {
            const uint8_t* h = avi_data_.data() + p;
            uint32_t clen = rd_u32(h + 4);
            size_t payload = p + 8;
            size_t next = payload + clen + (clen & 1u);
            if (payload + clen > end) clen = static_cast<uint32_t>(end - payload);

            if (std::memcmp(h, "LIST", 4) == 0 && clen >= 4) {
                char ltype[5]{};
                std::memcpy(ltype, avi_data_.data() + payload, 4);
                if (std::memcmp(ltype, "strl", 4) == 0) {
                    self(self, payload + 4, payload + clen, "");
                } else {
                    self(self, payload + 4, payload + clen, ltype);
                }
            } else if (std::memcmp(h, "avih", 4) == 0 && clen >= 40) {
                uint32_t us_per_frame = rd_u32(avi_data_.data() + payload);
                if (us_per_frame > 0) fps_ = 1000000.0 / static_cast<double>(us_per_frame);
                width_  = static_cast<int>(rd_u32(avi_data_.data() + payload + 32));
                height_ = static_cast<int>(rd_u32(avi_data_.data() + payload + 36));
            } else if (std::memcmp(h, "strh", 4) == 0 && clen >= 28) {
                char fcc[5]{};
                std::memcpy(fcc, avi_data_.data() + payload, 4);
                stype = fcc;
                if (stype == "vids") {
                    uint32_t scale = rd_u32(avi_data_.data() + payload + 20);
                    uint32_t rate  = rd_u32(avi_data_.data() + payload + 24);
                    if (scale > 0 && rate > 0) fps_ = static_cast<double>(rate) / static_cast<double>(scale);
                }
            } else if (std::memcmp(h, "strf", 4) == 0) {
                if (stype == "auds" && clen >= 16) {
                    const uint8_t* wf = avi_data_.data() + payload;
                    aud_fmt         = rd_u16(wf + 0);
                    aud_channels    = rd_u16(wf + 2);
                    aud_rate        = rd_u32(wf + 4);
                    aud_block_align = rd_u16(wf + 12);
                    aud_bits        = rd_u16(wf + 14);
                    aud_strf.assign(wf, wf + clen);
                }
            } else if (std::memcmp(h, "00iv", 4) == 0 || std::memcmp(h, "00dc", 4) == 0 ||
                       std::memcmp(h, "00db", 4) == 0) {
                bool is_kf = (video_frames_.empty());
                if (clen >= 20) {
                    uint16_t fl = rd_u16(avi_data_.data() + payload + 18);
                    if ((fl & (kBsKeyframe | 1u)) != 0) is_kf = true;
                }
                video_frames_.push_back({static_cast<uint32_t>(payload), clen, is_kf});
            } else if (std::memcmp(h, "01wb", 4) == 0 || std::memcmp(h, "00wb", 4) == 0) {
                raw_audio.insert(raw_audio.end(), avi_data_.data() + payload, avi_data_.data() + payload + clen);
            }

            if (next <= p) break;
            p = next;
        }
    };

    parse_list(parse_list, 12, avi_data_.size(), "");

    if (video_frames_.empty()) {
        last_error_ = "AVI contains no Indeo video frames";
        return false;
    }

    // Convert interleaved audio chunks into 16-bit PCM DecodedAudio
    if (!raw_audio.empty() && aud_rate > 0) {
        if (aud_fmt == 1) {
            audio_pcm_.sample_rate = aud_rate;
            audio_pcm_.channels = std::max<uint16_t>(1, aud_channels);
            if (aud_bits == 8) {
                audio_pcm_.samples.resize(raw_audio.size());
                for (size_t i = 0; i < raw_audio.size(); ++i) {
                    audio_pcm_.samples[i] = static_cast<int16_t>((static_cast<int>(raw_audio[i]) - 128) << 8);
                }
            } else if (aud_bits == 16) {
                size_t n = raw_audio.size() / 2;
                audio_pcm_.samples.resize(n);
                std::memcpy(audio_pcm_.samples.data(), raw_audio.data(), n * 2);
            }
        } else if (!aud_strf.empty()) {
            // Synthesize a temporary RIFF WAVE header so MediaDecoders::decode_wav handles MS-ADPCM / IMA-ADPCM too
            std::vector<uint8_t> synth;
            uint32_t fmt_sz = static_cast<uint32_t>(aud_strf.size());
            uint32_t dat_sz = static_cast<uint32_t>(raw_audio.size());
            uint32_t riff_sz = 4 + 8 + fmt_sz + (fmt_sz & 1u) + 8 + dat_sz;
            synth.reserve(riff_sz + 8);
            auto push_s = [&](const char* s) { synth.insert(synth.end(), s, s + 4); };
            auto push_u32 = [&](uint32_t v) {
                synth.push_back(static_cast<uint8_t>(v & 0xFF));
                synth.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
                synth.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
                synth.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            };
            push_s("RIFF"); push_u32(riff_sz); push_s("WAVE");
            push_s("fmt "); push_u32(fmt_sz);
            synth.insert(synth.end(), aud_strf.begin(), aud_strf.end());
            if (fmt_sz & 1u) synth.push_back(0);
            push_s("data"); push_u32(dat_sz);
            synth.insert(synth.end(), raw_audio.begin(), raw_audio.end());
            (void)aud_block_align;
            MediaDecoders::decode_wav(synth, audio_pcm_);
        }
    }

    if (width_ > 0 && height_ > 0) {
        allocate_planes(width_, height_);
    }

    open_ = true;
    return true;
}

bool AviIndeo3Player::allocate_planes(int w, int h) {
    w = (w + 1) & ~1;
    h = (h + 1) & ~1;
    if (w < 16 || w > 640 || h < 16 || h > 480) return false;

    width_ = w;
    height_ = h;
    int cw = ((w >> 2) + 3) & ~3;
    int ch = ((h >> 2) + 3) & ~3;
    int luma_pitch = (w + 15) & ~15;
    int chroma_pitch = (cw + 15) & ~15;

    for (int p = 0; p < 3; ++p) {
        planes_[p].width  = (p == 0) ? w : cw;
        planes_[p].height = (p == 0) ? h : ch;
        planes_[p].pitch  = (p == 0) ? luma_pitch : chroma_pitch;
        size_t sz = static_cast<size_t>(planes_[p].pitch) * static_cast<size_t>(planes_[p].height + 1);
        for (int b = 0; b < 2; ++b) {
            planes_[p].buf[b].assign(sz, 0);
            // Top intra-prediction guard row initialized to mid-level 7-bit pixel (0x40 = 64)
            std::memset(planes_[p].buf[b].data(), 0x40, planes_[p].pitch);
        }
    }
    return true;
}

bool AviIndeo3Player::copy_cell(Plane& plane, const Cell& cell) {
    int mv_y = cell.mv_ptr ? cell.mv_ptr[0] : 0;
    int mv_x = cell.mv_ptr ? cell.mv_ptr[1] : 0;

    int dst_x = cell.xpos << 2;
    int dst_y = cell.ypos << 2;
    int cw_px = cell.width << 2;
    int ch_px = cell.height << 2;

    if (dst_y + mv_y < -1 || dst_x + mv_x < 0 ||
        dst_y + ch_px + mv_y > plane.height || dst_x + cw_px + mv_x > plane.width) {
        return false;
    }

    uint8_t* dst = plane.pixels(buf_sel_) + dst_y * plane.pitch + dst_x;
    const uint8_t* src = plane.pixels(buf_sel_ ^ 1) + (dst_y + mv_y) * plane.pitch + (dst_x + mv_x);

    for (int row = 0; row < ch_px; ++row) {
        std::memcpy(dst + row * plane.pitch, src + row * plane.pitch, static_cast<size_t>(cw_px));
    }
    return true;
}

int AviIndeo3Player::decode_cell_data(
    const Cell& cell,
    uint8_t* block,
    const uint8_t* ref_block,
    int pitch,
    int h_zoom,
    int v_zoom,
    int mode,
    const Indeo3VqTable* delta[2],
    const uint8_t*& ptr,
    const uint8_t* end) {

    if ((cell.height & v_zoom) || (cell.width & h_zoom)) return -1;

    int rle_blocks = 0;
    int skip_flag = 0;
    bool is_first_row = true;
    const int blk_row_offset = (pitch << (2 + v_zoom)) - (cell.width << 2);
    const int line_offset = v_zoom ? pitch : 0;

    for (int y = 0; y < cell.height; is_first_row = false, y += 1 + v_zoom) {
        for (int x = 0; x < cell.width; x += 1 + h_zoom) {
            const uint8_t* ref = ref_block;
            uint8_t* dst = block;

            if (rle_blocks > 0) {
                if (mode <= 4) {
                    if (cell.mv_ptr || !skip_flag) {
                        copy_block4(dst, ref, pitch, 4 << v_zoom);
                    }
                } else if (mode == 10 && !cell.mv_ptr) {
                    uint64_t pix64 = rd_u64(ref);
                    if (is_first_row) {
                        pix64 = replicate64_le(pix64);
                        fill64(dst + pitch, pix64, 7, pitch);
                        avg64(dst, ref, dst + pitch);
                    } else {
                        fill64(dst, pix64, 8, pitch);
                    }
                }
                --rle_blocks;
            } else {
                for (int line = 0; line < 4; ) {
                    int num_lines = 1;
                    bool is_top = is_first_row && (line == 0);
                    const Indeo3VqTable* dtab = (mode <= 4) ? delta[line & 1] : delta[1];

                    if (ptr >= end) return -1;
                    uint8_t code = *ptr++;

                    if (code < 248) {
                        uint32_t dyad1 = 0, dyad2 = 0;
                        if (code < dtab->num_dyads) {
                            if (ptr >= end) return -1;
                            dyad1 = *ptr++;
                            dyad2 = code;
                            if (dyad1 >= dtab->num_dyads || dyad1 >= 248) return -1;
                        } else {
                            uint32_t qc = static_cast<uint32_t>(code) - dtab->num_dyads;
                            dyad1 = qc / dtab->quad_exp;
                            dyad2 = qc % dtab->quad_exp;
                            if (dtab->swap_quads) std::swap(dyad1, dyad2);
                            if (dyad1 >= dtab->num_dyads || dyad2 >= dtab->num_dyads) return -1;
                        }

                        if (mode <= 4) {
                            uint16_t d1 = dtab->deltas_4x4[dyad1];
                            uint16_t d2 = dtab->deltas_4x4[dyad2];
                            wr_u16(dst + line_offset,     static_cast<uint16_t>((rd_u16(ref)     + d1) & 0x7F7Fu));
                            wr_u16(dst + line_offset + 2, static_cast<uint16_t>((rd_u16(ref + 2) + d2) & 0x7F7Fu));
                            if (mode >= 3) {
                                if (is_top && cell.ypos == 0) {
                                    std::memcpy(dst, dst + pitch, 4);
                                } else {
                                    avg32(dst, ref, dst + pitch);
                                }
                            }
                        } else if (mode == 10 && !cell.mv_ptr) {
                            uint32_t d1 = dtab->deltas_8x8[dyad1];
                            uint32_t d2 = dtab->deltas_8x8[dyad2];
                            if (is_top) {
                                wr_u32(dst + pitch,     (replicate32_le(rd_u32(ref))     + d1) & 0x7F7F7F7Fu);
                                wr_u32(dst + pitch + 4, (replicate32_le(rd_u32(ref + 4)) + d2) & 0x7F7F7F7Fu);
                            } else {
                                wr_u32(dst + pitch,     (rd_u32(ref)     + d1) & 0x7F7F7F7Fu);
                                wr_u32(dst + pitch + 4, (rd_u32(ref + 4) + d2) & 0x7F7F7F7Fu);
                            }
                            if (is_top && cell.ypos == 0) {
                                std::memcpy(dst, dst + pitch, 8);
                            } else {
                                avg64(dst, ref, dst + pitch);
                            }
                        } else if (mode == 10) {
                            uint32_t d1 = dtab->deltas_8x8[dyad1];
                            uint32_t d2 = dtab->deltas_8x8[dyad2];
                            wr_u32(dst,             (rd_u32(dst)             + d1) & 0x7F7F7F7Fu);
                            wr_u32(dst + 4,         (rd_u32(dst + 4)         + d2) & 0x7F7F7F7Fu);
                            wr_u32(dst + pitch,     (rd_u32(dst + pitch)     + d1) & 0x7F7F7F7Fu);
                            wr_u32(dst + pitch + 4, (rd_u32(dst + pitch + 4) + d2) & 0x7F7F7F7Fu);
                        } else {
                            // Mode 11 INTER (4x8)
                            uint16_t d1 = dtab->deltas_4x4[dyad1];
                            uint16_t d2 = dtab->deltas_4x4[dyad2];
                            wr_u16(dst,             static_cast<uint16_t>((rd_u16(dst)             + d1) & 0x7F7Fu));
                            wr_u16(dst + 2,         static_cast<uint16_t>((rd_u16(dst + 2)         + d2) & 0x7F7Fu));
                            wr_u16(dst + pitch,     static_cast<uint16_t>((rd_u16(dst + pitch)     + d1) & 0x7F7Fu));
                            wr_u16(dst + pitch + 2, static_cast<uint16_t>((rd_u16(dst + pitch + 2) + d2) & 0x7F7Fu));
                        }
                    } else {
                        auto rle_lines_m10 = [&](int nl) {
                            uint64_t pix64 = rd_u64(ref);
                            if (is_top) {
                                pix64 = replicate64_le(pix64);
                                fill64(dst + pitch, pix64, (nl << 1) - 1, pitch);
                                avg64(dst, ref, dst + pitch);
                            } else {
                                fill64(dst, pix64, nl << 1, pitch);
                            }
                        };

                        switch (code) {
                            case kRleFC:
                                skip_flag = 0;
                                rle_blocks = 1;
                                code = kRleFD;
                                [[fallthrough]];
                            case kRleFF:
                            case kRleFE:
                            case kRleFD:
                                num_lines = 257 - code - line;
                                if (num_lines <= 0) return -1;
                                if (mode <= 4) {
                                    copy_block4(dst, ref, pitch, num_lines << v_zoom);
                                } else if (mode == 10 && !cell.mv_ptr) {
                                    rle_lines_m10(num_lines);
                                }
                                break;
                            case kRleFB: {
                                if (ptr >= end) return -1;
                                uint8_t cnt = *ptr++;
                                rle_blocks = (cnt & 0x1F) - 1;
                                if (cnt >= 64 || rle_blocks < 0) return -1;
                                skip_flag = cnt & 0x20;
                                num_lines = 4 - line;
                                if (mode >= 10 || cell.mv_ptr || !skip_flag) {
                                    if (mode <= 4) {
                                        copy_block4(dst, ref, pitch, num_lines << v_zoom);
                                    } else if (mode == 10 && !cell.mv_ptr) {
                                        rle_lines_m10(num_lines);
                                    }
                                }
                                break;
                            }
                            case kRleF9:
                                skip_flag = 1;
                                rle_blocks = 1;
                                [[fallthrough]];
                            case kRleFA:
                                if (line != 0) return -1;
                                num_lines = 4;
                                if (cell.mv_ptr) {
                                    if (mode <= 4) {
                                        copy_block4(dst, ref, pitch, num_lines << v_zoom);
                                    } else if (mode == 10 && !cell.mv_ptr) {
                                        rle_lines_m10(num_lines);
                                    }
                                }
                                break;
                            default:
                                return -1;
                        }
                    }

                    line += num_lines;
                    ref += pitch * (num_lines << v_zoom);
                    dst += pitch * (num_lines << v_zoom);
                }
            }

            block += 4 << h_zoom;
            ref_block += 4 << h_zoom;
        }
        block += blk_row_offset;
        ref_block += blk_row_offset;
    }
    return 0;
}

int AviIndeo3Player::decode_cell(Plane& plane, const Cell& cell, const uint8_t* ptr, const uint8_t* end) {
    if (ptr >= end) return -1;
    const uint8_t* start = ptr;

    uint8_t code = *ptr++;
    int mode = code >> 4;
    int vq_index = code & 0x0F;

    int offset = (cell.ypos << 2) * plane.pitch + (cell.xpos << 2);
    uint8_t* block = plane.pixels(buf_sel_) + offset;
    uint8_t* ref_block = nullptr;

    if (!cell.mv_ptr) {
        ref_block = block - plane.pitch;
    } else if (mode >= 10) {
        if (!copy_cell(plane, cell)) return -1;
    } else {
        int mv_y = cell.mv_ptr[0];
        int mv_x = cell.mv_ptr[1];
        if ((cell.ypos << 2) + mv_y < -1 || (cell.xpos << 2) + mv_x < 0 ||
            ((cell.ypos + cell.height) << 2) + mv_y > plane.height ||
            ((cell.xpos + cell.width) << 2) + mv_x > plane.width) {
            return -1;
        }
        ref_block = plane.pixels(buf_sel_ ^ 1) + offset + mv_y * plane.pitch + mv_x;
    }

    int prim_idx = 0, sec_idx = 0;
    if (mode == 1 || mode == 4) {
        uint8_t aq = alt_quant_[vq_index];
        prim_idx = (aq >> 4) + cb_offset_;
        sec_idx  = (aq & 0x0F) + cb_offset_;
    } else {
        vq_index += cb_offset_;
        prim_idx = sec_idx = vq_index;
    }
    if (prim_idx >= 24 || sec_idx >= 24) return -1;

    const Indeo3VqTable* delta[2] = { &tables_->table(sec_idx), &tables_->table(prim_idx) };

    // Requantize reference predictor line when using quant set >= 8 to prevent 7-bit overflow
    if (vq_index >= 8 && ref_block) {
        int n = cell.width << 2;
        for (int x = 0; x < n; ++x) {
            ref_block[x] = tables_->requant(vq_index, ref_block[x]);
        }
    }

    int err = -1;
    switch (mode) {
        case 0:
        case 1:
        case 3:
        case 4:
            if (mode >= 3 && cell.mv_ptr) return -1;
            err = decode_cell_data(cell, block, ref_block, plane.pitch, 0, (mode >= 3) ? 1 : 0, mode, delta, ptr, end);
            break;
        case 10:
        case 11:
            if (mode == 10 && !cell.mv_ptr) {
                err = decode_cell_data(cell, block, ref_block, plane.pitch, 1, 1, mode, delta, ptr, end);
            } else {
                if (mode == 11 && !cell.mv_ptr) return -1;
                err = decode_cell_data(cell, block, block, plane.pitch, (mode == 10) ? 1 : 0, 1, mode, delta, ptr, end);
            }
            break;
        default:
            return -1;
    }
    if (err < 0) return -1;
    return static_cast<int>(ptr - start);
}

bool AviIndeo3Player::parse_bintree(Plane& plane, int split_code, Cell* ref_cell, int depth, int strip_width) {
    if (depth <= 0) return false;
    Cell curr = *ref_cell;

    auto split_dim = [](int16_t sz) -> int16_t {
        return (sz > 2) ? static_cast<int16_t>((((sz + 2) >> 2) << 1)) : 1;
    };

    if (split_code == kHSplit) {
        curr.height = split_dim(ref_cell->height);
        ref_cell->ypos = static_cast<int16_t>(ref_cell->ypos + curr.height);
        ref_cell->height = static_cast<int16_t>(ref_cell->height - curr.height);
        if (ref_cell->height <= 0 || curr.height <= 0) return false;
    } else if (split_code == kVSplit) {
        if (curr.width > strip_width) {
            curr.width = static_cast<int16_t>((curr.width <= (strip_width << 1) ? 1 : 2) * strip_width);
        } else {
            curr.width = split_dim(ref_cell->width);
        }
        ref_cell->xpos = static_cast<int16_t>(ref_cell->xpos + curr.width);
        ref_cell->width = static_cast<int16_t>(ref_cell->width - curr.width);
        if (ref_cell->width <= 0 || curr.width <= 0) return false;
    }

    auto resync = [&]() {
        if (need_resync_ && (br_.bit_pos & 7u) == 0) {
            br_.skip_bits(skip_bits_);
            skip_bits_ = 0;
            need_resync_ = false;
        }
    };

    while (br_.bits_left() >= 2) {
        resync();
        int code = static_cast<int>(br_.read_bits(2));
        switch (code) {
            case kHSplit:
            case kVSplit:
                if (!parse_bintree(plane, code, &curr, depth - 1, strip_width)) return false;
                break;
            case kIntraNull:
                if (curr.tree == 0) {
                    curr.mv_ptr = nullptr;
                    curr.tree = 1;
                } else {
                    resync();
                    int nc = static_cast<int>(br_.read_bits(2));
                    if (nc >= 2) return false;
                    if (curr.xpos + curr.width > (plane.width >> 2) ||
                        curr.ypos + curr.height > (plane.height >> 2)) return false;
                    if (!curr.mv_ptr) return false;
                    return copy_cell(plane, curr);
                }
                break;
            case kInterData:
                if (curr.tree == 0) {
                    if (!need_resync_) {
                        next_cell_data_ = br_.data + ((br_.bit_pos + 7) >> 3);
                    }
                    if (next_cell_data_ >= plane_end_) return false;
                    uint8_t mv_idx = *next_cell_data_++;
                    if (mv_idx >= num_vectors_) return false;
                    curr.mv_ptr = mc_vectors_ + (static_cast<size_t>(mv_idx) << 1);
                    curr.tree = 1;
                    skip_bits_ += 8;
                    need_resync_ = true;
                } else {
                    if (!need_resync_) {
                        next_cell_data_ = br_.data + ((br_.bit_pos + 7) >> 3);
                    }
                    if (curr.xpos + curr.width > (plane.width >> 2) ||
                        curr.ypos + curr.height > (plane.height >> 2)) return false;
                    int used = decode_cell(plane, curr, next_cell_data_, plane_end_);
                    if (used < 0) return false;
                    skip_bits_ += static_cast<size_t>(used) << 3;
                    need_resync_ = true;
                    next_cell_data_ += used;
                    return true;
                }
                break;
        }
    }
    return false;
}

bool AviIndeo3Player::decode_plane(Plane& plane, const uint8_t* data, size_t size, int strip_width) {
    if (size < 4) return false;
    num_vectors_ = rd_u32(data);
    data += 4;
    size -= 4;
    if (num_vectors_ > 256 || num_vectors_ * 2 > size) return false;

    mc_vectors_ = num_vectors_ ? reinterpret_cast<const int8_t*>(data) : nullptr;
    size_t mv_bytes = num_vectors_ * 2;
    br_.data = data + mv_bytes;
    br_.size_bytes = size - mv_bytes;
    br_.bit_pos = 0;
    skip_bits_ = 0;
    need_resync_ = false;
    next_cell_data_ = br_.data;
    plane_end_ = data + size;

    Cell root{};
    root.xpos = 0;
    root.ypos = 0;
    root.width = static_cast<int16_t>(plane.width >> 2);
    root.height = static_cast<int16_t>(plane.height >> 2);
    root.tree = 0;
    root.mv_ptr = nullptr;

    return parse_bintree(plane, kIntraNull, &root, 20, strip_width);
}

bool AviIndeo3Player::decode_iv32_packet(const uint8_t* data, size_t size) {
    if (size < 16) return false;

    // 1. Intel OS Header (16 bytes)
    uint32_t frame_num = rd_u32(data + 0);
    uint32_t word2     = rd_u32(data + 4);
    uint32_t checksum  = rd_u32(data + 8);
    uint32_t data_sz   = rd_u32(data + 12);
    if ((frame_num ^ word2 ^ data_sz ^ kOsHdrId) != checksum) {
        last_error_ = "Indeo 3.2 OS header checksum mismatch";
        return false;
    }

    // 2. Indeo 3.2 Bitstream Header (starts at +16)
    const uint8_t* bs = data + 16;
    size_t bs_avail = size - 16;
    if (bs_avail < 16) return true; // Null/sync frame

    uint16_t dec_ver = rd_u16(bs + 0);
    if (dec_ver != 32) {
        last_error_ = "Unsupported Indeo decoder version";
        return false;
    }
    frame_flags_ = rd_u16(bs + 2);
    uint32_t bs_bytes = (rd_u32(bs + 4) + 7u) >> 3;
    cb_offset_ = bs[8];

    if (bs_bytes == 16) {
        return true; // Sync / repeat frame — keep current plane buffer
    }
    if (bs_avail < 48) return false;
    bs_bytes = std::min<uint32_t>(bs_bytes, static_cast<uint32_t>(bs_avail));

    if ((frame_flags_ & kBs8BitPel) || (frame_flags_ & kBsMvXHalf) || (frame_flags_ & kBsMvYHalf)) {
        last_error_ = "Unsupported Indeo 3.2 extended flag";
        return false;
    }

    int h = rd_u16(bs + 12);
    int w = rd_u16(bs + 14);
    if (w != width_ || h != height_ || planes_[0].buf[0].empty()) {
        if (!allocate_planes(w, h)) return false;
    }

    uint32_t y_off = rd_u32(bs + 16);
    uint32_t v_off = rd_u32(bs + 20);
    uint32_t u_off = rd_u32(bs + 24);
    alt_quant_ = bs + 32; // 16-byte alternate quantizer table at +32..+47

    uint32_t starts[3] = { y_off, v_off, u_off };
    uint32_t ends[3] = { bs_bytes, bs_bytes, bs_bytes };
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
            if (starts[i] < ends[j] && starts[i] > starts[j]) {
                ends[j] = starts[i];
            }
        }
    }
    for (int j = 0; j < 3; ++j) {
        if (starts[j] < 48 || starts[j] >= bs_bytes || ends[j] <= starts[j]) {
            last_error_ = "Invalid Indeo 3.2 plane offset";
            return false;
        }
    }

    buf_sel_ = (frame_flags_ >> kBsBufBit) & 1;

    if (!decode_plane(planes_[0], bs + y_off, ends[0] - y_off, 40)) return false;
    if (!decode_plane(planes_[1], bs + u_off, ends[2] - u_off, 10)) return false;
    if (!decode_plane(planes_[2], bs + v_off, ends[1] - v_off, 10)) return false;
    return true;
}

void AviIndeo3Player::yvu9_to_bgra(ImageBGRA& out) const {
    out.width = width_;
    out.height = height_;
    out.pixels.resize(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4);

    const uint8_t* yp = planes_[0].pixels(buf_sel_);
    const uint8_t* up = planes_[1].pixels(buf_sel_);
    const uint8_t* vp = planes_[2].pixels(buf_sel_);
    const int y_pitch = planes_[0].pitch;
    const int c_pitch = planes_[1].pitch;
    const int cw = (width_ + 3) >> 2;
    const int ch = (height_ + 3) >> 2;

    // Smooth bilinear chroma upsampling for clean YVU9 -> BGRA32 (BT.601)
    for (int y = 0; y < height_; ++y) {
        const uint8_t* yrow = yp + y * y_pitch;
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * width_ * 4;

        float fy = (static_cast<float>(y) + 0.5f) * 0.25f - 0.5f;
        int cy0 = std::clamp(static_cast<int>(std::floor(fy)), 0, ch - 1);
        int cy1 = std::clamp(cy0 + 1, 0, ch - 1);
        float wy = std::clamp(fy - static_cast<float>(cy0), 0.0f, 1.0f);

        const uint8_t* u0 = up + cy0 * c_pitch;
        const uint8_t* u1 = up + cy1 * c_pitch;
        const uint8_t* v0 = vp + cy0 * c_pitch;
        const uint8_t* v1 = vp + cy1 * c_pitch;

        for (int x = 0; x < width_; ++x) {
            int Y = (yrow[x] & 0x7F) << 1;

            float fx = (static_cast<float>(x) + 0.5f) * 0.25f - 0.5f;
            int cx0 = std::clamp(static_cast<int>(std::floor(fx)), 0, cw - 1);
            int cx1 = std::clamp(cx0 + 1, 0, cw - 1);
            float wx = std::clamp(fx - static_cast<float>(cx0), 0.0f, 1.0f);

            auto bilerp = [&](const uint8_t* r0, const uint8_t* r1) -> float {
                float a = static_cast<float>((r0[cx0] & 0x7F) << 1);
                float b = static_cast<float>((r0[cx1] & 0x7F) << 1);
                float c = static_cast<float>((r1[cx0] & 0x7F) << 1);
                float d = static_cast<float>((r1[cx1] & 0x7F) << 1);
                return (a * (1.0f - wx) + b * wx) * (1.0f - wy) +
                       (c * (1.0f - wx) + d * wx) * wy;
            };

            int U = static_cast<int>(std::lround(bilerp(u0, u1))) - 128;
            int V = static_cast<int>(std::lround(bilerp(v0, v1))) - 128;

            // Standard BT.601 YUV -> RGB
            int C = Y - 16;
            int R = (298 * C + 409 * V + 128) >> 8;
            int G = (298 * C - 100 * U - 208 * V + 128) >> 8;
            int B = (298 * C + 516 * U + 128) >> 8;

            dst[x * 4 + 0] = clamp_u8(B);
            dst[x * 4 + 1] = clamp_u8(G);
            dst[x * 4 + 2] = clamp_u8(R);
            dst[x * 4 + 3] = 255;
        }
    }
}

bool AviIndeo3Player::decode_frame(size_t frame_idx, ImageBGRA& out, bool restore_2x) {
    if (!open_ || frame_idx >= video_frames_.size()) return false;

    size_t start_idx = 0;
    if (decoded_frame_idx_ != SIZE_MAX && frame_idx == decoded_frame_idx_) {
        // Already decoded
    } else if (decoded_frame_idx_ != SIZE_MAX && frame_idx > decoded_frame_idx_) {
        // Check if there is a keyframe closer to frame_idx than decoded_frame_idx_
        size_t kf = frame_idx;
        while (kf > decoded_frame_idx_ && !video_frames_[kf].is_keyframe) --kf;
        start_idx = video_frames_[kf].is_keyframe ? kf : (decoded_frame_idx_ + 1);
        for (size_t i = start_idx; i <= frame_idx; ++i) {
            const auto& sl = video_frames_[i];
            if (!decode_iv32_packet(avi_data_.data() + sl.offset, sl.size)) return false;
        }
        decoded_frame_idx_ = frame_idx;
    } else {
        // Seeking backward or initial decode: rewind to nearest keyframe <= frame_idx
        size_t kf = frame_idx;
        while (kf > 0 && !video_frames_[kf].is_keyframe) --kf;
        for (size_t i = kf; i <= frame_idx; ++i) {
            const auto& sl = video_frames_[i];
            if (!decode_iv32_packet(avi_data_.data() + sl.offset, sl.size)) return false;
        }
        decoded_frame_idx_ = frame_idx;
    }

    yvu9_to_bgra(out);
    if (restore_2x && out.valid() && out.width <= 360) {
        out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.28f);
    }
    return out.valid();
}

bool AviIndeo3Player::decode_first_frame(const std::vector<uint8_t>& avi_bytes, const Indeo3Tables& tables, ImageBGRA& out) {
    AviIndeo3Player tmp;
    if (!tmp.open(avi_bytes, tables)) return false;
    return tmp.decode_frame(0, out, false);
}

} // namespace encarta
