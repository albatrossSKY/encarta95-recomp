#include "mindmaze/mindmaze_engine.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <queue>

namespace encarta {

namespace {

uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

int16_t rd_i16(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16(p));
}

uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string to_upper_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_nul_space(const uint8_t* p, size_t len) {
    size_t n = 0;
    while (n < len && p[n] != 0) ++n;
    std::string s(reinterpret_cast<const char*>(p), n);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t st = 0;
    while (st < s.size() && (s[st] == ' ' || s[st] == '\t')) ++st;
    if (st > 0) s.erase(0, st);
    return s;
}

uint32_t xorshift32(uint32_t& state) {
    if (state == 0) state = 0x19950927u;
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

// Detect whether a decoded MM95BAG.M12 bitmap is a double-wide side-by-side Color+Mask sheet!
bool is_double_wide_mask_sheet(const ImageBGRA& img) {
    if (!img.valid() || (img.width & 1) != 0 || img.width < 16) return false;
    int half = img.width / 2;
    // Sample pixels across the right half: authentic MindMaze masks are purely B&W (0 or 255)
    int checked = 0, bw_ok = 0;
    int step_y = std::max(1, img.height / 16);
    int step_x = std::max(1, half / 16);
    for (int y = 0; y < img.height; y += step_y) {
        const uint8_t* row = img.pixels.data() + static_cast<size_t>(y) * img.width * 4;
        for (int x = half; x < img.width; x += step_x) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4;
            bool is_black = (px[0] <= 12 && px[1] <= 12 && px[2] <= 12);
            bool is_white = (px[0] >= 243 && px[1] >= 243 && px[2] >= 243);
            ++checked;
            if (is_black || is_white) ++bw_ok;
        }
    }
    return checked > 0 && (bw_ok * 100 >= checked * 96);
}

// Maps MM95.EXE PIC role_id (31..39) to 0-based Encarta category index (0..8)
int role_id_to_cat_idx(uint16_t role_id) {
    switch (role_id) {
        case 33: return 0; // Physical Science & Technology
        case 31: return 1; // Life Science
        case 32: return 2; // Geography
        case 39: return 3; // History
        case 34: return 4; // Social Science
        case 35: return 5; // Religion & Philosophy
        case 36: return 6; // Art, Language & Literature
        case 37: return 7; // Performing Arts
        case 38: return 8; // Sports, Games, Hobbies & Pets
        default: return 0;
    }
}

} // namespace

bool MindMazeEngine::open(const IsoFilesystem& fs) {
    close();
    fs_ = &fs;

    if (!bag_m12_.open(fs, "ENCYC95/MM/INTERACT/MM95BAG.M12")) {
        return false;
    }
    mm95_ne_.open(fs, "ENCYC95/MM/INTERACT/MM95.EXE");

    if (!load_questions_and_index(fs)) {
        close();
        return false;
    }
    load_mm95_tables(fs);
    open_ = true;
    return true;
}

void MindMazeEngine::close() {
    bag_m12_.close();
    mm95_ne_.close();
    questions_.clear();
    for (auto& b : buckets_) b.clear();
    sprite_defs_.clear();
    sprite_map_.clear();
    characters_.clear();
    victory_message_.clear();
    fs_ = nullptr;
    open_ = false;
}

size_t MindMazeEngine::dialogue_count() const {
    size_t total = 0;
    for (const auto& c : characters_) total += c.dialogues.size();
    return total;
}

bool MindMazeEngine::load_questions_and_index(const IsoFilesystem& fs) {
    std::vector<uint8_t> db_raw, idx_raw;
    if (!fs.read_file("ENCYC95/MM/INTERACT/MINDMAZE.DB", db_raw) || db_raw.size() < 64) return false;
    if (!fs.read_file("ENCYC95/MM/INTERACT/MINDMAZE.IDX", idx_raw) || idx_raw.size() < kBucketCount * 4) return false;

    std::unordered_map<uint32_t, uint32_t> off_to_qidx;
    off_to_qidx.reserve(12000);
    questions_.clear();
    questions_.reserve(9500);

    size_t pos = 0;
    while (pos + 8 <= db_raw.size()) {
        uint32_t rec_off = static_cast<uint32_t>(pos);
        uint32_t subcat = rd_u32(db_raw.data() + pos);
        uint32_t qlen   = rd_u32(db_raw.data() + pos + 4);
        pos += 8;
        if (pos + qlen > db_raw.size()) break;

        MindMazeQuestion q;
        q.record_index = static_cast<uint32_t>(questions_.size());
        q.subcat_idx = static_cast<uint16_t>(subcat);
        q.question = trim_nul_space(db_raw.data() + pos, qlen);
        pos += qlen;

        bool ok = true;
        for (int c = 0; c < 4; ++c) {
            if (pos >= db_raw.size()) { ok = false; break; }
            uint8_t alen = db_raw[pos++];
            if (pos + alen + 4 > db_raw.size()) { ok = false; break; }
            q.choices[c].text = trim_nul_space(db_raw.data() + pos, alen);
            pos += alen;
            uint32_t raw_ctx = rd_u32(db_raw.data() + pos);
            pos += 4;
            q.choices[c].encarta_ctx_id = (raw_ctx != 0) ? (raw_ctx | 1u) : 0;
        }
        if (!ok) break;

        off_to_qidx[rec_off] = q.record_index;
        questions_.push_back(std::move(q));
    }

    if (questions_.empty()) return false;

    uint32_t counts[kBucketCount]{};
    for (int b = 0; b < kBucketCount; ++b) {
        counts[b] = rd_u32(idx_raw.data() + b * 4);
        buckets_[b].clear();
        buckets_[b].reserve(counts[b]);
    }

    size_t ipos = kBucketCount * 4;
    for (int b = 0; b < kBucketCount; ++b) {
        uint8_t cat = static_cast<uint8_t>(b / kDifficultyCount);
        uint8_t diff = static_cast<uint8_t>(b % kDifficultyCount);
        for (uint32_t k = 0; k < counts[b]; ++k) {
            if (ipos + 8 > idx_raw.size()) break;
            uint32_t db_off = rd_u32(idx_raw.data() + ipos + 4);
            ipos += 8;
            auto it = off_to_qidx.find(db_off);
            if (it != off_to_qidx.end()) {
                uint32_t qi = it->second;
                questions_[qi].cat_idx = cat;
                questions_[qi].difficulty = diff;
                buckets_[b].push_back(qi);
            }
        }
    }

    return true;
}

