#include "timeline/timeline_engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace encarta {

namespace {

uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t rd_i32(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32(p));
}

uint16_t rd_cword(const uint8_t* p, size_t len, size_t& pos) {
    if (pos >= len) return 0;
    uint8_t b = p[pos];
    if (b & 1) {
        if (pos + 2 > len) { pos = len; return 0; }
        uint16_t v = rd_u16(p + pos) >> 1;
        pos += 2;
        return v;
    }
    ++pos;
    return static_cast<uint16_t>(b >> 1);
}

uint32_t rd_mv2_cdword(const uint8_t* p, size_t len, size_t& pos) {
    if (pos + 2 > len) { pos = len; return 0; }
    uint16_t lo = rd_u16(p + pos);
    if (lo & 1) {
        if (pos + 4 > len) { pos = len; return 0; }
        uint32_t v = rd_u32(p + pos) >> 1;
        pos += 4;
        return v;
    }
    pos += 2;
    return static_cast<uint32_t>(lo >> 1);
}

std::string trim_str(const uint8_t* p, size_t len) {
    size_t n = 0;
    while (n < len && p[n] != 0) ++n;
    std::string s(reinterpret_cast<const char*>(p), n);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t st = 0;
    while (st < s.size() && (s[st] == ' ' || s[st] == '\t')) ++st;
    if (st > 0) s.erase(0, st);
    return s;
}

std::string normalize_key(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc)) {
            out.push_back(static_cast<char>(std::tolower(uc)));
        }
    }
    return out;
}

std::wstring cp1252_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), w.data(), needed);
    return w;
}

std::string wide_to_ascii_trim(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t ch : w) {
        if (ch >= 32 && ch < 127) s.push_back(static_cast<char>(ch));
        else if (ch == 0x2018 || ch == 0x2019) s.push_back('\'');
        else if (ch == 0x201C || ch == 0x201D) s.push_back('"');
        else if (ch == 0x2013 || ch == 0x2014) s.push_back('-');
        else if (ch == 0x00A0) s.push_back(' ');
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '.' || s.back() == ',')) s.pop_back();
    size_t st = 0;
    while (st < s.size() && s[st] == ' ') ++st;
    if (st > 0) s.erase(0, st);
    return s;
}

} // namespace

bool TimelineEngine::open(const IsoFilesystem& fs) {
    close();
    if (!timeline_m12_.open(fs, "ENCYC95/TIMELINE.M12")) {
        return false;
    }
    if (!load_periods() || !load_catalog_and_context() || !load_hotspots()) {
        close();
        return false;
    }
    load_events();
    open_ = true;
    return true;
}

void TimelineEngine::close() {
    timeline_m12_.close();
    periods_.clear();
    hotspots_.clear();
    events_.clear();
    catalog_tpos_.clear();
    tpos_to_tnum_.clear();
    ctx_to_topic_.clear();
    open_ = false;
}

bool TimelineEngine::load_periods() {
    std::vector<uint8_t> buf;
    if (!timeline_m12_.read_stream("TP.DB", buf) || buf.size() < 6) return false;

    uint16_t count = rd_u16(buf.data());
    periods_.clear();
    periods_.reserve(count);

    size_t pos = 6;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 8 > buf.size()) break;
        TimelinePeriod tp;
        tp.x_px = rd_u16(buf.data() + pos);
        tp.year = rd_i32(buf.data() + pos + 2);
        uint16_t slen = rd_u16(buf.data() + pos + 6);
        pos += 8;
        if (pos + slen > buf.size()) break;
        tp.label = trim_str(buf.data() + pos, slen);
        pos += slen;
        periods_.push_back(std::move(tp));
    }
    return !periods_.empty();
}

