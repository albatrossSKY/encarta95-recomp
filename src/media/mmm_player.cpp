#include "media/mmm_player.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>

namespace encarta {

namespace {

inline uint16_t rd_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
inline int32_t rd_i32_le(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32_le(p));
}
inline uint16_t rd_u16_be(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}
inline int16_t rd_i16_be(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16_be(p));
}
inline uint32_t rd_u32_be(const uint8_t* p) {
    return static_cast<uint32_t>((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
}

} // namespace

void MmmAnimationPlayer::close() {
    cast_.clear();
    dibs_.clear();
    cluts_.clear();
    default_pal16_.clear();
    default_pal256_.clear();
    frames_.clear();
    audio_pcm_ = {};
    stage_w_ = 320;
    stage_h_ = 240;
    cast_base_id_ = 1024;
    cast_start_ = 1;
    stage_color_ = 0;
    default_fps_ = 10.0;
    open_ = false;
    last_error_.clear();
}

bool MmmAnimationPlayer::decode_rmmp_dib(const uint8_t* data, size_t len, DecodedDib& out) const {
    if (len < 40) return false;
    uint32_t bi_size = rd_u32_le(data + 0);
    if (bi_size < 40 || bi_size > len) return false;

    int32_t w = rd_i32_le(data + 4);
    int32_t h_raw = rd_i32_le(data + 8);
    uint16_t bpp = rd_u16_le(data + 14);
    uint32_t comp = rd_u32_le(data + 16);
    uint32_t sz_img = rd_u32_le(data + 20);
    if (w <= 0 || h_raw == 0 || w > 4096 || std::abs(h_raw) > 4096) return false;

    bool top_down = (h_raw < 0) || (bpp == 1);
    int h = std::abs(h_raw);
    out.width = w;
    out.height = h;
    out.bpp = bpp;
    // In Windows RIFF RMMP DIBs, white (background) is ALWAYS the max palette index: 1 (1bpp), 15 (4bpp), 255 (8bpp)
    uint8_t bg_val = (bpp == 1) ? 1 : (bpp == 4 ? 15 : 255);
    out.indices.assign(static_cast<size_t>(w) * static_cast<size_t>(h), bg_val);

    const uint8_t* src = data + bi_size;
    size_t src_len = len - bi_size;

    auto set_px = [&](int x, int y, uint8_t idx) {
        if (x < 0 || x >= w || y < 0 || y >= h) return;
        int dst_y = top_down ? y : (h - 1 - y);
        out.indices[static_cast<size_t>(dst_y) * w + x] = idx;
    };

    if (comp == 0) {
        // BI_RGB uncompressed: RMMP uses 16-bit word-aligned rows (exact match to biSizeImage / h)
        size_t stride = ((static_cast<size_t>(w) * bpp + 15) / 16) * 2;
        if (sz_img > 0 && h > 0 && (sz_img % static_cast<uint32_t>(h)) == 0) {
            size_t img_stride = sz_img / static_cast<uint32_t>(h);
            if (img_stride >= (static_cast<size_t>(w) * bpp + 7) / 8) {
                stride = img_stride;
            }
        }
        for (int y = 0; y < h; ++y) {
            size_t row_off = static_cast<size_t>(y) * stride;
            if (row_off >= src_len) break;
            const uint8_t* row = src + row_off;
            size_t avail = src_len - row_off;
            if (bpp == 1) {
                for (int x = 0; x < w; ++x) {
                    size_t bi = static_cast<size_t>(x) >> 3;
                    if (bi >= avail) break;
                    uint8_t bit = (row[bi] >> (7 - (x & 7))) & 1u;
                    set_px(x, y, bit);
                }
            } else if (bpp == 4) {
                for (int x = 0; x < w; ++x) {
                    size_t bi = static_cast<size_t>(x) >> 1;
                    if (bi >= avail) break;
                    uint8_t nib = (x & 1) ? (row[bi] & 0x0Fu) : (row[bi] >> 4);
                    set_px(x, y, nib);
                }
            } else if (bpp == 8) {
                int cnt = std::min(w, static_cast<int>(avail));
                for (int x = 0; x < cnt; ++x) {
                    set_px(x, y, row[x]);
                }
            } else {
                return false;
            }
        }
    } else if (comp == 2 && bpp == 4) {
        // BI_RLE4
        size_t p = 0;
        int x = 0, y = 0;
        while (p + 1 < src_len && y < h) {
            uint8_t cnt = src[p++];
            uint8_t val = src[p++];
            if (cnt > 0) {
                uint8_t hi = val >> 4;
                uint8_t lo = val & 0x0Fu;
                for (int i = 0; i < cnt; ++i) {
                    set_px(x++, y, (i & 1) ? lo : hi);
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
                    int n = val;
                    size_t nbytes = static_cast<size_t>((n + 1) / 2);
                    for (int i = 0; i < n && p < src_len; ++i) {
                        uint8_t byte_v = src[p + static_cast<size_t>(i >> 1)];
                        uint8_t nib = (i & 1) ? (byte_v & 0x0Fu) : (byte_v >> 4);
                        set_px(x++, y, nib);
                    }
                    p += nbytes;
                    if (nbytes & 1u) ++p; // Word-aligned
                }
            }
        }
    } else if (comp == 1 && bpp == 8) {
        // BI_RLE8
        size_t p = 0;
        int x = 0, y = 0;
        while (p + 1 < src_len && y < h) {
            uint8_t cnt = src[p++];
            uint8_t val = src[p++];
            if (cnt > 0) {
                for (int i = 0; i < cnt; ++i) {
                    set_px(x++, y, val);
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
                    int n = val;
                    for (int i = 0; i < n && p < src_len; ++i) {
                        set_px(x++, y, src[p++]);
                    }
                    if (n & 1) ++p; // Word-aligned
                }
            }
        }
    } else {
        return false;
    }

    build_matte_mask(out);
    return true;
}

void MmmAnimationPlayer::build_matte_mask(DecodedDib& dib) const {
    int w = dib.width, h = dib.height;
    size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    dib.matte_mask.assign(n, 1);
    if (w <= 0 || h <= 0) return;

    uint8_t bg_idx = (dib.bpp == 1) ? 1 : (dib.bpp == 4 ? 15 : 255);
    std::queue<int> q;

    auto try_seed = [&](int x, int y) {
        size_t idx = static_cast<size_t>(y) * w + x;
        if (dib.matte_mask[idx] == 1 && dib.indices[idx] == bg_idx) {
            dib.matte_mask[idx] = 0;
            q.push(static_cast<int>(idx));
        }
    };

    for (int x = 0; x < w; ++x) {
        try_seed(x, 0);
        try_seed(x, h - 1);
    }
    for (int y = 0; y < h; ++y) {
        try_seed(0, y);
        try_seed(w - 1, y);
    }

    while (!q.empty()) {
        int cur = q.front();
        q.pop();
        int cx = cur % w;
        int cy = cur / w;
        if (cx > 0) try_seed(cx - 1, cy);
        if (cx + 1 < w) try_seed(cx + 1, cy);
        if (cy > 0) try_seed(cx, cy - 1);
        if (cy + 1 < h) try_seed(cx, cy + 1);
    }
}

const std::vector<MmmAnimationPlayer::Rgb>& MmmAnimationPlayer::resolve_palette(uint16_t clut_cast_id, int bpp) const {
    if (clut_cast_id != 0) {
        uint16_t rid = static_cast<uint16_t>(cast_base_id_ + clut_cast_id);
        auto it = cluts_.find(rid);
        if (it != cluts_.end() && !it->second.empty()) return it->second;
    }
    if (bpp == 8 && !default_pal256_.empty()) return default_pal256_;
    if (!default_pal16_.empty()) return default_pal16_;
    if (!default_pal256_.empty()) return default_pal256_;
    static const std::vector<Rgb> kFallback16 = {
        {255,255,255},{255,255,0},{255,102,0},{221,0,0},
        {255,0,153},{51,0,153},{0,0,204},{0,153,255},
        {0,170,0},{0,102,0},{102,51,0},{153,102,51},
        {187,187,187},{136,136,136},{68,68,68},{0,0,0}
    };
    return kFallback16;
}

bool MmmAnimationPlayer::open(const std::vector<uint8_t>& mmm_bytes, const std::vector<uint8_t>& paired_wav) {
    close();
    if (mmm_bytes.size() < 24 || std::memcmp(mmm_bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(mmm_bytes.data() + 8, "RMMP", 4) != 0) {
        last_error_ = "Not a valid RIFF RMMP (.MMM) animation";
        return false;
    }

    const uint8_t* vwcr_ptr = nullptr;
    size_t vwcr_len = 0;
    const uint8_t* vwsc_ptr = nullptr;
    size_t vwsc_len = 0;

    // 1. Scan all RIFF RMMP chunks
    size_t p = 12;
    while (p + 8 <= mmm_bytes.size()) {
        const uint8_t* h = mmm_bytes.data() + p;
        uint32_t clen = rd_u32_le(h + 4);
        size_t payload_off = p + 8;
        size_t next = payload_off + clen + (clen & 1u);
        if (payload_off + clen > mmm_bytes.size()) clen = static_cast<uint32_t>(mmm_bytes.size() - payload_off);

        const uint8_t* pl = mmm_bytes.data() + payload_off;

        if (clen > 6) {
            uint16_t res_id = rd_u16_le(pl);
            const uint8_t* body = pl + 6;
            size_t body_len = clen - 6;

            if (std::memcmp(h, "vwcf", 4) == 0 && body_len >= 20) {
                cast_base_id_ = rd_u16_be(body + 2);
                if (cast_base_id_ == 0) cast_base_id_ = 1024;
                int16_t top    = rd_i16_be(body + 4);
                int16_t left   = rd_i16_be(body + 6);
                int16_t bottom = rd_i16_be(body + 8);
                int16_t right  = rd_i16_be(body + 10);
                if (right > left && bottom > top && (right - left) <= 1600 && (bottom - top) <= 1200) {
                    stage_w_ = right - left;
                    stage_h_ = bottom - top;
                }
                cast_start_ = rd_u16_be(body + 12);
                uint8_t tempo = body[16];
                if (tempo >= 1 && tempo <= 60) default_fps_ = static_cast<double>(tempo);
                stage_color_ = rd_u16_be(body + 18);
            } else if (std::memcmp(h, "clut", 4) == 0 && body_len >= 6) {
                size_t ncols = body_len / 6;
                std::vector<Rgb> pal(ncols);
                for (size_t i = 0; i < ncols; ++i) {
                    pal[i].r = body[i * 6 + 0];
                    pal[i].g = body[i * 6 + 2];
                    pal[i].b = body[i * 6 + 4];
                }
                // Windows RIFF RMMP DIB pixels use fully reversed palette indexing: win_idx = (N - 1) - mac_idx
                // (so 0 = black, N-1 = white, and every color matches the reversed Mac CLUT 1:1).
                std::reverse(pal.begin(), pal.end());
                if (ncols == 16 && default_pal16_.empty()) default_pal16_ = pal;
                if (ncols == 256 && default_pal256_.empty()) default_pal256_ = pal;
                cluts_[res_id] = std::move(pal);
            } else if (std::memcmp(h, "dib ", 4) == 0) {
                DecodedDib dib;
                if (decode_rmmp_dib(body, body_len, dib)) {
                    dibs_[res_id] = std::move(dib);
                }
            } else if (std::memcmp(h, "vwcr", 4) == 0) {
                vwcr_ptr = body;
                vwcr_len = body_len;
            } else if (std::memcmp(h, "vwsc", 4) == 0) {
                vwsc_ptr = body;
                vwsc_len = body_len;
            }
        }

        if (next <= p) break;
        p = next;
    }

    // 2. Parse Cast Records (vwcr)
    if (vwcr_ptr && vwcr_len > 0) {
        size_t q = 0;
        uint16_t cid = cast_start_;
        while (q < vwcr_len) {
            uint8_t rlen = vwcr_ptr[q++];
            if (q + rlen > vwcr_len) break;
            if (rlen > 0) {
                const uint8_t* rec = vwcr_ptr + q;
                CastMember cm;
                cm.cast_id = cid;
                cm.type = rec[0];
                if (cm.type == 1 && rlen >= 24) {
                    cm.init_top    = rd_i16_be(rec + 4);
                    cm.init_left   = rd_i16_be(rec + 6);
                    cm.init_bottom = rd_i16_be(rec + 8);
                    cm.init_right  = rd_i16_be(rec + 10);
                    cm.reg_y       = rd_i16_be(rec + 20);
                    cm.reg_x       = rd_i16_be(rec + 22);
                    if (rlen >= 28) {
                        cm.bpp = rd_u16_be(rec + 24);
                        cm.clut_cast_id = rd_u16_be(rec + 26);
                    } else {
                        cm.bpp = 1;
                    }
                }
                cast_[cid] = cm;
            }
            q += rlen;
            ++cid;
        }
    }

    // 3. Parse Score Frames (vwsc)
    if (!vwsc_ptr || vwsc_len < 6) {
        last_error_ = "MMM missing vwsc score chunk";
        return false;
    }

    uint32_t total_sz = rd_u32_be(vwsc_ptr);
    size_t end = std::min<size_t>(vwsc_len, total_sz);
    std::array<uint8_t, 512> state{};
    uint16_t cur_clut = 0;
    size_t q = 4;

    while (q + 2 <= end) {
        uint16_t fsz = rd_u16_be(vwsc_ptr + q);
        if (fsz < 2 || q + fsz > end) break;
        size_t fp = q + 2;
        size_t fend = q + fsz;
        while (fp + 2 <= fend) {
            uint8_t nwords = vwsc_ptr[fp++];
            uint8_t off_words = vwsc_ptr[fp++];
            size_t nbytes = static_cast<size_t>(nwords) * 2;
            size_t boff = static_cast<size_t>(off_words) * 2;
            if (fp + nbytes > fend) break;
            if (boff + nbytes <= state.size()) {
                std::memcpy(state.data() + boff, vwsc_ptr + fp, nbytes);
            }
            fp += nbytes;
        }

        ScoreFrame sf;
        sf.tempo = state[4];
        uint16_t fclut = rd_u16_be(state.data() + 16);
        if (fclut != 0 && cluts_.count(static_cast<uint16_t>(cast_base_id_ + fclut)) > 0) {
            cur_clut = fclut;
        }
        sf.active_clut_id = cur_clut;

        for (int ch = 0; ch < 24; ++ch) {
            const uint8_t* s = state.data() + 32 + ch * 16;
            auto& sc = sf.channels[ch];
            sc.script_id   = s[0];
            sc.sprite_type = s[1];
            sc.fore_color  = static_cast<uint8_t>((s[2] + 0x80) & 0xFF);
            sc.back_color  = static_cast<uint8_t>((s[3] + 0x80) & 0xFF);
            sc.flags       = s[4];
            sc.ink         = s[5] & 0x3Fu;
            sc.cast_id     = rd_u16_be(s + 6);
            sc.pos_y       = rd_i16_be(s + 8);
            sc.pos_x       = rd_i16_be(s + 10);
            sc.height      = rd_u16_be(s + 12);
            sc.width       = rd_u16_be(s + 14);
        }

        frames_.push_back(sf);
        q += fsz;
    }

    if (frames_.empty()) {
        last_error_ = "MMM contains 0 score frames";
        return false;
    }

    // Use frame 0's explicit tempo if set
    if (frames_[0].tempo >= 1 && frames_[0].tempo <= 60) {
        default_fps_ = static_cast<double>(frames_[0].tempo);
    }

    // Decode paired WAV narration/soundtrack if present
    if (!paired_wav.empty()) {
        MediaDecoders::decode_wav(paired_wav, audio_pcm_);
    }

    open_ = true;
    return true;
}

bool MmmAnimationPlayer::render_frame(size_t frame_idx, ImageBGRA& out, bool restore_2x) const {
    if (!open_ || frame_idx >= frames_.size()) return false;
    const auto& sf = frames_[frame_idx];

    out.width = stage_w_;
    out.height = stage_h_;
    out.pixels.resize(static_cast<size_t>(stage_w_) * static_cast<size_t>(stage_h_) * 4);

    // Clear stage with stage background color (Director Mac index 0 = white = pal.back())
    const auto& bg_pal = resolve_palette(sf.active_clut_id, 4);
    auto score_color = [&](const std::vector<Rgb>& pal, uint8_t mac_idx) -> Rgb {
        if (pal.empty()) return {0, 0, 0};
        if (mac_idx == 0) return pal.back(); // Mac index 0 = white
        if (mac_idx == 255 || mac_idx >= pal.size() - 1) return pal.front(); // Mac index 15/255 = black
        return pal[(pal.size() - 1) - mac_idx];
    };
    Rgb bg = score_color(bg_pal, static_cast<uint8_t>(stage_color_ & 0xFF));
    for (size_t i = 0; i < out.pixels.size(); i += 4) {
        out.pixels[i + 0] = bg.b;
        out.pixels[i + 1] = bg.g;
        out.pixels[i + 2] = bg.r;
        out.pixels[i + 3] = 255;
    }

    auto put_px = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
        if (x < 0 || x >= stage_w_ || y < 0 || y >= stage_h_) return;
        size_t o = (static_cast<size_t>(y) * stage_w_ + x) * 4;
        out.pixels[o + 0] = b;
        out.pixels[o + 1] = g;
        out.pixels[o + 2] = r;
        out.pixels[o + 3] = 255;
    };

    auto dib_color = [&](const std::vector<Rgb>& pal, uint8_t idx) -> Rgb {
        if (pal.empty()) return {0, 0, 0};
        if (idx < pal.size()) return pal[idx];
        return pal[idx % pal.size()];
    };

    // Composite all 24 sprite channels in painter's order (0..23)
    for (int ch = 0; ch < 24; ++ch) {
        const auto& sp = sf.channels[ch];
        if (sp.sprite_type == 0) continue;

        // Bitmap sprites (type 1 = Bitmap, 16 = 1-bit Bitmap/Cast, 7 = Text-as-bitmap)
        if (sp.cast_id != 0 && (sp.sprite_type == 1 || sp.sprite_type == 16 || sp.sprite_type == 7)) {
            uint16_t res_id = static_cast<uint16_t>(cast_base_id_ + sp.cast_id);
            auto dit = dibs_.find(res_id);
            if (dit == dibs_.end()) continue;
            const DecodedDib& dib = dit->second;
            if (dib.width <= 0 || dib.height <= 0) continue;

            int reg_dx = dib.width / 2;
            int reg_dy = dib.height / 2;
            uint16_t pal_id = sf.active_clut_id;
            auto cit = cast_.find(sp.cast_id);
            if (cit != cast_.end()) {
                reg_dx = cit->second.reg_x - cit->second.init_left;
                reg_dy = cit->second.reg_y - cit->second.init_top;
                if (cit->second.clut_cast_id != 0) pal_id = cit->second.clut_cast_id;
            }

            int dst_w = (sp.width > 0) ? static_cast<int>(sp.width) : dib.width;
            int dst_h = (sp.height > 0) ? static_cast<int>(sp.height) : dib.height;
            int dst_x0 = sp.pos_x - (reg_dx * dst_w) / std::max(1, dib.width);
            int dst_y0 = sp.pos_y - (reg_dy * dst_h) / std::max(1, dib.height);

            const auto& pal = resolve_palette(pal_id, dib.bpp);
            Rgb fg_rgb = score_color(pal, sp.fore_color);
            Rgb bg_rgb = score_color(pal, sp.back_color);
            uint8_t bg_idx = (dib.bpp == 1) ? 1 : (dib.bpp == 4 ? 15 : 255);

            bool is_matte = (sp.ink == 8);
            bool is_trans = (sp.ink == 36 || sp.ink == 1 || sp.ink == 9);
            bool is_rev   = (sp.ink == 2);

            int y_min = std::max(0, dst_y0);
            int y_max = std::min(stage_h_, dst_y0 + dst_h);
            int x_min = std::max(0, dst_x0);
            int x_max = std::min(stage_w_, dst_x0 + dst_w);

            for (int dy = y_min; dy < y_max; ++dy) {
                int sy = ((dy - dst_y0) * dib.height) / std::max(1, dst_h);
                sy = std::clamp(sy, 0, dib.height - 1);
                for (int dx = x_min; dx < x_max; ++dx) {
                    int sx = ((dx - dst_x0) * dib.width) / std::max(1, dst_w);
                    sx = std::clamp(sx, 0, dib.width - 1);
                    size_t si = static_cast<size_t>(sy) * dib.width + sx;
                    uint8_t idx = dib.indices[si];

                    if (is_matte && dib.matte_mask[si] == 0) continue;
                    if (is_trans && idx == bg_idx) continue;

                    Rgb c;
                    if (dib.bpp == 1) {
                        c = (idx == 0) ? fg_rgb : bg_rgb;
                    } else {
                        c = dib_color(pal, idx);
                    }

                    if (is_rev) {
                        size_t o = (static_cast<size_t>(dy) * stage_w_ + dx) * 4;
                        out.pixels[o + 0] ^= static_cast<uint8_t>(255 - c.b);
                        out.pixels[o + 1] ^= static_cast<uint8_t>(255 - c.g);
                        out.pixels[o + 2] ^= static_cast<uint8_t>(255 - c.r);
                    } else {
                        put_px(dx, dy, c.r, c.g, c.b);
                    }
                }
            }
        } else if (sp.sprite_type == 2 || sp.sprite_type == 12) {
            // Filled or outlined rectangle shape
            const auto& pal = resolve_palette(sf.active_clut_id, 4);
            Rgb fg = score_color(pal, sp.fore_color);
            int x0 = sp.pos_x, y0 = sp.pos_y, x1 = x0 + sp.width, y1 = y0 + sp.height;
            int line_w = std::max(1, static_cast<int>(sp.flags & 0x0F));
            for (int y = std::max(0, y0); y < std::min(stage_h_, y1); ++y) {
                for (int x = std::max(0, x0); x < std::min(stage_w_, x1); ++x) {
                    bool border = (x - x0 < line_w || x1 - 1 - x < line_w || y - y0 < line_w || y1 - 1 - y < line_w);
                    if (sp.sprite_type == 2 || border) {
                        put_px(x, y, fg.r, fg.g, fg.b);
                    }
                }
            }
        } else if (sp.sprite_type == 5 || sp.sprite_type == 6) {
            // Diagonal/straight line (5 = top-left to bottom-right, 6 = bottom-left to top-right)
            const auto& pal = resolve_palette(sf.active_clut_id, 4);
            Rgb fg = score_color(pal, sp.fore_color);
            int x0 = sp.pos_x;
            int y0 = (sp.sprite_type == 5) ? sp.pos_y : (sp.pos_y + sp.height);
            int x1 = sp.pos_x + sp.width;
            int y1 = (sp.sprite_type == 5) ? (sp.pos_y + sp.height) : sp.pos_y;
            int steps = std::max(1, std::max(std::abs(x1 - x0), std::abs(y1 - y0)));
            int thick = std::max(1, static_cast<int>(sp.flags & 0x07));
            for (int s = 0; s <= steps; ++s) {
                int lx = x0 + ((x1 - x0) * s) / steps;
                int ly = y0 + ((y1 - y0) * s) / steps;
                for (int ty = 0; ty < thick; ++ty) {
                    for (int tx = 0; tx < thick; ++tx) {
                        put_px(lx + tx, ly + ty, fg.r, fg.g, fg.b);
                    }
                }
            }
        }
    }

    if (restore_2x && out.valid() && out.width <= 460) {
        out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.22f);
    }
    return true;
}

bool MmmAnimationPlayer::render_first_frame(const std::vector<uint8_t>& mmm_bytes, ImageBGRA& out) {
    MmmAnimationPlayer tmp;
    if (!tmp.open(mmm_bytes)) return false;
    // Pick frame 10% into the movie if frame 0 is blank white
    size_t idx = (tmp.frame_count() > 5) ? std::min<size_t>(5, tmp.frame_count() - 1) : 0;
    return tmp.render_frame(idx, out, false);
}

} // namespace encarta