void MindMazeEngine::load_mm95_tables(const IsoFilesystem& fs) {
    std::vector<uint8_t> exe;
    if (!fs.read_file("ENCYC95/MM/INTERACT/MM95.EXE", exe) || exe.size() < 0x93000) return;

    uint32_t ne_off = rd_u32(exe.data() + 0x3C);
    if (ne_off + 0x40 > exe.size() || exe[ne_off] != 'N' || exe[ne_off + 1] != 'E') return;
    uint16_t seg_cnt    = rd_u16(exe.data() + ne_off + 0x1C);
    uint16_t seg_off    = ne_off + rd_u16(exe.data() + ne_off + 0x22);
    uint16_t align_sh   = rd_u16(exe.data() + ne_off + 0x32);

    size_t seg70_off = 0, seg70_len = 0;
    size_t ds73_off = 0, ds73_len = 0;

    const char* needle = "NDOOR.DI$";
    auto ndoor_it = std::search(exe.begin(), exe.end(), needle, needle + 9);
    if (ndoor_it != exe.end()) {
        size_t ndoor_file_off = static_cast<size_t>(ndoor_it - exe.begin());
        for (uint16_t i = 0; i < seg_cnt && seg_off + (i + 1) * 8 <= exe.size(); ++i) {
            uint16_t sec = rd_u16(exe.data() + seg_off + i * 8);
            uint16_t len = rd_u16(exe.data() + seg_off + i * 8 + 2);
            size_t foff = static_cast<size_t>(sec) << align_sh;
            size_t flen = (len == 0) ? 65536 : len;
            if (ndoor_file_off >= foff && ndoor_file_off < foff + flen) {
                seg70_off = foff;
                seg70_len = std::min(flen, exe.size() - foff);
                break;
            }
        }
        if (seg70_len > 0) {
            uint16_t ndoor_seg_off = static_cast<uint16_t>(ndoor_file_off - seg70_off);
            uint8_t pat[2] = { static_cast<uint8_t>(ndoor_seg_off & 0xFF), static_cast<uint8_t>(ndoor_seg_off >> 8) };
            for (uint16_t i = 0; i < seg_cnt && seg_off + (i + 1) * 8 <= exe.size(); ++i) {
                uint16_t sec = rd_u16(exe.data() + seg_off + i * 8);
                uint16_t len = rd_u16(exe.data() + seg_off + i * 8 + 2);
                uint16_t fl  = rd_u16(exe.data() + seg_off + i * 8 + 4);
                if (!(fl & 1)) continue;
                size_t foff = static_cast<size_t>(sec) << align_sh;
                size_t flen = std::min<size_t>((len == 0) ? 65536 : len, (foff < exe.size()) ? exe.size() - foff : 0);
                auto hit = std::search(exe.begin() + foff, exe.begin() + foff + flen, pat, pat + 2);
                if (hit != exe.begin() + foff + flen) {
                    ds73_off = static_cast<size_t>(hit - exe.begin());
                    ds73_len = foff + flen - ds73_off;
                    break;
                }
            }
        }
    }

    if (seg70_len > 0 && ds73_len >= 34) {
        size_t pos = ds73_off;
        for (int i = 0; i < 96 && pos + 34 <= ds73_off + ds73_len; ++i, pos += 34) {
            const uint8_t* r = exe.data() + pos;
            uint16_t str_off = rd_u16(r + 0);
            if (str_off >= seg70_len) break;
            std::string nm = trim_nul_space(exe.data() + seg70_off + str_off, seg70_len - str_off);
            std::string up = to_upper_ascii(nm);
            if (up.size() < 5 || up.compare(up.size() - 4, 4, ".DI$") != 0) break;

            MindMazeSpriteDef def;
            def.stream_name = up;
            def.x           = rd_i16(r + 4);
            def.y           = rd_i16(r + 6);
            def.hit_x1      = rd_u16(r + 12);
            def.hit_y1      = rd_u16(r + 14);
            def.hit_x2      = rd_u16(r + 16);
            def.hit_y2      = rd_u16(r + 18);
            for (int k = 0; k < 6; ++k) def.flags[k] = rd_u16(r + 20 + k * 2);
            def.transparent = (def.flags[0] != 0);
            def.role_id     = rd_u16(r + 32);

            sprite_map_[def.stream_name] = sprite_defs_.size();
            sprite_defs_.push_back(std::move(def));
        }
    }

    const char* first_line = "Ugh! Be quiet, will you?";
    auto dstart = std::search(exe.begin(), exe.end(), first_line, first_line + std::strlen(first_line));
    if (dstart != exe.end()) {
        size_t start_off = static_cast<size_t>(dstart - exe.begin());
        size_t end_off = std::min(exe.size(), start_off + 0x7000);
        std::vector<std::string> lines;
        size_t p = start_off;
        while (p < end_off) {
            while (p < end_off && exe[p] == 0) ++p;
            size_t s0 = p;
            while (p < end_off && exe[p] != 0) ++p;
            if (p > s0 + 20) {
                bool valid = true;
                for (size_t k = s0; k < p; ++k) {
                    uint8_t b = exe[k];
                    if (!(b >= 32 && b < 127) && b != '\n' && b != '\r' && b != '\t' && b < 128) {
                        valid = false;
                        break;
                    }
                }
                if (valid) {
                    std::string s(reinterpret_cast<const char*>(exe.data() + s0), p - s0);
                    lines.push_back(s);
                    if (s.rfind("Congratulations, traveler.", 0) == 0) {
                        victory_message_ = s;
                        lines.pop_back();
                        break;
                    }
                }
            }
        }

        struct CharGroup { const char* name; const char* stem; int count; };
        const CharGroup groups[] = {
            {"The Alchemist",            "ALCHEM",   5},
            {"The Scheming Duke",        "DUKE",     5},
            {"The Court Jester",         "JESTER",   5},
            {"The King",                 "KING",     5},
            {"Lady of the Court",        "LADY",     5},
            {"Time-Lost Prisoner",       "MANINST",  5},
            {"Middle Eastern Traveler",  "METRAVEL", 4},
            {"The Queen",                "QUEEN",    5},
            {"Second Lady",              "SECNLDY",  4},
            {"Joseph the Servant",       "SERVANT",  5},
            {"The Sorceress",            "SORCERES", 5},
            {"Castle Guard",             "SUITARM",  5},
            {"Polly the Parrot",         "PARROT",   5},
            {"Asian Merchant",           "ASIANTRA", 4},
        };
        size_t cur = 0;
        characters_.clear();
        for (const auto& g : groups) {
            MindMazeCharacterInfo ci;
            ci.name = g.name;
            ci.sprite_stem = g.stem;
            for (int k = 0; k < g.count && cur < lines.size(); ++k, ++cur) {
                ci.dialogues.push_back(lines[cur]);
            }
            characters_.push_back(std::move(ci));
        }
    }
}