bool TimelineEngine::load_hotspots() {
    std::vector<uint8_t> buf;
    if (!timeline_m12_.read_stream("TIMESHED.PLY", buf)) return false;

    Ply2File ply;
    if (!parse_ply2(buf.data(), buf.size(), ply)) return false;

    hotspots_.clear();
    hotspots_.reserve(ply.objects.size());
    for (auto& obj : ply.objects) {
        TimelineHotspot hs;
        hs.title = obj.label;
        if (!obj.data.empty()) {
            std::string up = obj.data;
            for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (up.rfind("TMAP", 0) == 0) {
                auto dot = up.find('.');
                std::string stem = (dot != std::string::npos) ? up.substr(0, dot) : up;
                std::string cand = stem + ".RLE";
                if (timeline_m12_.has_stream(cand)) {
                    hs.tmap_stream = std::move(cand);
                    hs.is_map_icon = true;
                }
            } else {
                hs.timeline_ctx_id = static_cast<uint32_t>(std::strtoul(obj.data.c_str(), nullptr, 16));
                // Fix Encarta 95 TIMESHED.PLY typo ("023d000" missing trailing '0' for Chou Dynasty)
                if (obj.data.size() == 7 && hs.timeline_ctx_id != 0 &&
                    ctx_to_topic_.find(hs.timeline_ctx_id) == ctx_to_topic_.end()) {
                    uint32_t shifted = hs.timeline_ctx_id << 4;
                    if (ctx_to_topic_.find(shifted) != ctx_to_topic_.end()) {
                        hs.timeline_ctx_id = shifted;
                    }
                }
            }
        }
        hs.center_x = 0.5f * (static_cast<float>(obj.x1) + static_cast<float>(obj.x2));
        hs.center_y = 0.5f * (static_cast<float>(obj.y1) + static_cast<float>(obj.y2));
        hs.geom = std::move(obj);
        hotspots_.push_back(std::move(hs));
    }

    // Cross-link TMAP medallions and essay hotspots sharing the same historical topic title!
    std::unordered_map<std::string, uint32_t> title_to_ctx;
    std::unordered_map<std::string, std::string> title_to_tmap;
    for (const auto& hs : hotspots_) {
        std::string nk = normalize_key(hs.title);
        if (nk.empty()) continue;
        if (hs.timeline_ctx_id != 0 && title_to_ctx.find(nk) == title_to_ctx.end()) {
            title_to_ctx[nk] = hs.timeline_ctx_id;
        }
        if (!hs.tmap_stream.empty() && title_to_tmap.find(nk) == title_to_tmap.end()) {
            title_to_tmap[nk] = hs.tmap_stream;
        }
    }
    for (auto& hs : hotspots_) {
        std::string nk = normalize_key(hs.title);
        if (hs.timeline_ctx_id == 0) {
            auto it = title_to_ctx.find(nk);
            if (it != title_to_ctx.end()) hs.timeline_ctx_id = it->second;
        }
        if (hs.tmap_stream.empty()) {
            auto it = title_to_tmap.find(nk);
            if (it != title_to_tmap.end()) hs.tmap_stream = it->second;
        }
    }

    // Sort left-to-right for tidy iteration (hit_test_hotspot checks smallest area among hits)
    std::stable_sort(hotspots_.begin(), hotspots_.end(),
        [](const TimelineHotspot& a, const TimelineHotspot& b) {
            return a.center_x < b.center_x;
        });
    return !hotspots_.empty();
}