const MindMazeSpriteDef* MindMazeEngine::find_sprite_def(const std::string& stream_name) const {
    auto it = sprite_map_.find(to_upper_ascii(stream_name));
    return (it != sprite_map_.end()) ? &sprite_defs_[it->second] : nullptr;
}

int MindMazeEngine::character_index_for_sprite(const std::string& stream_name) const {
    std::string up = to_upper_ascii(stream_name);
    for (int i = 0; i < static_cast<int>(characters_.size()); ++i) {
        if (up.rfind(characters_[i].sprite_stem, 0) == 0) return i;
    }
    return -1;
}

const MindMazeQuestion* MindMazeEngine::pick_question(
    int cat_filter, int difficulty, const std::vector<bool>& used_flags, uint32_t& rng_state) const {

    if (questions_.empty()) return nullptr;
    int diff = std::clamp(difficulty, 0, kDifficultyCount - 1);

    std::vector<uint32_t> candidates;
    auto add_bucket = [&](int c, int d) {
        const auto& b = buckets_[c * kDifficultyCount + d];
        for (uint32_t qi : b) {
            if (qi < used_flags.size() && used_flags[qi]) continue;
            candidates.push_back(qi);
        }
    };

    if (cat_filter >= 0 && cat_filter < kCategoryCount) {
        add_bucket(cat_filter, diff);
        if (candidates.empty()) {
            for (int d = 0; d < kDifficultyCount; ++d) add_bucket(cat_filter, d);
        }
    } else {
        for (int c = 0; c < kCategoryCount; ++c) add_bucket(c, diff);
    }

    if (candidates.empty()) {
        int c = (cat_filter >= 0 && cat_filter < kCategoryCount) ? cat_filter : (xorshift32(rng_state) % kCategoryCount);
        const auto& b = buckets_[c * kDifficultyCount + diff];
        if (!b.empty()) return &questions_[b[xorshift32(rng_state) % b.size()]];
        return &questions_[xorshift32(rng_state) % questions_.size()];
    }

    uint32_t pick = candidates[xorshift32(rng_state) % candidates.size()];
    return &questions_[pick];
}

bool MindMazeEngine::load_bag_image(const std::string& stream_name, ImageBGRA& out, bool apply_mask, bool restore_2x) const {
    if (!open_) return false;
    std::vector<uint8_t> raw;
    if (!bag_m12_.read_stream(stream_name, raw)) return false;

    ImageBGRA img;
    if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;

    if (apply_mask && is_double_wide_mask_sheet(img)) {
        // Unpack authentic 1995 MindMaze double-wide [Color | B&W Mask] sheet into crisp premultiplied BGRA!
        int sw = img.width / 2;
        ImageBGRA split;
        split.width = sw;
        split.height = img.height;
        split.pixels.resize(static_cast<size_t>(sw) * img.height * 4, 0);
        for (int y = 0; y < img.height; ++y) {
            const uint8_t* src_row = img.pixels.data() + static_cast<size_t>(y) * img.width * 4;
            uint8_t* dst_row = split.pixels.data() + static_cast<size_t>(y) * sw * 4;
            for (int x = 0; x < sw; ++x) {
                const uint8_t* cpx = src_row + static_cast<size_t>(x) * 4;
                const uint8_t* mpx = src_row + static_cast<size_t>(x + sw) * 4;
                // Mask right half: WHITE (255) = transparent, BLACK (0) = opaque!
                if (mpx[0] < 128) {
                    dst_row[x * 4 + 0] = cpx[0];
                    dst_row[x * 4 + 1] = cpx[1];
                    dst_row[x * 4 + 2] = cpx[2];
                    dst_row[x * 4 + 3] = 255;
                }
            }
        }
        img = std::move(split);
    } else if (apply_mask && img.width > 2 && img.height > 2) {
        // Single-width emblem/sprite (e.g. RIBBON/MEDAL/RING/TROPHY): BFS edge flood-fill
        // keyed to top-left corner color so exterior parchment becomes crisp alpha=0 without
        // piercing any interior highlights.
        const uint8_t kb = img.pixels[0], kg = img.pixels[1], kr = img.pixels[2];
        const int w = img.width, h = img.height;
        std::vector<uint8_t> vis(static_cast<size_t>(w) * h, 0);
        std::queue<std::pair<int, int>> q;
        auto try_seed = [&](int sx, int sy) {
            size_t idx = static_cast<size_t>(sy) * w + sx;
            if (vis[idx]) return;
            const uint8_t* p = img.pixels.data() + idx * 4;
            int diff = std::abs(static_cast<int>(p[0]) - kb)
                     + std::abs(static_cast<int>(p[1]) - kg)
                     + std::abs(static_cast<int>(p[2]) - kr);
            if (diff <= 24) {
                vis[idx] = 1;
                q.push({sx, sy});
            }
        };
        for (int x = 0; x < w; ++x) { try_seed(x, 0); try_seed(x, h - 1); }
        for (int y = 0; y < h; ++y) { try_seed(0, y); try_seed(w - 1, y); }
        while (!q.empty()) {
            auto [cx, cy] = q.front();
            q.pop();
            uint8_t* p = img.pixels.data() + (static_cast<size_t>(cy) * w + cx) * 4;
            p[0] = p[1] = p[2] = p[3] = 0;
            if (cx > 0)     try_seed(cx - 1, cy);
            if (cx + 1 < w) try_seed(cx + 1, cy);
            if (cy > 0)     try_seed(cx, cy - 1);
            if (cy + 1 < h) try_seed(cx, cy + 1);
        }
    }

    if (restore_2x) {
        out = MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.28f);
    } else {
        out = std::move(img);
    }
    return out.valid();
}

bool MindMazeEngine::load_title_banner(ImageBGRA& out, bool restore_2x) const {
    if (!mm95_ne_.is_open()) return false;
    std::vector<uint8_t> raw;
    if (!mm95_ne_.read_resource_by_id(NeResourceReader::kRtBitmap, 163, raw)) {
        return load_bag_image("LOGONSCR.DI$", out, false, restore_2x);
    }
    ImageBGRA img;
    if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;
    if (restore_2x) {
        out = MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.25f);
    } else {
        out = std::move(img);
    }
    return out.valid();
}

void MindMazeEngine::blit_masked_sprite(ImageBGRA& canvas, const std::string& stream_name, int dst_x, int dst_y) const {
    if (stream_name.empty() || !canvas.valid()) return;
    ImageBGRA sp;
    if (!load_bag_image(stream_name, sp, true, false) || !sp.valid()) return;

    for (int sy = 0; sy < sp.height; ++sy) {
        int dy = dst_y + sy;
        if (dy < 0 || dy >= canvas.height) continue;
        const uint8_t* srow = sp.pixels.data() + static_cast<size_t>(sy) * sp.width * 4;
        uint8_t* drow = canvas.pixels.data() + static_cast<size_t>(dy) * canvas.width * 4;
        for (int sx = 0; sx < sp.width; ++sx) {
            int dx = dst_x + sx;
            if (dx < 0 || dx >= canvas.width) continue;
            const uint8_t* px = srow + static_cast<size_t>(sx) * 4;
            if (px[3] >= 128) {
                drow[dx * 4 + 0] = px[0];
                drow[dx * 4 + 1] = px[1];
                drow[dx * 4 + 2] = px[2];
                drow[dx * 4 + 3] = 255;
            }
        }
    }
}