bool TimelineEngine::load_events() {
    std::vector<uint8_t> buf;
    if (!timeline_m12_.read_stream("EVNTCRON.DB", buf) || buf.size() < 6) return false;

    // Build normalized lookup table of hotspots for exact + fuzzy linking
    std::unordered_map<std::string, int> norm_to_hs;
    norm_to_hs.reserve(hotspots_.size() * 2);
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < static_cast<int>(hotspots_.size()); ++i) {
            if ((pass == 0) == hotspots_[i].is_map_icon) continue;
            std::string nk = normalize_key(hotspots_[i].title);
            if (!nk.empty() && norm_to_hs.find(nk) == norm_to_hs.end()) {
                norm_to_hs[nk] = i;
            }
        }
    }

    uint16_t count = rd_u16(buf.data());
    events_.clear();
    events_.reserve(count);

    size_t pos = 6;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 8 > buf.size()) break;
        TimelineEvent ev;
        ev.year = rd_i32(buf.data() + pos);
        uint16_t flag = rd_u16(buf.data() + pos + 4);
        uint16_t slen = rd_u16(buf.data() + pos + 6);
        pos += 8;
        if (pos + slen > buf.size()) break;
        ev.is_era_divider = (flag == 0);
        ev.title = trim_str(buf.data() + pos, slen);
        pos += slen;
        ev.x_px = year_to_x(ev.year);

        if (!ev.is_era_divider && !ev.title.empty()) {
            std::string nk = normalize_key(ev.title);
            auto it = norm_to_hs.find(nk);
            if (it != norm_to_hs.end()) {
                ev.hotspot_idx = it->second;
            } else {
                // Fuzzy fallback: best substring / prefix / shared-word match near the target year
                int best_idx = -1;
                int best_score = 0;
                for (int hi = 0; hi < static_cast<int>(hotspots_.size()); ++hi) {
                    std::string hnk = normalize_key(hotspots_[hi].title);
                    if (hnk.empty()) continue;
                    int score = 0;
                    if (hnk.find(nk) != std::string::npos || nk.find(hnk) != std::string::npos) {
                        score = 100;
                    } else {
                        // Count matching leading chars + common 4-grams
                        size_t pref = 0;
                        while (pref < nk.size() && pref < hnk.size() && nk[pref] == hnk[pref]) ++pref;
                        score = static_cast<int>(pref * 5);
                        for (size_t k = 0; k + 4 <= nk.size(); k += 2) {
                            if (hnk.find(nk.substr(k, 4)) != std::string::npos) score += 8;
                        }
                    }
                    // Strong proximity bonus if hotspot sits near the event's year X
                    float dx = std::fabs(hotspots_[hi].center_x - ev.x_px);
                    if (dx < 600.0f) score += 20;
                    if (score > best_score && score >= 45) {
                        best_score = score;
                        best_idx = hi;
                    }
                }
                ev.hotspot_idx = best_idx;
            }

            if (ev.hotspot_idx >= 0) {
                ev.x_px = hotspots_[ev.hotspot_idx].center_x;
                ev.timeline_ctx_id = hotspots_[ev.hotspot_idx].timeline_ctx_id;
            }
        }
        events_.push_back(std::move(ev));
    }
    return !events_.empty();
}

bool TimelineEngine::load_catalog_and_context() {
    std::vector<uint8_t> cat;
    if (!timeline_m12_.read_stream("|CATALOG", cat) || cat.size() < 40) return false;

    uint32_t cnt = rd_u32(cat.data() + 6);
    if (40 + static_cast<size_t>(cnt) * 4 > cat.size()) {
        cnt = static_cast<uint32_t>((cat.size() - 40) / 4);
    }
    catalog_tpos_.resize(cnt);
    tpos_to_tnum_.clear();
    tpos_to_tnum_.reserve(cnt * 2);
    for (uint32_t i = 0; i < cnt; ++i) {
        uint32_t tpos = rd_u32(cat.data() + 40 + static_cast<size_t>(i) * 4);
        catalog_tpos_[i] = tpos;
        tpos_to_tnum_[tpos] = i;
    }

    std::vector<uint8_t> ctx;
    if (!timeline_m12_.read_stream("|CONTEXT", ctx)) return false;

    ctx_to_topic_.clear();
    ctx_to_topic_.reserve(300);
    M12Archive::walk_btree_leaves(ctx.data(), ctx.size(),
        [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
            for (uint16_t i = 0; i < n_ent && static_cast<size_t>(i + 1) * 8 <= payload_len; ++i) {
                uint32_t cid  = rd_u32(payload + static_cast<size_t>(i) * 8);
                uint32_t tpos = rd_u32(payload + static_cast<size_t>(i) * 8 + 4);
                auto it = tpos_to_tnum_.find(tpos);
                if (it != tpos_to_tnum_.end()) {
                    ctx_to_topic_[cid] = it->second;
                }
            }
            return true;
        });

    return !ctx_to_topic_.empty();
}