void MindMazeEngine::generate_floor(
    int level_1based, uint32_t& rng_state,
    std::array<MindMazeRoom, kGridSize * kGridSize>& out_grid,
    int& out_start_x, int& out_start_y,
    int& out_tower_x, int& out_tower_y) const {

    for (auto& r : out_grid) r = {};

    // Start at bottom center (2, 4) and carve a rich connected castle floor of 11..15 rooms
    out_start_x = 2;
    out_start_y = 4;
    const int target_rooms = std::min(16, 10 + level_1based * 2); // L1=12, L2=14, L3=16 rooms

    auto cell = [&](int x, int y) -> MindMazeRoom& { return out_grid[y * kGridSize + x]; };
    cell(out_start_x, out_start_y).exists = true;
    cell(out_start_x, out_start_y).visited = true;
    cell(out_start_x, out_start_y).revealed = true;
    cell(out_start_x, out_start_y).is_entrance = true;

    std::vector<std::pair<int, int>> frontier = {{out_start_x, out_start_y}};
    int placed = 1;
    const int dx4[4] = {0, 0, 1, -1};
    const int dy4[4] = {-1, 1, 0, 0};

    while (placed < target_rooms && !frontier.empty()) {
        // Biased toward recent rooms to produce winding corridors & interesting wings
        size_t fi = (xorshift32(rng_state) % 3 != 0) ? (frontier.size() - 1) : (xorshift32(rng_state) % frontier.size());
        auto [cx, cy] = frontier[fi];

        int dirs[4] = {0, 1, 2, 3};
        for (int i = 3; i > 0; --i) std::swap(dirs[i], dirs[xorshift32(rng_state) % (i + 1)]);

        bool expanded = false;
        for (int d : dirs) {
            int nx = cx + dx4[d], ny = cy + dy4[d];
            if (nx < 0 || nx >= kGridSize || ny < 0 || ny >= kGridSize) continue;
            if (cell(nx, ny).exists) continue;
            cell(nx, ny).exists = true;
            if (d == 0)      { cell(cx, cy).door_n = true; cell(nx, ny).door_s = true; }
            else if (d == 1) { cell(cx, cy).door_s = true; cell(nx, ny).door_n = true; }
            else if (d == 2) { cell(cx, cy).door_e = true; cell(nx, ny).door_w = true; }
            else             { cell(cx, cy).door_w = true; cell(nx, ny).door_e = true; }
            frontier.push_back({nx, ny});
            ++placed;
            expanded = true;
            break;
        }
        if (!expanded) {
            frontier.erase(frontier.begin() + static_cast<ptrdiff_t>(fi));
        }
    }

    // Add 2-3 loop doors between adjacent existing rooms so navigation feels like a real castle
    for (int extra = 0; extra < 4; ++extra) {
        int x = static_cast<int>(xorshift32(rng_state) % kGridSize);
        int y = static_cast<int>(xorshift32(rng_state) % kGridSize);
        if (!cell(x, y).exists) continue;
        int d = static_cast<int>(xorshift32(rng_state) % 4);
        int nx = x + dx4[d], ny = y + dy4[d];
        if (nx < 0 || nx >= kGridSize || ny < 0 || ny >= kGridSize || !cell(nx, ny).exists) continue;
        if (d == 0)      { cell(x, y).door_n = true; cell(nx, ny).door_s = true; }
        else if (d == 1) { cell(x, y).door_s = true; cell(nx, ny).door_n = true; }
        else if (d == 2) { cell(x, y).door_e = true; cell(nx, ny).door_w = true; }
        else             { cell(x, y).door_w = true; cell(nx, ny).door_e = true; }
    }

    // BFS from entrance to place the Tower Stairs Room (`DOORTOW.DI$`) at the farthest room
    // whose North wall is free (so DOORTOW sits majestically centered on the North wall!)
    int dist[kGridSize * kGridSize];
    std::fill(std::begin(dist), std::end(dist), -1);
    std::queue<std::pair<int, int>> q;
    q.push({out_start_x, out_start_y});
    dist[out_start_y * kGridSize + out_start_x] = 0;

    out_tower_x = out_start_x;
    out_tower_y = out_start_y;
    int best_score = -1;

    while (!q.empty()) {
        auto [cx, cy] = q.front();
        q.pop();
        int cd = dist[cy * kGridSize + cx];
        const auto& r = cell(cx, cy);
        if (!(cx == out_start_x && cy == out_start_y)) {
            int sc = cd * 10 + (r.door_n ? 0 : 25);
            if (sc > best_score) {
                best_score = sc;
                out_tower_x = cx;
                out_tower_y = cy;
            }
        }
        const bool open_d[4] = {r.door_n, r.door_s, r.door_e, r.door_w};
        for (int d = 0; d < 4; ++d) {
            if (!open_d[d]) continue;
            int nx = cx + dx4[d], ny = cy + dy4[d];
            if (nx >= 0 && nx < kGridSize && ny >= 0 && ny < kGridSize && dist[ny * kGridSize + nx] < 0) {
                dist[ny * kGridSize + nx] = cd + 1;
                q.push({nx, ny});
            }
        }
    }
    cell(out_tower_x, out_tower_y).is_tower = true;
    // Ensure Tower room's North wall displays DOORTOW.DI$ cleanly (remove north exit if it somehow existed)
    if (cell(out_tower_x, out_tower_y).door_n && out_tower_y > 0) {
        // Keep connectivity: only clear door_n if tower room still has >= 1 other door
        const auto& tr = cell(out_tower_x, out_tower_y);
        if (tr.door_s || tr.door_e || tr.door_w) {
            cell(out_tower_x, out_tower_y).door_n = false;
            cell(out_tower_x, out_tower_y - 1).door_s = false;
        }
    }

    // Decorate every room authentically using MM95.EXE's 1:1 sprite collision flags!
    const char* ceilings[] = { "", "CEILING1.DI$", "CEILING2.DI$", "CEILING3.DI$" };
    const char* floors[]   = { "", "CARPET1.DI$", "CARPET2.DI$", "FLRCOVR1.DI$", "CHKFLOOR.DI$" };
    const char* props[] = {
        "BOOKSHLF.DI$", "BROOM.DI$", "CANDLE1.DI$", "CANDLE2.DI$", "DTABLE1.DI$", "DTABLE2.DI$",
        "FURNITUR.DI$", "SHELF.DI$", "TABLE1.DI$", "TABLE2.DI$", "TRUNK.DI$",
        "VASE1.DI$", "VASE2.DI$", "VASE4.DI$", "WALLTRE1.DI$", "WALLTRE2.DI$"
    };
    const char* chars[] = {
        "ALCHEM.DI$", "DUKE1.DI$", "DUKE2.DI$", "DUKE3.DI$",
        "JESTER1.DI$", "JESTER2.DI$", "JESTER3.DI$", "JESTER4.DI$",
        "KING1.DI$", "LADY1.DI$", "MANINST.DI$", "METRAVEL.DI$",
        "QUEEN.DI$", "SECNLDY1.DI$", "SECNLDY2.DI$", "SERVANT1.DI$",
        "SERVANT2.DI$", "SORCERES.DI$", "SUITARM1.DI$", "SUITARM2.DI$",
        "PARROT.DI$", "ASIANTRA.DI$"
    };

    int special_used = 0;
    for (int y = 0; y < kGridSize; ++y) {
        for (int x = 0; x < kGridSize; ++x) {
            auto& r = cell(x, y);
            if (!r.exists) continue;

            // Assign room wall style (include 1 ManyDoors and 1 Grating chamber per floor!)
            if (!r.is_entrance && !r.is_tower && special_used == 0 && (xorshift32(rng_state) % 6 == 0)) {
                r.style = MindMazeRoomStyle::ManyDoors;
                ++special_used;
            } else if (!r.is_entrance && !r.is_tower && special_used == 1 && (xorshift32(rng_state) % 6 == 0)) {
                r.style = MindMazeRoomStyle::Grating;
                ++special_used;
            } else {
                r.style = ((x + y + level_1based) % 2 == 0) ? MindMazeRoomStyle::DungeonStone : MindMazeRoomStyle::PlainStone;
            }

            if (r.style == MindMazeRoomStyle::ManyDoors || r.style == MindMazeRoomStyle::Grating) {
                continue; // Standalone painted full-room chambers
            }

            r.ceiling_sprite = r.is_tower ? "" : ceilings[xorshift32(rng_state) % 4];
            r.floor_sprite   = floors[xorshift32(rng_state) % 5];

            bool north_busy = (r.door_n || r.is_tower);
            bool east_busy  = r.door_e;
            bool west_busy  = r.door_w;
            bool left_wall_pic_used = false;
            bool right_wall_pic_used = false;

            auto fits_room = [&](const std::string& sname) -> bool {
                const MindMazeSpriteDef* sd = find_sprite_def(sname);
                if (!sd) return false;
                if ((sd->flags[2] & 0x0100) && east_busy) return false;
                if ((sd->flags[2] & 0x0001) && west_busy) return false;
                if ((sd->flags[4] & 0x0001) && north_busy) return false;
                return true;
            };

            // Pick a castle inhabitant character (80% of normal rooms, 100% on entrance so players immediately meet a guide!)
            if (r.is_entrance || (xorshift32(rng_state) % 5 != 0)) {
                std::vector<std::string> ok_chars;
                for (const char* cname : chars) {
                    if (r.is_entrance && std::strcmp(cname, "SORCERES.DI$") == 0 && fits_room(cname)) {
                        ok_chars = {cname};
                        break;
                    }
                    if (fits_room(cname)) ok_chars.push_back(cname);
                }
                if (!ok_chars.empty()) {
                    r.character_sprite = ok_chars[xorshift32(rng_state) % ok_chars.size()];
                    r.character_idx = character_index_for_sprite(r.character_sprite);
                    if (r.character_idx >= 0 && !characters_[r.character_idx].dialogues.empty()) {
                        r.dialogue_idx = static_cast<int>(xorshift32(rng_state) % characters_[r.character_idx].dialogues.size());
                    }
                    if (const MindMazeSpriteDef* csd = find_sprite_def(r.character_sprite)) {
                        if (csd->flags[2] & 0x0100) east_busy = true;
                        if (csd->flags[2] & 0x0001) west_busy = true;
                        if (csd->flags[4] & 0x0001) north_busy = true;
                        if (csd->flags[3] & 0x0100) left_wall_pic_used = true;
                        if (csd->flags[3] & 0x0001) right_wall_pic_used = true;
                    }
                }
            }

            // Place category wall paintings (`PIC1-1..9` left wall, `PIC2-1..9` right wall) if clear
            if (!left_wall_pic_used && !r.is_tower && (xorshift32(rng_state) % 2 == 0)) {
                int pnum = 1 + static_cast<int>(xorshift32(rng_state) % 9);
                r.painting_left = "PIC1-" + std::to_string(pnum) + ".DI$";
                if (const MindMazeSpriteDef* psd = find_sprite_def(r.painting_left)) {
                    r.painting_left_cat = role_id_to_cat_idx(psd->role_id);
                }
                left_wall_pic_used = true;
            }
            if (!right_wall_pic_used && !r.is_tower && (xorshift32(rng_state) % 2 == 0)) {
                int pnum = 1 + static_cast<int>(xorshift32(rng_state) % 9);
                r.painting_right = "PIC2-" + std::to_string(pnum) + ".DI$";
                if (const MindMazeSpriteDef* psd = find_sprite_def(r.painting_right)) {
                    r.painting_right_cat = role_id_to_cat_idx(psd->role_id);
                }
                right_wall_pic_used = true;
            }

            // Place 1-2 compatible medieval furnishings
            int prop_cnt = 0;
            for (int tries = 0; tries < 10 && prop_cnt < 2; ++tries) {
                const char* pname = props[xorshift32(rng_state) % (sizeof(props) / sizeof(props[0]))];
                if (prop_cnt == 1 && r.prop_sprites[0] == pname) continue;
                const MindMazeSpriteDef* psd = find_sprite_def(pname);
                if (!psd || !fits_room(pname)) continue;
                if ((psd->flags[3] & 0x0100) && left_wall_pic_used) continue;
                if ((psd->flags[3] & 0x0001) && right_wall_pic_used) continue;
                r.prop_sprites[prop_cnt++] = pname;
                if (psd->flags[2] & 0x0100) east_busy = true;
                if (psd->flags[2] & 0x0001) west_busy = true;
                if (psd->flags[3] & 0x0100) left_wall_pic_used = true;
                if (psd->flags[3] & 0x0001) right_wall_pic_used = true;
            }
        }
    }
}

bool MindMazeEngine::compose_room_image(
    const MindMazeRoom& room, ImageBGRA& out,
    std::vector<MindMazeRoomHotspot>& out_hotspots, bool restore_2x) const {

    out_hotspots.clear();
    if (!open_) return false;

    const char* bg_stream = "DUNRM.DI$";
    switch (room.style) {
        case MindMazeRoomStyle::DungeonStone: bg_stream = "DUNRM.DI$"; break;
        case MindMazeRoomStyle::PlainStone:   bg_stream = "PLNWALLS.DI$"; break;
        case MindMazeRoomStyle::ManyDoors:    bg_stream = "RMOFDOOR.DI$"; break;
        case MindMazeRoomStyle::Grating:      bg_stream = "GRATING.DI$"; break;
    }

    ImageBGRA canvas;
    if (!load_bag_image(bg_stream, canvas, false, false) || !canvas.valid()) return false;

    auto add_def_sprite = [&](const std::string& sname) {
        if (sname.empty()) return;
        const MindMazeSpriteDef* sd = find_sprite_def(sname);
        if (!sd) return;
        blit_masked_sprite(canvas, sname, sd->x, sd->y);
    };

    auto register_door_hotspot = [&](const std::string& sname, MindMazeHotspotKind kind, const char* lbl,
                                     int fx1, int fy1, int fx2, int fy2) {
        const MindMazeSpriteDef* sd = find_sprite_def(sname);
        MindMazeRoomHotspot hs;
        hs.kind = kind;
        hs.label = lbl;
        if (sd && sd->hit_x2 > sd->hit_x1 && sd->hit_y2 > sd->hit_y1) {
            hs.x1 = sd->x + sd->hit_x1;
            hs.y1 = sd->y + sd->hit_y1;
            hs.x2 = sd->x + sd->hit_x2;
            hs.y2 = sd->y + sd->hit_y2;
        } else {
            hs.x1 = fx1; hs.y1 = fy1; hs.x2 = fx2; hs.y2 = fy2;
        }
        out_hotspots.push_back(std::move(hs));
    };

    if (room.style == MindMazeRoomStyle::DungeonStone || room.style == MindMazeRoomStyle::PlainStone) {
        // 1. Ceiling & Floor layers
        add_def_sprite(room.ceiling_sprite);
        add_def_sprite(room.floor_sprite);

        // 2. Doors (North / Tower, West, East, South) at 1:1 MM95.EXE coordinates!
        if (room.is_tower) {
            add_def_sprite("DOORTOW.DI$");
            register_door_hotspot("DOORTOW.DI$", MindMazeHotspotKind::DoorTower, "Tower Stairs (Ascend!)", 257, 17, 392, 206);
        } else if (room.door_n) {
            add_def_sprite("NDOOR.DI$");
            register_door_hotspot("NDOOR.DI$", MindMazeHotspotKind::DoorNorth, "North Door", 291, 88, 365, 203);
        }
        if (room.door_w) {
            add_def_sprite("DOORLT.DI$");
            register_door_hotspot("DOORLT.DI$", MindMazeHotspotKind::DoorWest, "West Door", 33, 87, 105, 249);
        }
        if (room.door_e) {
            add_def_sprite("DOORRT.DI$");
            register_door_hotspot("DOORRT.DI$", MindMazeHotspotKind::DoorEast, "East Door", 525, 86, 597, 248);
        }
        if (room.door_s) {
            add_def_sprite("SDOOR.DI$");
            register_door_hotspot("SDOOR.DI$", MindMazeHotspotKind::DoorSouth, "South Door (Back)", 280, 248, 356, 298);
        }

        // 3. Category Wall Paintings
        if (!room.painting_left.empty()) {
            add_def_sprite(room.painting_left);
            if (const MindMazeSpriteDef* sd = find_sprite_def(room.painting_left)) {
                out_hotspots.push_back({
                    MindMazeHotspotKind::Painting,
                    sd->x + sd->hit_x1, sd->y + sd->hit_y1, sd->x + sd->hit_x2, sd->y + sd->hit_y2,
                    std::string("Painting: ") + category_name(room.painting_left_cat),
                    room.painting_left_cat
                });
            }
        }
        if (!room.painting_right.empty()) {
            add_def_sprite(room.painting_right);
            if (const MindMazeSpriteDef* sd = find_sprite_def(room.painting_right)) {
                out_hotspots.push_back({
                    MindMazeHotspotKind::Painting,
                    sd->x + sd->hit_x1, sd->y + sd->hit_y1, sd->x + sd->hit_x2, sd->y + sd->hit_y2,
                    std::string("Painting: ") + category_name(room.painting_right_cat),
                    room.painting_right_cat
                });
            }
        }

        // 4. Medieval Furnishings
        for (const auto& prop : room.prop_sprites) {
            add_def_sprite(prop);
        }

        // 5. Castle Inhabitant Character
        if (!room.character_sprite.empty()) {
            add_def_sprite(room.character_sprite);
            if (const MindMazeSpriteDef* sd = find_sprite_def(room.character_sprite)) {
                int x1 = sd->x + sd->hit_x1, y1 = sd->y + sd->hit_y1;
                int x2 = sd->x + sd->hit_x2, y2 = sd->y + sd->hit_y2;
                if (x2 <= x1 || y2 <= y1) {
                    x1 = sd->x + 12; y1 = sd->y + 12; x2 = sd->x + 120; y2 = sd->y + 180;
                }
                std::string cname = (room.character_idx >= 0 && room.character_idx < static_cast<int>(characters_.size()))
                    ? characters_[room.character_idx].name : "Castle Inhabitant";
                out_hotspots.push_back({
                    MindMazeHotspotKind::Character,
                    x1, y1, x2, y2, "Talk to " + cname, room.character_idx
                });
            }
        }
    } else {
        // Special full-room chambers (RMOFDOOR.DI$ / GRATING.DI$): register active doors cleanly!
        if (room.door_n) register_door_hotspot("NDOOR.DI$",  MindMazeHotspotKind::DoorNorth, "North Passage", 270, 72, 368, 210);
        if (room.door_w) register_door_hotspot("DOORLT.DI$", MindMazeHotspotKind::DoorWest,  "West Passage",  26, 78, 118, 250);
        if (room.door_e) register_door_hotspot("DOORRT.DI$", MindMazeHotspotKind::DoorEast,  "East Passage",  518, 78, 610, 250);
        if (room.door_s) {
            add_def_sprite("SDOOR.DI$");
            register_door_hotspot("SDOOR.DI$", MindMazeHotspotKind::DoorSouth, "South Passage (Back)", 280, 248, 356, 298);
        }
    }

    if (restore_2x) {
        out = MediaDecoders::upscale_restore(canvas, canvas.width * 2, canvas.height * 2, 0.28f);
    } else {
        out = std::move(canvas);
    }
    return out.valid();
}