bool TimelineEngine::load_strip(int strip_idx, ImageBGRA& out) const {
    if (!open_ || strip_idx < 0 || strip_idx >= kStripCount) return false;
    char name[32];
    std::snprintf(name, sizeof(name), "TC%03d.RLE", strip_idx + 1);
    std::vector<uint8_t> raw;
    if (!timeline_m12_.read_stream(name, raw)) return false;
    return MediaDecoders::decode_dib(raw, out);
}

bool TimelineEngine::load_historical_map(const std::string& tmap_stream, ImageBGRA& out, bool restore_2x) const {
    if (!open_ || tmap_stream.empty()) return false;
    std::vector<uint8_t> raw;
    if (!timeline_m12_.read_stream(tmap_stream, raw)) return false;
    ImageBGRA native_img;
    if (!MediaDecoders::decode_dib(raw, native_img) || !native_img.valid()) return false;
    if (restore_2x) {
        out = MediaDecoders::upscale_restore(native_img, native_img.width * 2, native_img.height * 2, 0.28f);
    } else {
        out = std::move(native_img);
    }
    return out.valid();
}

bool TimelineEngine::read_topic_block(uint32_t blk_idx, std::vector<uint8_t>& out_dec, uint32_t& out_first_va) const {
    const M12StreamInfo* info = timeline_m12_.find_stream("|TOPIC");
    if (!info) return false;

    uint32_t byte_off = blk_idx * 4096;
    if (byte_off + 12 >= info->used_size) return false;
    uint32_t read_len = std::min<uint32_t>(4096, info->used_size - byte_off);
    std::vector<uint8_t> raw(read_len);
    if (!timeline_m12_.read_stream_range(*info, byte_off, read_len, raw.data())) return false;

    out_first_va = rd_u32(raw.data() + 4);
    M12Archive::lz77_decompress(raw.data() + 12, read_len - 12, out_dec);
    return !out_dec.empty();
}

bool TimelineEngine::load_essay(uint32_t timeline_ctx_id, TimelineEssay& out) const {
    out = {};
    out.timeline_ctx_id = timeline_ctx_id;

    auto cit = ctx_to_topic_.find(timeline_ctx_id);
    if (cit == ctx_to_topic_.end()) return false;
    uint32_t topic_num = cit->second;
    if (topic_num >= catalog_tpos_.size()) return false;
    uint32_t tpos = catalog_tpos_[topic_num];

    uint32_t cur_blk = tpos >> 15;
    std::vector<uint8_t> dec;
    uint32_t first_va = 0;
    if (!read_topic_block(cur_blk, dec, first_va)) return false;

    uint32_t base_va = cur_blk << 14;
    if (first_va < base_va + 12) return false;
    size_t off = (first_va - base_va) - 12;

    bool found_header = false;
    uint32_t next_va = 0xFFFFFFFFu;

    for (int guard = 0; guard < 128 && !found_header; ++guard) {
        if (off + 21 > dec.size()) break;
        uint32_t bsz   = rd_u32(dec.data() + off);
        uint32_t nb    = rd_u32(dec.data() + off + 12);
        uint32_t dlen1 = rd_u32(dec.data() + off + 16);
        uint8_t rtype  = dec[off + 20];
        if (bsz == 0) break;

        if (rtype == 0x02 && off + 21 + 28 <= dec.size()) {
            uint32_t tnum = rd_u32(dec.data() + off + 21 + 12);
            if (tnum == topic_num) {
                found_header = true;
                next_va = nb;

                // Parse header part2: "\0Title (dates)^R035995^R035996()"
                if (dlen1 < bsz && off + bsz <= dec.size()) {
                    const uint8_t* p2 = dec.data() + off + dlen1;
                    size_t p2_len = bsz - dlen1;
                    size_t s0 = 0;
                    while (s0 < p2_len && p2[s0] == 0) ++s0;
                    size_t s1 = s0;
                    while (s1 < p2_len && p2[s1] != 0) ++s1;
                    std::string hdr(reinterpret_cast<const char*>(p2 + s0), s1 - s0);
                    // Strip trailing "()"
                    if (hdr.size() >= 2 && hdr.compare(hdr.size() - 2, 2, "()") == 0) {
                        hdr.resize(hdr.size() - 2);
                    }
                    // Split title and attached ^Rxxxxxx media references
                    size_t caret = hdr.find('^');
                    if (caret == std::string::npos) {
                        out.title = hdr;
                    } else {
                        out.title = hdr.substr(0, caret);
                        size_t cur = caret + 1;
                        while (cur < hdr.size()) {
                            size_t nxt_c = hdr.find('^', cur);
                            std::string tok = (nxt_c == std::string::npos) ? hdr.substr(cur) : hdr.substr(cur, nxt_c - cur);
                            if (tok.size() >= 7 && (tok[0] == 'R' || tok[0] == 'r')) {
                                std::string rid = tok.substr(0, 7);
                                rid[0] = 'R';
                                out.media_rids.push_back(rid);
                            }
                            if (nxt_c == std::string::npos) break;
                            cur = nxt_c + 1;
                        }
                    }
                }
                break;
            }
        }

        if (nb == 0xFFFFFFFFu) break;
        uint32_t nblk = nb >> 14;
        if (nblk != cur_blk) {
            if (nblk > cur_blk + 1) break;
            cur_blk = nblk;
            base_va = cur_blk << 14;
            if (!read_topic_block(cur_blk, dec, first_va)) break;
        }
        if (nb < base_va + 12) break;
        off = (nb - base_va) - 12;
    }

    if (!found_header) return false;

    // Multi-block TopicLink reader (identical to EncartaDatabase::load_article)
    auto read_full_link = [&](uint32_t va, std::vector<uint8_t>& link_buf) -> bool {
        uint32_t blk = va >> 14;
        uint32_t bva = blk << 14;
        if (va < bva + 12) return false;
        size_t loff = (va - bva) - 12;

        std::vector<uint8_t> blk_dec;
        uint32_t fva = 0;
        if (!read_topic_block(blk, blk_dec, fva)) return false;
        if (loff >= blk_dec.size()) return false;

        link_buf.assign(blk_dec.begin() + loff, blk_dec.end());
        uint32_t next_blk = blk + 1;
        while (link_buf.size() < 21) {
            std::vector<uint8_t> nb_dec;
            uint32_t nfva = 0;
            if (!read_topic_block(next_blk++, nb_dec, nfva) || nb_dec.empty()) return false;
            link_buf.insert(link_buf.end(), nb_dec.begin(), nb_dec.end());
        }
        uint32_t bsz = rd_u32(link_buf.data());
        if (bsz < 21 || bsz > 1024 * 1024) return false;
        while (link_buf.size() < bsz) {
            std::vector<uint8_t> nb_dec;
            uint32_t nfva = 0;
            if (!read_topic_block(next_blk++, nb_dec, nfva) || nb_dec.empty()) return false;
            link_buf.insert(link_buf.end(), nb_dec.begin(), nb_dec.end());
        }
        link_buf.resize(bsz);
        return true;
    };

    std::unordered_set<uint32_t> seen_links;
    uint32_t cur_va = next_va;
    std::vector<uint8_t> link_buf;

    for (int guard = 0; guard < 200 && cur_va != 0xFFFFFFFFu; ++guard) {
        if (!read_full_link(cur_va, link_buf)) break;
        uint32_t bsz   = rd_u32(link_buf.data());
        uint32_t nb    = rd_u32(link_buf.data() + 12);
        uint32_t dlen1 = rd_u32(link_buf.data() + 16);
        uint8_t rtype  = link_buf[20];
        if (rtype == 0x02) break;

        if ((rtype == 0x20 || rtype == 0x23) && dlen1 >= 21 && dlen1 <= bsz) {
            const uint8_t* p1 = link_buf.data() + 21;
            size_t p1_len = dlen1 - 21;
            const uint8_t* p2 = link_buf.data() + dlen1;
            size_t p2_len = bsz - dlen1;

            // Parse MV2 ParaInfo header in p1
            size_t p = 0;
            (void)rd_mv2_cdword(p1, p1_len, p);
            (void)rd_cword(p1, p1_len, p);
            if (p + 8 <= p1_len) {
                p += 4;
                uint32_t pflags = rd_u32(p1 + p);
                p += 4;
                for (int bit = 1; bit <= 6; ++bit) {
                    if (pflags & (1u << bit)) (void)rd_cword(p1, p1_len, p);
                }
                if (pflags & 0x0100u) p += 3;
                if (pflags & 0x0200u) {
                    uint16_t ntabs = rd_cword(p1, p1_len, p);
                    for (uint16_t t = 0; t < ntabs && p < p1_len; ++t) {
                        uint16_t tv = rd_cword(p1, p1_len, p);
                        if (tv & 0x4000u) (void)rd_cword(p1, p1_len, p);
                    }
                }
            }

            TimelineEssayParagraph para;
            bool in_link = false;
            uint32_t cur_link_ctx = 0;
            std::wstring cur_link_text;

            auto flush_link_pill = [&]() {
                if (in_link && cur_link_ctx != 0) {
                    std::string lbl = wide_to_ascii_trim(cur_link_text);
                    if (!lbl.empty() && seen_links.insert(cur_link_ctx).second) {
                        out.article_links.push_back({lbl, cur_link_ctx});
                    }
                }
                in_link = false;
                cur_link_ctx = 0;
                cur_link_text.clear();
            };

            size_t tp = 0;
            while (tp < p2_len) {
                if (p2[tp] == 0) {
                    ++tp;
                    if (p >= p1_len) continue;
                    uint8_t cmd = p1[p++];
                    if (cmd == 0xFF) break;
                    if (cmd == 0x80) {
                        p = std::min(p + 2, p1_len);
                    } else if (cmd == 0x81) {
                        para.runs.push_back({L"\n", false, 0});
                        para.plain_text += L"\n";
                    } else if (cmd == 0x82) {
                        break;
                    } else if (cmd == 0x83) {
                        para.runs.push_back({L"  ", false, 0});
                        para.plain_text += L"  ";
                    } else if (cmd == 0x8B) {
                        para.runs.push_back({L" ", in_link, cur_link_ctx});
                        para.plain_text += L" ";
                        if (in_link) cur_link_text += L" ";
                    } else if (cmd == 0x8C) {
                        para.runs.push_back({L"-", in_link, cur_link_ctx});
                        para.plain_text += L"-";
                        if (in_link) cur_link_text += L"-";
                    } else if (cmd == 0x22) {
                        p = std::min(p + 6, p1_len);
                    } else if (cmd == 0x86 || cmd == 0x87 || cmd == 0x88) {
                        if (p >= p1_len) break;
                        ++p; // btype
                        uint32_t blen = rd_mv2_cdword(p1, p1_len, p);
                        p = std::min(p + static_cast<size_t>(blen), p1_len);
                    } else if (cmd == 0x89) {
                        flush_link_pill();
                    } else if (cmd == 0xE0 || cmd == 0xE1 || cmd == 0xE2 || cmd == 0xE3 || cmd == 0xE6 || cmd == 0xE7) {
                        if (p + 4 <= p1_len) {
                            cur_link_ctx = rd_u32(p1 + p);
                            p += 4;
                            in_link = (cur_link_ctx != 0);
                            cur_link_text.clear();
                        }
                    } else if (cmd == 0xC8 || cmd == 0xCC || cmd == 0xEA || cmd == 0xEB || cmd == 0xEE || cmd == 0xEF) {
                        if (p + 2 <= p1_len) {
                            uint16_t slen = rd_u16(p1 + p);
                            p += 2;
                            size_t take = std::min<size_t>(slen, p1_len - p);
                            if (cmd == 0xC8 && take > 0) {
                                // Parse: vTimelineJump('0x01abf001') or vTimelineJump(`0x0610e001')
                                std::string macro(reinterpret_cast<const char*>(p1 + p), take);
                                auto x_pos = macro.find("0x");
                                if (x_pos == std::string::npos) x_pos = macro.find("0X");
                                if (x_pos != std::string::npos) {
                                    uint32_t cid = static_cast<uint32_t>(std::strtoul(macro.c_str() + x_pos + 2, nullptr, 16));
                                    if (cid != 0) {
                                        cur_link_ctx = cid;
                                        in_link = true;
                                        cur_link_text.clear();
                                    }
                                }
                            }
                            p += take;
                        }
                    }
                } else {
                    size_t st = tp;
                    while (tp < p2_len && p2[tp] != 0) ++tp;
                    std::wstring wseg = cp1252_to_wide(std::string(reinterpret_cast<const char*>(p2 + st), tp - st));
                    if (!wseg.empty()) {
                        if (!para.runs.empty() && para.runs.back().is_link == in_link &&
                            para.runs.back().encarta_ctx_id == cur_link_ctx) {
                            para.runs.back().text += wseg;
                        } else {
                            para.runs.push_back({wseg, in_link, cur_link_ctx});
                        }
                        para.plain_text += wseg;
                        if (in_link) cur_link_text += wseg;
                    }
                }
            }
            flush_link_pill();

            // Skip empty spacer paragraphs
            bool has_visible = false;
            for (wchar_t ch : para.plain_text) {
                if (ch > 32) { has_visible = true; break; }
            }
            if (has_visible) {
                out.paragraphs.push_back(std::move(para));
            }
        }
        cur_va = nb;
    }

    return !out.title.empty() || !out.paragraphs.empty();
}