bool MindMazeEngine::load_sfx_wav(const std::string& wav_name, std::vector<uint8_t>& out_wav) const {
    if (!open_ || wav_name.empty()) return false;
    return bag_m12_.read_stream(wav_name, out_wav);
}

bool MindMazeEngine::load_midi_track(const std::string& mid_name, std::vector<uint8_t>& out_mid) const {
    if (!fs_ || mid_name.empty()) return false;
    return fs_->read_file("ENCYC95/MM/MIDI/" + mid_name, out_mid);
}

const char* MindMazeEngine::category_name(int cat_idx) {
    static const char* kNames[kCategoryCount] = {
        "Physical Science & Technology",
        "Life Science",
        "Geography",
        "History",
        "Social Science",
        "Religion & Philosophy",
        "Art, Language & Literature",
        "Performing Arts",
        "Sports, Games, Hobbies & Pets"
    };
    if (cat_idx < 0 || cat_idx >= kCategoryCount) return "All Areas";
    return kNames[cat_idx];
}

const char* MindMazeEngine::difficulty_name(int diff_idx) {
    static const char* kDiffs[kDifficultyCount] = {
        "Level 1 · Apprentice",
        "Level 2 · Explorer",
        "Level 3 · Scholar",
        "Level 4 · Master"
    };
    return kDiffs[std::clamp(diff_idx, 0, kDifficultyCount - 1)];
}

MindMazeAward MindMazeEngine::award_for_score(int score) {
    if (score >= 20000) return {4, 20000, "Master Scholar Of MindMaze", "TROPHY.DI$"};
    if (score >= 15000) return {3, 15000, "Scholar", "RING.DI$"};
    if (score >= 10000) return {2, 10000, "Honor Student", "MEDAL.DI$"};
    if (score >= 5000)  return {1, 5000,  "Student", "RIBBON.DI$"};
    return {0, 0, "Pupil", ""};
}

} // namespace encarta