int TimelineEngine::hit_test_hotspot(float x, float y) const {
    int best_idx = -1;
    float best_area = 1e18f;
    for (int i = 0; i < static_cast<int>(hotspots_.size()); ++i) {
        const auto& hs = hotspots_[i];
        if (hs.geom.hit_test(x, y)) {
            float area = hs.geom.area_estimate();
            if (area < best_area) {
                best_area = area;
                best_idx = i;
            }
        }
    }
    return best_idx;
}

float TimelineEngine::year_to_x(int32_t year) const {
    if (periods_.empty()) return 0.0f;
    if (year <= periods_.front().year) return static_cast<float>(periods_.front().x_px);
    if (year >= periods_.back().year)  return static_cast<float>(periods_.back().x_px);

    for (size_t i = 0; i + 1 < periods_.size(); ++i) {
        const auto& a = periods_[i];
        const auto& b = periods_[i + 1];
        if (year >= a.year && year <= b.year) {
            if (b.year == a.year) return static_cast<float>(a.x_px);
            double t = static_cast<double>(year - a.year) / static_cast<double>(b.year - a.year);
            return static_cast<float>(a.x_px + t * (b.x_px - a.x_px));
        }
    }
    return static_cast<float>(periods_.back().x_px);
}

int32_t TimelineEngine::x_to_year(float x) const {
    if (periods_.empty()) return 0;
    if (x <= static_cast<float>(periods_.front().x_px)) return periods_.front().year;
    if (x >= static_cast<float>(periods_.back().x_px))  return periods_.back().year;

    for (size_t i = 0; i + 1 < periods_.size(); ++i) {
        const auto& a = periods_[i];
        const auto& b = periods_[i + 1];
        if (x >= static_cast<float>(a.x_px) && x <= static_cast<float>(b.x_px)) {
            if (b.x_px == a.x_px) return a.year;
            double t = static_cast<double>(x - a.x_px) / static_cast<double>(b.x_px - a.x_px);
            return static_cast<int32_t>(std::llround(a.year + t * (b.year - a.year)));
        }
    }
    return periods_.back().year;
}

std::string TimelineEngine::format_year(int32_t year) {
    char buf[64];
    if (year < 0) {
        int32_t abs_y = -year;
        if (abs_y >= 1000000) {
            std::snprintf(buf, sizeof(buf), "%d,%03d,%03d BC",
                          abs_y / 1000000, (abs_y / 1000) % 1000, abs_y % 1000);
        } else if (abs_y >= 10000) {
            std::snprintf(buf, sizeof(buf), "%d,%03d BC", abs_y / 1000, abs_y % 1000);
        } else {
            std::snprintf(buf, sizeof(buf), "%d BC", abs_y);
        }
    } else if (year == 0) {
        std::snprintf(buf, sizeof(buf), "AD 1");
    } else {
        std::snprintf(buf, sizeof(buf), "AD %d", year);
    }
    return buf;
}

} // namespace encarta
