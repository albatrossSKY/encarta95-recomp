#include "core/encarta_db.h"
#include "core/kwaj.h"
#include "core/text_codec.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>

namespace encarta {

namespace {

inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
inline int32_t rd_i32(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32(p));
}

uint16_t rd_cword(const uint8_t* b, size_t len, size_t& p) {
    if (p >= len) return 0;
    uint16_t v = b[p++];
    if (v & 1) {
        if (p < len) v |= static_cast<uint16_t>(b[p++]) << 8;
    }
    return v >> 1;
}

uint32_t rd_mv2_cdword(const uint8_t* b, size_t len, size_t& p) {
    if (p + 2 > len) { p = len; return 0; }
    uint32_t v = rd_u16(b + p);
    p += 2;
    if (v & 1) {
        if (p + 2 <= len) {
            v |= static_cast<uint32_t>(rd_u16(b + p)) << 16;
            p += 2;
        }
        return v >> 1;
    }
    // MV2 sets bit 15 (0x8000) as extended flag on 2-byte TopicSize / 0x86 embedded lengths
    return (v & 0x7FFFu) >> 1;
}

std::string to_upper_ascii(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) r.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return r;
}

MediaKind media_kind_from_code(const std::string& code, char hint = 0) {
    std::string u = to_upper_ascii(code);
    if (u == "ANI" || u == "MEV" || u == "MMM") return MediaKind::Animation;
    if (u == "ANS" || u == "VID" || u == "MOV" || u == "AVI") return MediaKind::Video;
    if (u.rfind("AU", 0) == 0 || u == "ANT" || u == "LNG") return MediaKind::Audio;
    if (u == "MUS" || u == "MID") return MediaKind::Midi;
    if (u == "CVB" || u == "CVW" || u == "SFA" || u == "INT" || u == "IAC") return MediaKind::InterActivity;
    if (u == "TIM" || u == "TML") return MediaKind::Chart;
    if (u == "CHA" || u == "CHU" || u == "TAB" || u == "TAS" || u == "TAU" || u == "CHT") return MediaKind::Chart;
    if (u == "PHO" || u == "PHL" || u == "PID" || u == "PIL" || u == "PIM" || u == "PIN" ||
        u == "PIO" || u == "PIX" || u == "PPR" || u == "PPU" || u == "PAN" || u == "ILL" ||
        u == "IMG" || u == "FLG" || u == "PIC" || u == "MAP" || u == "MHI" || u == "MPO" ||
        u == "MPU" || u == "MRA" || u == "SCB" || u == "SCO" || u == "FAK" || u == "FAX" ||
        u == "FBC" || u == "SIA" || u == "SID" || u == "SIL" || u == "SIM" || u == "SIO" ||
        u == "SIP" || u == "OTH") return MediaKind::Image;

    switch (std::toupper(static_cast<unsigned char>(hint))) {
        case 'I': return MediaKind::Image;
        case 'A': return MediaKind::Audio;
        case 'M': return MediaKind::Video;
        case 'C': return MediaKind::Chart;
        case 'T': return MediaKind::Chart;
        case 'X': return MediaKind::InterActivity;
        default: return MediaKind::Image;
    }
}

std::string read_cstr(const std::vector<uint8_t>& buf, uint32_t off) {
    if (off >= buf.size()) return {};
    size_t end = off;
    while (end < buf.size() && buf[end] != 0) ++end;
    return std::string(reinterpret_cast<const char*>(buf.data() + off), end - off);
}

} // namespace

EncartaDatabase::~EncartaDatabase() {
    close();
}

std::wstring EncartaDatabase::cp1252_to_wide(const std::string& s) {
    return encarta::cp1252_to_wide(s);
}

std::string EncartaDatabase::to_lower_ascii(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (unsigned char c : s) {
        r.push_back(static_cast<char>(std::tolower(c)));
    }
    return r;
}

void EncartaDatabase::close() {
#ifdef _WIN32
    for (void* h : private_font_handles_) {
        if (h) RemoveFontMemResourceEx(static_cast<HANDLE>(h));
    }
#endif
    private_font_handles_.clear();
    private_fonts_.clear();
    block_cache_.clear();
    block_cache_map_.clear();
    articles_.clear();
    tpos_to_topic_.clear();
    context_to_topic_.clear();
    top_categories_.clear();
    subcats_by_cat_.clear();
    media_groups_.clear();
    rid_map_.clear();
    gallery_.clear();
    anatomy_systems_.clear();
    highlight_slides_.clear();
    fonts_.clear();
    enc95f_str_.clear();
    seealso_dat_.clear();
    encarta_m12_.close();
    media_m12_.close();
    audio_m12_.close();
    biblio_m12_.close();
    hilite_m12_.close();
    anatomy_m12_.close();
    atlas_.close();
    timeline_.close();
    mindmaze_.close();
    dictionary_.close();
    interactivities_.close();
    wtrmark_ne_.close();
    encart95_ne_.close();
    fs_.close();
    open_ = false;
}

bool EncartaDatabase::open(const std::filesystem::path& iso_or_dir) {
    close();
    last_error_.clear();

    if (!fs_.open(iso_or_dir)) {
        last_error_ = "Could not open ISO or directory: " + iso_or_dir.string();
        return false;
    }

    if (!encarta_m12_.open(fs_, "ENCYC95/ENCARTA.M12")) {
        last_error_ = "ENCYC95/ENCARTA.M12 not found or invalid MVFS header";
        return false;
    }

    media_m12_.open(fs_, "ENCYC95/MEDIA.M12");
    audio_m12_.open(fs_, "ENCYC95/AUDIO.M12");
    biblio_m12_.open(fs_, "ENCYC95/BIBLIO.M12");
    hilite_m12_.open(fs_, "ENCYC95/HILITE.M12");
    anatomy_m12_.open(fs_, "ENCYC95/ANATOMY.M12");
    atlas_.open(fs_);
    timeline_.open(fs_);
    mindmaze_.open(fs_);
    dictionary_.open(fs_);
    wtrmark_ne_.open(fs_, "ENCARTA/WTRMARK.DLL");
    encart95_ne_.open(fs_, "ENCARTA/ENCART95.EXE");

    // Load 1:1 Iterated Systems POEM Fractal Decoder (POEMWINC.DLL) & Intel Indeo 3.2 VQ codebooks (IR32.DL_)
    poem_decoder_.init(fs_);
    indeo3_tables_.init(fs_);
    interactivities_.open(fs_, audio_m12_, poem_decoder_);

    // Load private Encarta 95 TrueType reference fonts (MSREF1, MSREF2) via KWAJ
    load_private_ttf_fonts();

    if (!load_fonts()) {
        last_error_ = "Failed to parse ENCARTA.M12 |FONT";
        return false;
    }
    if (!load_catalog_and_titles()) {
        last_error_ = "Failed to parse ENCARTA.M12 |CATALOG / |TTLBTREE";
        return false;
    }
    load_context_map();
    load_categories_and_groups();
    load_encart95_dat();
    load_media_indexes();
    load_anatomy_index();
    load_highlights_index();

    open_ = true;
    return true;
}

void EncartaDatabase::load_private_ttf_fonts() {
#ifdef _WIN32
    for (const char* path : {"AAMSSTP/FONTS/MSREF1.TT_", "AAMSSTP/FONTS/MSREF2.TT_"}) {
        std::vector<uint8_t> raw, ttf;
        if (fs_.read_file(path, raw) && KwajDecompressor::decompress_if_needed(raw.data(), raw.size(), ttf)) {
            DWORD installed = 0;
            HANDLE h = AddFontMemResourceEx(ttf.data(), static_cast<DWORD>(ttf.size()), nullptr, &installed);
            if (h) private_font_handles_.push_back(h);
        }
    }
#else
    // No system registration: keep the images for the UI's own text engine
    for (const char* path : {"AAMSSTP/FONTS/MSREF1.TT_", "AAMSSTP/FONTS/MSREF2.TT_"}) {
        std::vector<uint8_t> raw, ttf;
        if (fs_.read_file(path, raw) && KwajDecompressor::decompress_if_needed(raw.data(), raw.size(), ttf)) {
            private_fonts_.push_back(std::move(ttf));
        }
    }
#endif
}

bool EncartaDatabase::load_fonts() {
    std::vector<uint8_t> fnt;
    if (!encarta_m12_.read_stream("|FONT", fnt) || fnt.size() < 12) return false;

    uint16_t n_faces = rd_u16(fnt.data() + 0);
    uint16_t n_descs = rd_u16(fnt.data() + 2);
    uint16_t face_off = rd_u16(fnt.data() + 4);
    uint16_t desc_off = rd_u16(fnt.data() + 6);
    uint16_t style_off = rd_u16(fnt.data() + 10);

    std::vector<std::wstring> faces(n_faces);
    for (uint16_t i = 0; i < n_faces; ++i) {
        size_t o = face_off + static_cast<size_t>(i) * 32;
        if (o + 32 > fnt.size()) break;
        size_t len = 0;
        while (len < 32 && fnt[o + len] != 0) ++len;
        std::string name(reinterpret_cast<const char*>(fnt.data() + o), len);
        if (name == "Helv") name = "Segoe UI";
        faces[i] = cp1252_to_wide(name);
    }

    size_t desc_size = (n_descs > 0 && style_off > desc_off) ? ((style_off - desc_off) / n_descs) : 42;
    if (desc_size < 40) desc_size = 42;

    fonts_.clear();
    fonts_.reserve(n_descs);
    for (uint16_t i = 0; i < n_descs; ++i) {
        size_t o = desc_off + static_cast<size_t>(i) * desc_size;
        if (o + 40 > fnt.size()) break;
        const uint8_t* d = fnt.data() + o;

        MvFontDesc fd;
        fd.attr = d[0];
        fd.face_index = d[1];
        fd.style_id = rd_u16(d + 12);
        if (fd.face_index < faces.size()) {
            fd.face_name = faces[fd.face_index];
        } else {
            fd.face_name = L"Segoe UI";
        }
        fd.fg_rgb = static_cast<uint32_t>(d[2]) | (static_cast<uint32_t>(d[3]) << 8) | (static_cast<uint32_t>(d[4]) << 16);
        int32_t lf_height = rd_i32(d + 14);
        fd.height_px = (lf_height < 0) ? -lf_height : (lf_height > 0 ? lf_height : 13);
        fd.weight = rd_i32(d + 30);
        if (fd.weight == 0) fd.weight = 400;
        // Encarta style 28 (lead-in headword), 31 (H1), 32 (H2), 33 (Title) are bold/display styles
        if (fd.style_id == 28 || fd.style_id == 31 || fd.style_id == 32 || fd.style_id == 33) {
            fd.weight = 700;
        }
        fd.italic = (d[34] != 0);
        fd.underline = (d[35] != 0);
        fd.is_symbol_font = (fd.face_name == L"MS Reference 1" || fd.face_name == L"MS Reference 2" || fd.face_name == L"Symbol");
        fonts_.push_back(std::move(fd));
    }
    return !fonts_.empty();
}

bool EncartaDatabase::load_catalog_and_titles() {
    std::vector<uint8_t> cat;
    if (!encarta_m12_.read_stream("|CATALOG", cat) || cat.size() < 40) return false;
    uint32_t n_entries = rd_u32(cat.data() + 6);
    if (40 + static_cast<size_t>(n_entries) * 4 > cat.size()) {
        n_entries = static_cast<uint32_t>((cat.size() - 40) / 4);
    }

    articles_.resize(n_entries);
    tpos_to_topic_.reserve(n_entries);
    for (uint32_t i = 0; i < n_entries; ++i) {
        uint32_t tpos = rd_u32(cat.data() + 40 + static_cast<size_t>(i) * 4);
        articles_[i].topic_id = i;
        articles_[i].topic_pos = tpos;
        tpos_to_topic_[tpos] = i;
    }

    std::vector<uint8_t> ttl;
    if (!encarta_m12_.read_stream("|TTLBTREE", ttl)) return false;

    M12Archive::walk_btree_leaves(ttl.data(), ttl.size(),
        [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
            size_t p = 0;
            for (uint16_t i = 0; i < n_ent && p + 5 <= payload_len; ++i) {
                uint32_t tpos = rd_u32(payload + p);
                p += 4;
                size_t start = p;
                while (p < payload_len && payload[p] != 0) ++p;
                std::string title(reinterpret_cast<const char*>(payload + start), p - start);
                if (p < payload_len) ++p;

                auto it = tpos_to_topic_.find(tpos);
                if (it != tpos_to_topic_.end()) {
                    auto& art = articles_[it->second];
                    art.title = title;
                    art.title_lower = to_lower_ascii(title);
                }
            }
            return true;
        });

    return !articles_.empty();
}

bool EncartaDatabase::load_context_map() {
    std::vector<uint8_t> ctx;
    if (!encarta_m12_.read_stream("|CONTEXT", ctx)) return false;

    context_to_topic_.reserve(48000);
    M12Archive::walk_btree_leaves(ctx.data(), ctx.size(),
        [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
            for (uint16_t i = 0; i < n_ent && static_cast<size_t>(i + 1) * 8 <= payload_len; ++i) {
                uint32_t hash = rd_u32(payload + i * 8);
                uint32_t tpos = rd_u32(payload + i * 8 + 4);
                auto it = tpos_to_topic_.find(tpos);
                if (it != tpos_to_topic_.end()) {
                    context_to_topic_[hash] = it->second;
                }
            }
            return true;
        });
    return true;
}

bool EncartaDatabase::load_categories_and_groups() {
    top_categories_.clear();
    subcats_by_cat_.assign(10, {});
    media_groups_.clear();

    std::vector<uint8_t> sys;
    if (!encarta_m12_.read_stream("|SYSTEM", sys) || sys.size() < 16) return false;

    auto load_grp_data = [&](const std::string& grp_name, CategoryGroup& g) -> bool {
        std::vector<uint8_t> raw;
        if (!encarta_m12_.read_stream(grp_name, raw) || raw.size() < 40) return false;
        uint32_t bsize = rd_u32(raw.data() + 4);
        g.max_topic = rd_u32(raw.data() + 8);
        g.min_topic = rd_u32(raw.data() + 12);
        g.item_count = rd_u32(raw.data() + 16);
        g.group_type = rd_u32(raw.data() + 24);
        if (g.group_type == 2 && bsize > 0 && 40 + bsize <= raw.size()) {
            g.bitmap.assign(raw.begin() + 40, raw.begin() + 40 + bsize);
        }
        return true;
    };

    size_t pos = 12;
    while (pos + 4 <= sys.size()) {
        uint16_t rt = rd_u16(sys.data() + pos);
        uint16_t rl = rd_u16(sys.data() + pos + 2);
        pos += 4;
        if (pos + rl > sys.size()) break;
        if (rt == 13) {
            std::string rec(reinterpret_cast<const char*>(sys.data() + pos), rl);
            while (!rec.empty() && rec.back() == '\0') rec.pop_back();
            // Format: 'CAT1.GRP "Physical Science & Technology" '
            auto q1 = rec.find('"');
            auto q2 = (q1 != std::string::npos) ? rec.find('"', q1 + 1) : std::string::npos;
            auto sp = rec.find(' ');
            if (sp != std::string::npos && q1 != std::string::npos && q2 != std::string::npos) {
                std::string gname = to_upper_ascii(rec.substr(0, sp));
                std::string title = rec.substr(q1 + 1, q2 - q1 - 1);

                if (gname.rfind("CAT", 0) == 0 && gname.size() == 8 && std::isdigit(static_cast<unsigned char>(gname[3]))) {
                    int cnum = gname[3] - '0';
                    if (cnum >= 1 && cnum <= 9) {
                        CategoryGroup g;
                        g.grp_name = gname;
                        g.title = title;
                        g.cat_num = cnum;
                        if (load_grp_data(gname, g)) {
                            top_categories_.push_back(std::move(g));
                        }
                    }
                } else if (gname.rfind("SUBCAT", 0) == 0) {
                    // SUBCAT1_2.GRP
                    auto us = gname.find('_');
                    auto dot = gname.find('.');
                    if (us != std::string::npos && dot != std::string::npos && us > 6) {
                        int cnum = std::atoi(gname.substr(6, us - 6).c_str());
                        int snum = std::atoi(gname.substr(us + 1, dot - us - 1).c_str());
                        if (cnum >= 1 && cnum <= 9) {
                            CategoryGroup g;
                            g.grp_name = gname;
                            g.title = title;
                            g.cat_num = cnum;
                            g.subcat_num = snum;
                            if (load_grp_data(gname, g)) {
                                subcats_by_cat_[cnum].push_back(std::move(g));
                            }
                        }
                    }
                } else if (gname == "IMAGE.GRP" || gname == "AUDIO.GRP" || gname == "ANIMATION.GRP" ||
                           gname == "CHART.GRP" || gname == "INTERACT.GRP") {
                    CategoryGroup g;
                    g.grp_name = gname;
                    g.title = title;
                    if (load_grp_data(gname, g)) {
                        media_groups_[gname] = std::move(g);
                    }
                }
            }
        }
        pos += rl;
    }

    std::sort(top_categories_.begin(), top_categories_.end(),
        [](const CategoryGroup& a, const CategoryGroup& b) { return a.cat_num < b.cat_num; });
    for (int c = 1; c <= 9; ++c) {
        std::sort(subcats_by_cat_[c].begin(), subcats_by_cat_[c].end(),
            [](const CategoryGroup& a, const CategoryGroup& b) { return a.subcat_num < b.subcat_num; });
    }
    return true;
}

bool EncartaDatabase::load_encart95_dat() {
    fs_.read_file("ENCARTA/ENC95F.STR", enc95f_str_);
    fs_.read_file("ENCYC95/SEEALSO.DAT", seealso_dat_);

    std::vector<uint8_t> dat;
    if (!fs_.read_file("ENCARTA/ENCART95.DAT", dat) || dat.size() < 64) return false;

    uint32_t tab3_off = rd_u32(dat.data() + 4);   // 0x0fc3b8
    uint32_t tab3_cnt = rd_u32(dat.data() + 20);  // 28189
    size_t start = static_cast<size_t>(tab3_off) + 32;
    if (start + static_cast<size_t>(tab3_cnt) * 32 > dat.size()) return false;

    for (uint32_t i = 0; i < tab3_cnt; ++i) {
        const uint8_t* r = dat.data() + start + static_cast<size_t>(i) * 32;
        uint32_t topic_id = rd_u32(r + 4);
        uint32_t sa_off   = rd_u32(r + 16);
        uint32_t cat_code = rd_u32(r + 20);
        if (topic_id < articles_.size()) {
            auto& art = articles_[topic_id];
            art.seealso_offset = sa_off;
            art.primary_cat = static_cast<uint8_t>((cat_code >> 24) & 0xFF);
            art.primary_subcat = static_cast<uint8_t>((cat_code >> 16) & 0xFF);
        }
    }
    return true;
}

bool EncartaDatabase::load_media_indexes() {
    if (!media_m12_.is_open()) return false;

    // 1. Parse MEDIA.M12 |1KWBTREE + |1KWDATA: "T000009D!R033894!Utah!063ff00d" -> media TopicPos
    std::vector<uint8_t> kw1, kw1_data;
    if (media_m12_.read_stream("|1KWBTREE", kw1) && media_m12_.read_stream("|1KWDATA", kw1_data)) {
        rid_map_.reserve(14000);
        M12Archive::walk_btree_leaves(kw1.data(), kw1.size(),
            [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
                size_t p = 0;
                for (uint16_t i = 0; i < n_ent && p < payload_len; ++i) {
                    size_t s = p;
                    while (p < payload_len && payload[p] != 0) ++p;
                    if (p + 7 > payload_len) break;
                    std::string key(reinterpret_cast<const char*>(payload + s), p - s);
                    uint32_t data_off = rd_u32(payload + p + 3);
                    p += 7;

                    uint32_t mtpos = 0;
                    if (data_off + 4 <= kw1_data.size()) {
                        mtpos = rd_u32(kw1_data.data() + data_off);
                    }

                    // Split by '!' -> [0]=stem, [1]=R-ID, [2]=article title, [3]=ctx hex
                    auto b1 = key.find('!');
                    if (b1 == std::string::npos) continue;
                    auto b2 = key.find('!', b1 + 1);
                    std::string stem = key.substr(0, b1);
                    std::string rid = (b2 != std::string::npos) ? key.substr(b1 + 1, b2 - b1 - 1) : key.substr(b1 + 1);
                    std::string art_title;
                    uint32_t art_ctx = 0;
                    if (b2 != std::string::npos) {
                        auto b3 = key.find('!', b2 + 1);
                        if (b3 != std::string::npos) {
                            art_title = key.substr(b2 + 1, b3 - b2 - 1);
                            art_ctx = static_cast<uint32_t>(std::strtoul(key.substr(b3 + 1).c_str(), nullptr, 16));
                        } else {
                            art_title = key.substr(b2 + 1);
                        }
                    }

                    RIdMapping m;
                    m.asset_stem = to_upper_ascii(stem);
                    m.media_topic_pos = mtpos;
                    m.article_title = std::move(art_title);
                    m.article_ctx_id = art_ctx;
                    rid_map_[to_upper_ascii(rid)] = std::move(m);
                }
                return true;
            });
    }

    // 2. Parse MEDIA.M12 |0KWBTREE + |0KWDATA for the full Media Gallery ("Title !R014993!PHO")
    std::vector<uint8_t> kw0, kw0_data;
    if (media_m12_.read_stream("|0KWBTREE", kw0) && media_m12_.read_stream("|0KWDATA", kw0_data)) {
        gallery_.reserve(12000);
        std::unordered_map<std::string, bool> seen_stem;
        seen_stem.reserve(12000);
        M12Archive::walk_btree_leaves(kw0.data(), kw0.size(),
            [&](const uint8_t* payload, size_t payload_len, uint16_t n_ent) {
                size_t p = 0;
                for (uint16_t i = 0; i < n_ent && p < payload_len; ++i) {
                    size_t s = p;
                    while (p < payload_len && payload[p] != 0) ++p;
                    if (p + 7 > payload_len) break;
                    std::string key(reinterpret_cast<const char*>(payload + s), p - s);
                    uint32_t data_off = rd_u32(payload + p + 3);
                    p += 7;

                    uint32_t mtpos = (data_off + 4 <= kw0_data.size()) ? rd_u32(kw0_data.data() + data_off) : 0;

                    auto b1 = key.find('!');
                    if (b1 == std::string::npos) continue;
                    auto b2 = key.find('!', b1 + 1);
                    GalleryEntry ge;
                    ge.title = key.substr(0, b1);
                    while (!ge.title.empty() && ge.title.back() == ' ') ge.title.pop_back();
                    if (ge.title.rfind("ZZ__", 0) == 0) continue; // Skip internal hidden Anatomy pop-up plates
                    ge.r_id = to_upper_ascii((b2 != std::string::npos) ? key.substr(b1 + 1, b2 - b1 - 1) : key.substr(b1 + 1));
                    ge.type_code = (b2 != std::string::npos) ? key.substr(b2 + 1) : "";
                    ge.kind = media_kind_from_code(ge.type_code);
                    ge.media_topic_pos = mtpos;

                    auto mit = rid_map_.find(ge.r_id);
                    if (mit == rid_map_.end() || mit->second.asset_stem.empty()) {
                        continue; // Skip unlinked alias entries without a backing media asset
                    }
                    if (seen_stem[mit->second.asset_stem]) {
                        continue; // Deduplicate assets referenced by multiple articles
                    }
                    seen_stem[mit->second.asset_stem] = true;

                    ge.asset_stem = mit->second.asset_stem;
                    ge.article_title = mit->second.article_title;
                    ge.article_topic_id = resolve_context_id(mit->second.article_ctx_id);
                    if (ge.article_topic_id == 0xFFFFFFFFu && !ge.article_title.empty()) {
                        ge.article_topic_id = find_article_by_title(ge.article_title);
                    }
                    if (mit->second.media_topic_pos == 0 && mtpos != 0) {
                        mit->second.media_topic_pos = mtpos;
                    }

                    // Resolve actual backing stream so Gallery only shows real media with accurate filter categories
                    MediaRef resolved;
                    resolve_media_ref(ge.r_id, ge.title, 0, resolved);
                    if (resolved.stream_name.empty() && resolved.audio_stream.empty()) {
                        continue; // Skip non-media Timeline/InterActivity markers with no visual or audio stream
                    }
                    if (resolved.kind == MediaKind::Video || resolved.kind == MediaKind::Animation ||
                        resolved.kind == MediaKind::Midi || resolved.kind == MediaKind::Audio) {
                        ge.kind = resolved.kind;
                    } else if (ge.kind == MediaKind::Chart && !resolved.stream_name.empty()) {
                        // Visual charts/tables with real DIB/SHG streams stay browseable
                    } else if (!resolved.stream_name.empty()) {
                        ge.kind = MediaKind::Image;
                    }
                    gallery_.push_back(std::move(ge));
                }
                return true;
            });
    }
    return true;
}

const ArticleSummary* EncartaDatabase::get_summary(uint32_t topic_id) const {
    return (topic_id < articles_.size()) ? &articles_[topic_id] : nullptr;
}

uint32_t EncartaDatabase::resolve_context_id(uint32_t context_id) const {
    auto it = context_to_topic_.find(context_id);
    if (it != context_to_topic_.end()) return it->second;
    // Try forcing low nibble to 1 (section anchor -> article root)
    uint32_t root_ctx = (context_id & 0xFFFFFFF0u) | 1u;
    it = context_to_topic_.find(root_ctx);
    return (it != context_to_topic_.end()) ? it->second : 0xFFFFFFFFu;
}

uint32_t EncartaDatabase::find_article_by_title(const std::string& title) const {
    std::string target = to_lower_ascii(title);
    for (const auto& a : articles_) {
        if (a.title_lower == target) return a.topic_id;
    }
    return 0xFFFFFFFFu;
}

const std::vector<CategoryGroup>& EncartaDatabase::subcategories(int cat_num) const {
    static const std::vector<CategoryGroup> kEmpty;
    if (cat_num < 1 || cat_num >= static_cast<int>(subcats_by_cat_.size())) return kEmpty;
    return subcats_by_cat_[cat_num];
}

const CategoryGroup* EncartaDatabase::find_group(const std::string& grp_name) const {
    if (grp_name.empty()) return nullptr;
    std::string u = to_upper_ascii(grp_name);
    for (const auto& g : top_categories_) if (g.grp_name == u) return &g;
    for (const auto& vec : subcats_by_cat_)
        for (const auto& g : vec) if (g.grp_name == u) return &g;
    auto it = media_groups_.find(u);
    return (it != media_groups_.end()) ? &it->second : nullptr;
}

std::vector<uint32_t> EncartaDatabase::search_pinpointer(
    const std::string& query,
    const std::string& category_grp,
    MediaFilter media_filter,
    size_t max_results) const {

    const CategoryGroup* cat_g = find_group(category_grp);
    const CategoryGroup* med_g = nullptr;
    switch (media_filter) {
        case MediaFilter::Images:          med_g = find_group("IMAGE.GRP"); break;
        case MediaFilter::Audio:           med_g = find_group("AUDIO.GRP"); break;
        case MediaFilter::Animations:      med_g = find_group("ANIMATION.GRP"); break;
        case MediaFilter::Charts:          med_g = find_group("CHART.GRP"); break;
        case MediaFilter::InterActivities: med_g = find_group("INTERACT.GRP"); break;
        default: break;
    }

    std::string q = to_lower_ascii(query);
    while (!q.empty() && q.front() == ' ') q.erase(q.begin());
    while (!q.empty() && q.back() == ' ') q.pop_back();

    std::vector<uint32_t> prefix_hits;
    std::vector<uint32_t> substr_hits;
    prefix_hits.reserve(std::min<size_t>(max_results, 512));

    for (const auto& art : articles_) {
        if (art.title.empty()) continue;
        if (cat_g && !cat_g->contains(art.topic_id)) continue;
        if (med_g && !med_g->contains(art.topic_id)) continue;

        if (q.empty()) {
            prefix_hits.push_back(art.topic_id);
            if (prefix_hits.size() >= max_results) break;
        } else {
            auto pos = art.title_lower.find(q);
            if (pos == 0) {
                prefix_hits.push_back(art.topic_id);
            } else if (pos != std::string::npos && substr_hits.size() < max_results) {
                substr_hits.push_back(art.topic_id);
            }
        }
    }

    if (prefix_hits.size() > max_results) {
        prefix_hits.resize(max_results);
    } else if (prefix_hits.size() < max_results && !substr_hits.empty()) {
        size_t need = max_results - prefix_hits.size();
        size_t take = std::min(need, substr_hits.size());
        prefix_hits.insert(prefix_hits.end(), substr_hits.begin(), substr_hits.begin() + take);
    }
    return prefix_hits;
}

std::vector<uint32_t> EncartaDatabase::search_full_text(
    const std::string& query,
    const std::string& category_grp,
    size_t max_results) const {
    std::vector<uint32_t> results;
    std::string q = to_lower_ascii(query);
    if (q.size() < 2) return results;

    const CategoryGroup* cat_g = find_group(category_grp);
    const M12StreamInfo* topic_info = encarta_m12_.find_stream("|TOPIC");
    if (!topic_info) return results;

    // First include title matches
    auto title_hits = search_pinpointer(query, category_grp, MediaFilter::All, max_results / 2);
    std::unordered_map<uint32_t, bool> seen;
    for (uint32_t id : title_hits) {
        results.push_back(id);
        seen[id] = true;
    }
    if (results.size() >= max_results) return results;

    // Scan |TOPIC blocks cleanly (compressed 4KB blocks = ~9545 blocks total; stops early at max_results)
    uint32_t total_blocks = topic_info->used_size / 4096;
    std::vector<uint8_t> raw(4096), dec;
    for (uint32_t blk = 0; blk < total_blocks && results.size() < max_results; ++blk) {
        if (!encarta_m12_.read_stream_range(*topic_info, blk * 4096, 4096, raw.data())) break;
        M12Archive::lz77_decompress(raw.data() + 12, 4096 - 12, dec);
        // Case-insensitive fast substring probe inside decompressed block
        std::string lower(dec.size(), '\0');
        for (size_t i = 0; i < dec.size(); ++i) {
            unsigned char c = dec[i];
            lower[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : static_cast<char>(c);
        }
        if (lower.find(q) == std::string::npos) continue;

        // Walk topic headers in this block to attribute match accurately
        uint32_t first_va = rd_u32(raw.data() + 4);
        uint32_t base_va = blk << 14;
        if (first_va < base_va + 12) continue;
        size_t off = (first_va - base_va) - 12;
        uint32_t cur_topic = 0xFFFFFFFFu;
        // Find owning topic for links before first RecType=2 in block
        uint32_t blk_tpos_lo = blk << 15;
        auto it = std::lower_bound(articles_.begin(), articles_.end(), blk_tpos_lo,
            [](const ArticleSummary& a, uint32_t tp) { return a.topic_pos < tp; });
        if (it != articles_.begin()) cur_topic = std::prev(it)->topic_id;

        while (off + 21 <= dec.size() && results.size() < max_results) {
            uint32_t bsz = rd_u32(dec.data() + off);
            uint32_t next_b = rd_u32(dec.data() + off + 12);
            uint32_t dlen1 = rd_u32(dec.data() + off + 16);
            uint8_t rtype = dec[off + 20];
            if (bsz == 0 || off + bsz > dec.size()) break;

            if (rtype == 0x02 && off + 21 + 16 <= dec.size()) {
                cur_topic = rd_u32(dec.data() + off + 21 + 12);
            } else if (rtype == 0x20 && cur_topic < articles_.size() && !seen[cur_topic] && dlen1 < bsz) {
                if (!cat_g || cat_g->contains(cur_topic)) {
                    std::string_view sv(lower.data() + off + dlen1, bsz - dlen1);
                    if (sv.find(q) != std::string_view::npos) {
                        seen[cur_topic] = true;
                        results.push_back(cur_topic);
                    }
                }
            }
            if ((next_b >> 14) != blk || next_b == 0xFFFFFFFFu) break;
            size_t next_off = (next_b - base_va) - 12;
            if (next_off <= off) break;
            off = next_off;
        }
    }
    return results;
}

bool EncartaDatabase::read_topic_block(
    const M12Archive& arch,
    const M12StreamInfo& topic_info,
    uint32_t blk_idx,
    std::vector<uint8_t>& out_dec,
    uint32_t& out_first_va) const {

    uint64_t arch_tag = (&arch == &encarta_m12_) ? 1ULL : 2ULL;
    uint64_t key = (arch_tag << 32) | blk_idx;

    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        auto it = block_cache_map_.find(key);
        if (it != block_cache_map_.end()) {
            block_cache_.splice(block_cache_.begin(), block_cache_, it->second);
            out_dec = it->second->data;
            out_first_va = it->second->first_va;
            return true;
        }
    }

    uint32_t byte_off = blk_idx * 4096;
    if (byte_off + 12 >= topic_info.used_size) return false;
    uint32_t read_len = std::min<uint32_t>(4096, topic_info.used_size - byte_off);
    std::vector<uint8_t> raw(read_len);
    if (!arch.read_stream_range(topic_info, byte_off, read_len, raw.data())) return false;

    out_first_va = rd_u32(raw.data() + 4);
    M12Archive::lz77_decompress(raw.data() + 12, read_len - 12, out_dec);

    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        constexpr size_t kMaxCachedBlocks = 128;
        if (block_cache_.size() >= kMaxCachedBlocks) {
            block_cache_map_.erase(block_cache_.back().key);
            block_cache_.pop_back();
        }
        block_cache_.push_front({key, out_first_va, out_dec});
        block_cache_map_[key] = block_cache_.begin();
    }
    return true;
}

void EncartaDatabase::parse_mv2_paragraph(
    const uint8_t* p1, size_t p1_len,
    const uint8_t* p2, size_t p2_len,
    ArticleParagraph& out_para,
    bool is_title_para) const {

    out_para.is_title = is_title_para;

    // 1. Parse MV2 ParaInfo header in p1
    size_t p = 0;
    (void)rd_mv2_cdword(p1, p1_len, p); // TopicSize
    (void)rd_cword(p1, p1_len, p);      // TopicLen
    if (p + 8 > p1_len) return;
    p += 4; // 4-byte ParaId (00 80 76 91)
    uint32_t pflags = rd_u32(p1 + p);
    p += 4;

    for (int bit = 1; bit <= 6; ++bit) {
        if (pflags & (1u << bit)) {
            (void)rd_cword(p1, p1_len, p);
        }
    }
    if (pflags & 0x0100u) p += 3; // BorderInfo
    if (pflags & 0x0200u) {       // TabInfo
        uint16_t ntabs = rd_cword(p1, p1_len, p);
        for (uint16_t t = 0; t < ntabs && p < p1_len; ++t) {
            uint16_t tv = rd_cword(p1, p1_len, p);
            if (tv & 0x4000u) (void)rd_cword(p1, p1_len, p);
        }
    }

    // 2. Walk text p2 and synchronize formatting commands in p1 at every '\0' byte
    int cur_font = 2;
    bool in_link = false;
    uint32_t link_ctx = 0;
    uint32_t link_tid = 0xFFFFFFFFu;

    size_t tp = 0;
    while (tp < p2_len) {
        if (p2[tp] == 0) {
            ++tp;
            if (p >= p1_len) continue;
            uint8_t cmd = p1[p++];
            if (cmd == 0xFF) break;

            if (cmd == 0x80) {
                if (p + 2 <= p1_len) {
                    cur_font = rd_u16(p1 + p);
                    p += 2;
                }
            } else if (cmd == 0x81) {
                TextRun r;
                r.font_id = cur_font;
                r.is_line_break = true;
                r.text = L"\n";
                out_para.runs.push_back(std::move(r));
            } else if (cmd == 0x82) {
                // End of paragraph
                break;
            } else if (cmd == 0x83) {
                TextRun r;
                r.font_id = cur_font;
                r.is_tab = true;
                r.text = L"    ";
                out_para.runs.push_back(std::move(r));
                out_para.plain_text += L"    ";
            } else if (cmd == 0x8B) {
                TextRun r;
                r.font_id = cur_font;
                r.text = L"\u00A0";
                out_para.runs.push_back(std::move(r));
                out_para.plain_text += L" ";
            } else if (cmd == 0x8C) {
                TextRun r;
                r.font_id = cur_font;
                r.text = L"-";
                out_para.runs.push_back(std::move(r));
                out_para.plain_text += L"-";
            } else if (cmd == 0x22) {
                // MV2 Date/Number index marker (6 bytes)
                p = std::min(p + 6, p1_len);
            } else if (cmd == 0x86 || cmd == 0x87 || cmd == 0x88) {
                // Embedded window / inline bitmap
                if (p >= p1_len) break;
                uint8_t btype = p1[p++];
                uint32_t blen = rd_mv2_cdword(p1, p1_len, p);
                size_t end_b = std::min(p + blen, p1_len);
                if (btype == 0x05 && p + 6 < end_b) {
                    // Embedded window string: "ENC95UI, MEDIA95EW, R014993 I Letter \"A\""
                    const uint8_t* str_p = p1 + p + 6;
                    size_t str_max = end_b - (p + 6);
                    size_t slen = 0;
                    while (slen < str_max && str_p[slen] != 0) ++slen;
                    std::string ew(reinterpret_cast<const char*>(str_p), slen);
                    auto rpos = ew.find("R0");
                    if (rpos == std::string::npos) rpos = ew.find("R1");
                    if (rpos != std::string::npos && rpos + 7 <= ew.size()) {
                        std::string rid = ew.substr(rpos, 7);
                        char khint = 'I';
                        std::string mtitle;
                        size_t after = rpos + 7;
                        while (after < ew.size() && ew[after] == ' ') ++after;
                        if (after < ew.size()) {
                            khint = ew[after++];
                            while (after < ew.size() && ew[after] == ' ') ++after;
                            if (after < ew.size()) mtitle = ew.substr(after);
                        }
                        MediaRef mref;
                        if (resolve_media_ref(rid, mtitle, khint, mref)) {
                            out_para.embedded_media.push_back(std::move(mref));
                        }
                    }
                }
                p = end_b;
            } else if (cmd == 0x89) {
                in_link = false;
                link_ctx = 0;
                link_tid = 0xFFFFFFFFu;
            } else if (cmd == 0xE0 || cmd == 0xE1 || cmd == 0xE2 || cmd == 0xE3 || cmd == 0xE6 || cmd == 0xE7) {
                if (p + 4 <= p1_len) {
                    link_ctx = rd_u32(p1 + p);
                    p += 4;
                    link_tid = resolve_context_id(link_ctx);
                    in_link = true;
                }
            } else if (cmd == 0xEA || cmd == 0xEB || cmd == 0xEE || cmd == 0xEF || cmd == 0xC8 || cmd == 0xCC) {
                if (p + 2 <= p1_len) {
                    uint16_t slen = rd_u16(p1 + p);
                    p = std::min<size_t>(p + 2 + slen, p1_len);
                }
            }
        } else {
            size_t start = tp;
            while (tp < p2_len && p2[tp] != 0) ++tp;
            std::string seg(reinterpret_cast<const char*>(p2 + start), tp - start);
            std::wstring wseg = cp1252_to_wide(seg);
            if (!wseg.empty()) {
                TextRun run;
                run.text = wseg;
                run.font_id = cur_font;
                run.is_link = in_link;
                run.link_context_id = link_ctx;
                run.link_topic_id = link_tid;
                out_para.runs.push_back(std::move(run));
                out_para.plain_text += wseg;
            }
        }
    }

    // Detect authentic Encarta 95 section headings via |FONT style_id (31=H1, 32=H2, 30=H3)
    if (!is_title_para && !out_para.runs.empty() && !out_para.plain_text.empty() && out_para.plain_text.size() < 120) {
        int fid = out_para.runs[0].font_id;
        if (fid >= 0 && fid < static_cast<int>(fonts_.size())) {
            uint16_t sid = fonts_[fid].style_id;
            if (sid == 31) {
                out_para.is_heading = true;
                out_para.heading_level = 1;
            } else if (sid == 32 || sid == 30) {
                out_para.is_heading = true;
                out_para.heading_level = 2;
            }
        }
    }
}

bool EncartaDatabase::load_article(uint32_t topic_id, ArticleContent& out) const {
    out = {};
    if (topic_id >= articles_.size()) return false;
    const auto& sum = articles_[topic_id];

    const M12StreamInfo* topic_info = encarta_m12_.find_stream("|TOPIC");
    if (!topic_info) return false;

    out.topic_id = topic_id;
    out.title = sum.title;
    out.wtitle = cp1252_to_wide(sum.title);
    out.primary_cat = sum.primary_cat;
    out.primary_subcat = sum.primary_subcat;
    for (const auto& c : top_categories_) {
        if (c.cat_num == sum.primary_cat) {
            out.category_name = c.title;
            break;
        }
    }

    // Locate the TopicHeader (RecType == 0x02 with TopicNum == topic_id) in block `sum.topic_pos >> 15`
    uint32_t cur_blk = sum.topic_pos >> 15;
    std::vector<uint8_t> dec;
    uint32_t first_va = 0;
    if (!read_topic_block(encarta_m12_, *topic_info, cur_blk, dec, first_va)) return false;

    uint32_t base_va = cur_blk << 14;
    if (first_va < base_va + 12) return false;
    size_t off = (first_va - base_va) - 12;

    bool found_header = false;
    uint32_t next_va = 0xFFFFFFFFu;
    uint32_t nonscroll_va = 0xFFFFFFFFu;

    // Scan links in this block (and up to 1 next block if topic header sits right across boundary)
    for (int guard = 0; guard < 128 && !found_header; ++guard) {
        if (off + 21 > dec.size()) break;
        uint32_t bsz   = rd_u32(dec.data() + off);
        uint32_t nb    = rd_u32(dec.data() + off + 12);
        uint32_t dlen1 = rd_u32(dec.data() + off + 16);
        uint8_t rtype  = dec[off + 20];
        if (bsz == 0) break;

        if (rtype == 0x02 && off + 21 + 28 <= dec.size()) {
            uint32_t tnum = rd_u32(dec.data() + off + 21 + 12);
            if (tnum == topic_id) {
                found_header = true;
                nonscroll_va = rd_u32(dec.data() + off + 21 + 16);
                next_va = nb;
                // Extract context ID string from part2: "Title\000012000()"
                if (dlen1 < bsz && off + bsz <= dec.size()) {
                    const uint8_t* p2 = dec.data() + off + dlen1;
                    size_t p2_len = bsz - dlen1;
                    size_t nul = 0;
                    while (nul < p2_len && p2[nul] != 0) ++nul;
                    if (nul + 1 < p2_len) {
                        std::string ctx_s(reinterpret_cast<const char*>(p2 + nul + 1), p2_len - nul - 1);
                        uint32_t raw_ctx = static_cast<uint32_t>(std::strtoul(ctx_s.c_str(), nullptr, 16));
                        if (raw_ctx != 0) out.context_id = raw_ctx | 1u;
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
            if (!read_topic_block(encarta_m12_, *topic_info, cur_blk, dec, first_va)) break;
        }
        if (nb < base_va + 12) break;
        off = (nb - base_va) - 12;
    }

    if (!found_header) return false;

    // Helper to read a full TopicLink that may span across 4KB block boundaries!
    auto read_full_link = [&](uint32_t va, std::vector<uint8_t>& link_buf) -> bool {
        uint32_t blk = va >> 14;
        uint32_t bva = blk << 14;
        if (va < bva + 12) return false;
        size_t loff = (va - bva) - 12;

        std::vector<uint8_t> blk_dec;
        uint32_t fva = 0;
        if (!read_topic_block(encarta_m12_, *topic_info, blk, blk_dec, fva)) return false;
        if (loff >= blk_dec.size()) return false;

        // Ensure at least 21-byte header is assembled (even if header itself crosses block boundary)
        link_buf.assign(blk_dec.begin() + loff, blk_dec.end());
        uint32_t next_blk = blk + 1;
        while (link_buf.size() < 21) {
            std::vector<uint8_t> nb_dec;
            uint32_t nfva = 0;
            if (!read_topic_block(encarta_m12_, *topic_info, next_blk++, nb_dec, nfva) || nb_dec.empty()) return false;
            link_buf.insert(link_buf.end(), nb_dec.begin(), nb_dec.end());
        }
        uint32_t bsz = rd_u32(link_buf.data());
        if (bsz < 21 || bsz > 2 * 1024 * 1024) return false;
        while (link_buf.size() < bsz) {
            std::vector<uint8_t> nb_dec;
            uint32_t nfva = 0;
            if (!read_topic_block(encarta_m12_, *topic_info, next_blk++, nb_dec, nfva) || nb_dec.empty()) return false;
            link_buf.insert(link_buf.end(), nb_dec.begin(), nb_dec.end());
        }
        link_buf.resize(bsz);
        return true;
    };

    // Walk all TopicLinks belonging to this article until next RecType == 0x02!
    uint32_t cur_va = next_va;
    std::vector<uint8_t> link_buf;
    for (int link_guard = 0; link_guard < 2500 && cur_va != 0xFFFFFFFFu; ++link_guard) {
        if (!read_full_link(cur_va, link_buf)) break;

        uint32_t bsz   = rd_u32(link_buf.data());
        uint32_t nb    = rd_u32(link_buf.data() + 12);
        uint32_t dlen1 = rd_u32(link_buf.data() + 16);
        uint8_t rtype  = link_buf[20];
        if (rtype == 0x02) break; // Reached next article!

        if ((rtype == 0x20 || rtype == 0x23) && dlen1 >= 21 && dlen1 <= bsz) {
            ArticleParagraph para;
            bool is_title = (cur_va == nonscroll_va);
            parse_mv2_paragraph(
                link_buf.data() + 21, dlen1 - 21,
                link_buf.data() + dlen1, bsz - dlen1,
                para, is_title);

            for (auto& m : para.embedded_media) {
                out.media.push_back(m);
            }

            if (!is_title && (!para.plain_text.empty() || !para.embedded_media.empty())) {
                if (para.is_heading) {
                    out.outline.push_back({para.plain_text, out.paragraphs.size(), para.heading_level});
                }
                out.paragraphs.push_back(std::move(para));
            }
        }

        if (nb == cur_va) break;
        cur_va = nb;
    }

    // Load See Also list from SEEALSO.DAT using exact offset from ENCART95.DAT!
    if (sum.seealso_offset > 0 && sum.seealso_offset + 2 <= seealso_dat_.size()) {
        size_t sp = sum.seealso_offset;
        uint16_t cnt = rd_u16(seealso_dat_.data() + sp);
        sp += 2;
        for (uint16_t i = 0; i < cnt && sp + 8 <= seealso_dat_.size(); ++i, sp += 8) {
            uint32_t raw_ctx = rd_u32(seealso_dat_.data() + sp);
            uint32_t str_off = rd_u32(seealso_dat_.data() + sp + 4);
            SeeAlsoItem sai;
            sai.context_id = raw_ctx;
            sai.title = read_cstr(enc95f_str_, str_off);
            sai.topic_id = resolve_context_id(raw_ctx);
            if (sai.topic_id == 0xFFFFFFFFu && !sai.title.empty()) {
                sai.topic_id = find_article_by_title(sai.title);
            }
            if (!sai.title.empty()) {
                out.see_also.push_back(std::move(sai));
            }
        }
    }

    return true;
}

bool EncartaDatabase::resolve_media_ref(const std::string& r_id, const std::string& fallback_title, char kind_hint, MediaRef& out) const {
    out = {};
    out.r_id = to_upper_ascii(r_id);
    out.title = fallback_title;
    out.kind = media_kind_from_code("", kind_hint);

    auto it = rid_map_.find(out.r_id);
    if (it != rid_map_.end()) {
        out.asset_stem = it->second.asset_stem;
        out.media_topic_pos = it->second.media_topic_pos;
    } else if (out.r_id.size() == 7 && out.r_id[0] == 'R') {
        // Fallback stem guess: R014993 -> T014993A
        out.asset_stem = "T" + out.r_id.substr(1) + "A";
    }

    const std::string& stem = out.asset_stem;
    if (!stem.empty()) {
        // 1. Always locate visual artwork/thumbnail if present in MEDIA.M12 or ENCARTA.M12
        if (media_m12_.has_stream(stem + ".FIF")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".FIF";
            out.is_fractal = true;
            if (media_m12_.has_stream(stem + ".FSM")) out.thumb_stream = stem + ".FSM";
        } else if (media_m12_.has_stream(stem + ".FSM")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".FSM";
            out.thumb_stream = stem + ".FSM";
            out.is_fractal = true;
        } else if (media_m12_.has_stream(stem + ".DI$")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".DI$";
            if (media_m12_.has_stream(stem + ".DS$")) out.thumb_stream = stem + ".DS$";
        } else if (media_m12_.has_stream(stem + ".SHG")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".SHG";
            out.is_shg = true;
            if (media_m12_.has_stream(stem + ".DS$")) out.thumb_stream = stem + ".DS$";
        } else if (media_m12_.has_stream(stem + ".DS$")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".DS$";
            out.thumb_stream = stem + ".DS$";
        } else if (media_m12_.has_stream(stem + ".DSX")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".DSX";
            out.thumb_stream = stem + ".DSX";
        } else if (media_m12_.has_stream(stem + ".DIB")) {
            out.source_archive = "MEDIA.M12";
            out.stream_name = stem + ".DIB";
        } else if (encarta_m12_.has_stream(stem + ".RLE")) {
            out.source_archive = "ENCARTA.M12";
            out.stream_name = stem + ".RLE";
        } else if (encarta_m12_.has_stream(stem + ".DIB")) {
            out.source_archive = "ENCARTA.M12";
            out.stream_name = stem + ".DIB";
        } else if (encarta_m12_.has_stream(stem + ".SHG")) {
            out.source_archive = "ENCARTA.M12";
            out.stream_name = stem + ".SHG";
            out.is_shg = true;
        }

        // 2. Locate playable Video / Animation / MIDI / Audio stream (check AVI & MMM BEFORE paired MM/*.WAV!)
        if (fs_.exists("ENCYC95/MM/AVI/" + stem + ".AVI")) {
            out.kind = MediaKind::Video;
            out.audio_archive = "ISO";
            out.audio_stream = "ENCYC95/MM/AVI/" + stem + ".AVI";
        } else if (fs_.exists("ENCYC95/MM/" + stem + ".MMM")) {
            out.kind = MediaKind::Animation;
            out.audio_archive = "ISO";
            out.audio_stream = "ENCYC95/MM/" + stem + ".MMM";
        } else if (audio_m12_.has_stream(stem + ".WAV")) {
            out.kind = MediaKind::Audio;
            out.audio_archive = "AUDIO.M12";
            out.audio_stream = stem + ".WAV";
        } else if (fs_.exists("ENCYC95/MM/" + stem + ".WAV")) {
            out.kind = MediaKind::Audio;
            out.audio_archive = "ISO";
            out.audio_stream = "ENCYC95/MM/" + stem + ".WAV";
        } else if (fs_.exists("ENCYC95/MM/MIDI/" + stem + ".MID")) {
            out.kind = MediaKind::Midi;
            out.audio_archive = "ISO";
            out.audio_stream = "ENCYC95/MM/MIDI/" + stem + ".MID";
        } else if (!out.stream_name.empty()) {
            if (out.kind == MediaKind::Unknown) out.kind = MediaKind::Image;
        }
    }
    return true;
}

bool EncartaDatabase::load_media_caption(MediaRef& ref) const {
    if (!media_m12_.is_open() || ref.r_id.empty()) return false;
    const M12StreamInfo* tinfo = media_m12_.find_stream("|TOPIC");
    if (!tinfo) return false;

    uint32_t blk = ref.media_topic_pos >> 15;
    std::vector<uint8_t> dec;
    uint32_t first_va = 0;
    if (!read_topic_block(media_m12_, *tinfo, blk, dec, first_va)) return false;

    uint32_t base_va = blk << 14;
    if (first_va < base_va + 12) return false;
    size_t off = (first_va - base_va) - 12;

    // Find the TopicHeader in this block whose title contains ref.r_id (e.g. "!R014993!")
    std::string needle = "!" + ref.r_id;
    bool found = false;
    uint32_t next_va = 0xFFFFFFFFu;
    for (int g = 0; g < 80; ++g) {
        if (off + 21 > dec.size()) break;
        uint32_t bsz = rd_u32(dec.data() + off);
        uint32_t nb = rd_u32(dec.data() + off + 12);
        uint32_t dlen1 = rd_u32(dec.data() + off + 16);
        uint8_t rtype = dec[off + 20];
        if (bsz == 0 || off + bsz > dec.size()) break;

        if (rtype == 0x02 && dlen1 < bsz) {
            std::string hdr_str(reinterpret_cast<const char*>(dec.data() + off + dlen1), bsz - dlen1);
            if (to_upper_ascii(hdr_str).find(needle) != std::string::npos) {
                found = true;
                next_va = nb;
                break;
            }
        }
        if (nb == 0xFFFFFFFFu || (nb >> 14) != blk) break;
        size_t noff = (nb - base_va) - 12;
        if (noff <= off) break;
        off = noff;
    }
    if (!found) return false;

    // Collect plain text paragraphs from this MEDIA.M12 topic
    std::vector<std::string> lines;
    uint32_t cur_va = next_va;
    uint32_t cur_blk = blk;
    for (int g = 0; g < 32 && cur_va != 0xFFFFFFFFu; ++g) {
        uint32_t nblk = cur_va >> 14;
        if (nblk != cur_blk) {
            cur_blk = nblk;
            base_va = cur_blk << 14;
            if (!read_topic_block(media_m12_, *tinfo, cur_blk, dec, first_va)) break;
        }
        if (cur_va < base_va + 12) break;
        size_t loff = (cur_va - base_va) - 12;
        if (loff + 21 > dec.size()) break;
        uint32_t bsz = rd_u32(dec.data() + loff);
        uint32_t nb = rd_u32(dec.data() + loff + 12);
        uint32_t dlen1 = rd_u32(dec.data() + loff + 16);
        uint8_t rtype = dec[loff + 20];
        if (bsz == 0 || loff + bsz > dec.size() || rtype == 0x02) break;

        if (rtype == 0x20 && dlen1 < bsz) {
            // Strip null formatting delimiters to extract clean CP1252 text
            std::string text;
            const uint8_t* p2 = dec.data() + loff + dlen1;
            size_t p2_len = bsz - dlen1;
            for (size_t i = 0; i < p2_len; ++i) {
                if (p2[i] != 0) text.push_back(static_cast<char>(p2[i]));
            }
            if (!text.empty()) lines.push_back(std::move(text));
        }
        if (nb == cur_va) break;
        cur_va = nb;
    }

    if (lines.size() >= 3) {
        if (ref.title.empty()) ref.title = lines[0];
        ref.caption = lines[1];
        for (size_t i = 2; i + 1 < lines.size(); ++i) ref.caption += "\n" + lines[i];
        ref.credit = lines.back();
    } else if (lines.size() == 2) {
        if (ref.title.empty()) ref.title = lines[0];
        ref.caption = lines[1];
    } else if (lines.size() == 1) {
        ref.caption = lines[0];
    }
    return !lines.empty();
}

std::vector<size_t> EncartaDatabase::search_gallery(const std::string& query, MediaKind filter_kind, size_t max_results) const {
    std::string q = to_lower_ascii(query);
    std::vector<size_t> out;
    out.reserve(std::min<size_t>(max_results, 512));
    for (size_t i = 0; i < gallery_.size(); ++i) {
        const auto& ge = gallery_[i];
        if (filter_kind != MediaKind::Unknown) {
            bool match = (ge.kind == filter_kind);
            if (filter_kind == MediaKind::Video && ge.kind == MediaKind::Animation) match = true;
            if (filter_kind == MediaKind::Image && ge.kind == MediaKind::Chart) match = true;
            if (!match) continue;
        }
        if (!q.empty()) {
            if (to_lower_ascii(ge.title).find(q) == std::string::npos &&
                to_lower_ascii(ge.article_title).find(q) == std::string::npos) {
                continue;
            }
        }
        out.push_back(i);
        if (out.size() >= max_results) break;
    }
    return out;
}

bool EncartaDatabase::load_media_image(const MediaRef& ref, ImageBGRA& out, bool prefer_thumb, int fractal_scale, bool restore_dib) const {
    if (ref.stream_name.empty()) {
        // Live first-frame thumbnail generation for .AVI Indeo 3.2 videos & .MMM Director animations!
        if (ref.kind == MediaKind::Video && !ref.audio_stream.empty() && indeo3_tables_.is_ready()) {
            std::vector<uint8_t> avi;
            if (!fs_.read_file(ref.audio_stream, avi)) return false;
            if (!AviIndeo3Player::decode_first_frame(avi, indeo3_tables_, out)) return false;
            if (!prefer_thumb && restore_dib && out.width <= 360) {
                out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.25f);
            }
            return out.valid();
        }
        if (ref.kind == MediaKind::Animation && !ref.audio_stream.empty()) {
            std::vector<uint8_t> mmm;
            if (!fs_.read_file(ref.audio_stream, mmm)) return false;
            if (!MmmAnimationPlayer::render_first_frame(mmm, out)) return false;
            if (!prefer_thumb && restore_dib && out.width <= 460) {
                out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.22f);
            }
            return out.valid();
        }
        return false;
    }

    std::string target = (prefer_thumb && !ref.thumb_stream.empty()) ? ref.thumb_stream : ref.stream_name;
    std::vector<uint8_t> raw;
    if (ref.source_archive == "MEDIA.M12") {
        if (!media_m12_.read_stream(target, raw)) {
            if (!media_m12_.read_stream(ref.stream_name, raw)) return false;
            target = ref.stream_name;
        }
    } else if (ref.source_archive == "ENCARTA.M12") {
        if (!encarta_m12_.read_stream(target, raw)) return false;
    } else {
        if (!fs_.read_file(target, raw)) return false;
    }

    // 1. Fractal image (.FIF / .FSM) -> 1:1 POEMWINC.DLL true 24-bit decoder + Lanczos-3 Restoration upscale
    if (PoemFifDecoder::is_fif(raw.data(), raw.size())) {
        int scale = prefer_thumb ? 1 : std::clamp(fractal_scale, 1, 3);
        if (!poem_decoder_.decode(raw, out, scale)) return false;
        if (!prefer_thumb && scale >= 2 && out.width <= 540) {
            out = MediaDecoders::upscale_restore(out, out.width * scale, out.height * scale, restore_dib ? 0.30f : 0.0f);
        } else if (!prefer_thumb && restore_dib) {
            MediaDecoders::apply_unsharp_restore(out, 0.25f);
        }
        return true;
    }

    // 2. Segmented Hypergraphics (.SHG)
    if (ref.is_shg || (raw.size() >= 4 && raw[0] == 'l' && (raw[1] == 'p' || raw[1] == 'P'))) {
        std::vector<ShgHotspot> hs;
        if (!MediaDecoders::decode_shg(raw.data(), raw.size(), out, hs)) return false;
        if (!prefer_thumb && restore_dib && out.width < 600) {
            out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.25f);
        }
        return true;
    }

    // 3. DIB / RLE8 / KWAJ-compressed .DI$ / .DS$
    if (!MediaDecoders::decode_dib(raw, out)) return false;
    if (!prefer_thumb && restore_dib && out.width > 0 && out.width <= 520) {
        out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.25f);
    }
    return true;
}

bool EncartaDatabase::load_media_audio(const MediaRef& ref, std::vector<uint8_t>& out_bytes, bool& is_midi) const {
    is_midi = false;
    if (ref.audio_stream.empty()) return false;
    if (ref.kind == MediaKind::Midi) {
        is_midi = true;
        return fs_.read_file(ref.audio_stream, out_bytes);
    }
    if (ref.audio_archive == "AUDIO.M12") {
        return audio_m12_.read_stream(ref.audio_stream, out_bytes);
    }
    if (ref.audio_archive == "ISO") {
        return fs_.read_file(ref.audio_stream, out_bytes);
    }
    return false;
}

bool EncartaDatabase::load_video_bytes(const MediaRef& ref, std::vector<uint8_t>& out_avi) const {
    if (ref.kind != MediaKind::Video || ref.audio_stream.empty()) return false;
    return fs_.read_file(ref.audio_stream, out_avi);
}

bool EncartaDatabase::load_animation_bytes(const MediaRef& ref, std::vector<uint8_t>& out_mmm, std::vector<uint8_t>& out_wav) const {
    out_wav.clear();
    if (ref.kind != MediaKind::Animation || ref.audio_stream.empty()) return false;
    if (!fs_.read_file(ref.audio_stream, out_mmm)) return false;
    // Automatically pair ENCYC95/MM/<stem>.WAV voiceover/soundtrack if present!
    if (ref.audio_stream.size() > 4) {
        std::string wav_path = ref.audio_stream.substr(0, ref.audio_stream.size() - 4) + ".WAV";
        if (fs_.exists(wav_path)) {
            fs_.read_file(wav_path, out_wav);
        }
    }
    return true;
}

void EncartaDatabase::load_anatomy_index() {
    anatomy_systems_.clear();
    if (!anatomy_m12_.is_open()) return;

    struct SysDef {
        const char* name;
        const char* shg;
        const char* article;
    };
    static constexpr SysDef kSystems[] = {
        {"Skeletal System",    "t012328a.shg", "Skeleton"},
        {"Muscular System",    "t012329a.shg", "Muscle"},
        {"Respiratory System", "t012902a.shg", "Respiration"},
        {"Circulatory System", "t012331a.shg", "Circulatory System"},
        {"Nervous System",     "t012330a.shg", "Nervous System"},
        {"Digestive System",   "t051187a.shg", "Digestion"},
        {"Endocrine System",   "t012337a.shg", "Endocrine System"},
        {"Urinary System",     "t051195a.shg", "Excretion"}
    };

    for (const auto& def : kSystems) {
        std::vector<uint8_t> raw;
        if (!anatomy_m12_.read_stream(def.shg, raw)) continue;
        ImageBGRA img;
        std::vector<ShgHotspot> hotspots;
        if (!MediaDecoders::decode_shg(raw.data(), raw.size(), img, hotspots)) continue;

        AnatomySystem sys;
        sys.name = def.name;
        sys.shg_stream = def.shg;
        sys.article_title = def.article;
        sys.article_topic_id = find_article_by_title(def.article);
        sys.image_w = img.width;
        sys.image_h = img.height;

        for (size_t i = 0; i < hotspots.size(); ++i) {
            const auto& hs = hotspots[i];
            AnatomyPlate pl;
            pl.hotspot = hs;
            pl.r_id = to_upper_ascii(hs.target);
            if (pl.r_id.size() == 7 && pl.r_id[0] == 'R') {
                std::string stem = "t" + pl.r_id.substr(1) + "a.dib";
                if (anatomy_m12_.has_stream(stem)) {
                    pl.dib_stream = stem;
                }
            }
            // Pull authentic title, caption & linked article from MEDIA.M12!
            MediaRef mr;
            if (!pl.r_id.empty() && resolve_media_ref(pl.r_id, "", 'I', mr)) {
                load_media_caption(mr);
                pl.title = mr.title;
                pl.caption = mr.caption;
                pl.credit = mr.credit;
                auto mit = rid_map_.find(pl.r_id);
                if (mit != rid_map_.end()) {
                    pl.article_topic_id = resolve_context_id(mit->second.article_ctx_id);
                    if (pl.article_topic_id == 0xFFFFFFFFu && !mit->second.article_title.empty()) {
                        pl.article_topic_id = find_article_by_title(mit->second.article_title);
                    }
                }
            }
            if (pl.title.empty()) {
                pl.title = sys.name + " Detail " + std::to_string(i + 1);
            }
            sys.plates.push_back(std::move(pl));
        }

        anatomy_systems_.push_back(std::move(sys));
    }
}

bool EncartaDatabase::load_anatomy_system_image(size_t sys_idx, ImageBGRA& out, std::vector<ShgHotspot>& hotspots, bool restore_2x) const {
    if (!anatomy_m12_.is_open() || sys_idx >= anatomy_systems_.size()) return false;
    std::vector<uint8_t> raw;
    if (!anatomy_m12_.read_stream(anatomy_systems_[sys_idx].shg_stream, raw)) return false;
    if (!MediaDecoders::decode_shg(raw.data(), raw.size(), out, hotspots)) return false;
    if (restore_2x && out.width > 0 && out.width <= 640) {
        out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.22f);
    }
    return out.valid();
}

bool EncartaDatabase::load_anatomy_plate_image(const std::string& dib_stream, ImageBGRA& out, bool restore_2x) const {
    if (!anatomy_m12_.is_open() || dib_stream.empty()) return false;
    std::vector<uint8_t> raw;
    if (!anatomy_m12_.read_stream(dib_stream, raw)) return false;
    if (!MediaDecoders::decode_dib(raw, out)) return false;
    if (restore_2x && out.width > 0 && out.width <= 540) {
        out = MediaDecoders::upscale_restore(out, out.width * 2, out.height * 2, 0.22f);
    }
    return out.valid();
}

void EncartaDatabase::load_highlights_index() {
    highlight_slides_.clear();
    if (!hilite_m12_.is_open()) return;

    struct SlideDef {
        const char* stream;
        const char* cat;
        const char* title;
        const char* sub;
        const char* wav;
    };
    static constexpr SlideDef kSlides[] = {
        {"title1.dib",   "Showcase",       "Welcome to Microsoft Encarta '95",       "The Complete Multimedia Encyclopedia — featuring authentic 1995 artwork & iconic theme score.", "enctheme.wav"},
        {"cnewcove.dib", "Showcase",       "Encarta '95 Home Screen",                "Explore 26,249 articles, 7,300+ multimedia items, interactive anatomy, movies, and animations.", "intro1.wav"},
        {"chighlig.dib", "Showcase",       "Guided Highlights Tour",                 "Discover the best sights, sounds, animations, and interactive explorations across the disc.", "intro2.wav"},
        {"carticle.dib", "Showcase",       "Rich Illustrated Articles",              "Hyperlinked articles with Subject Watermarks, Outlines, See Also cross-references, and media.", "intro3.wav"},
        {"cmovies.dib",  "Showcase",       "Animations & Motion Video",              "29 Intel Indeo 3.2 videos and 84 MacroMind Director scientific animations decoded natively.", ""},
        {"csightsa.dib", "Showcase",       "Sights & Sounds Gallery",                "24-bit POEM fractal photography, MS-ADPCM music & speeches, and 244 MIDI tracks.", ""},
        {"catlas.dib",   "Showcase",       "Interactive World Atlas",                "Explore countries, capitals, flags, anthems, and regional geography (Milestone 3).", ""},
        {"ctimelin.dib", "Showcase",       "Interactive Historical Timeline",        "Travel across human history from prehistory to the modern era (Milestone 3).", ""},
        {"cinterac.dib", "Showcase",       "InterActivities Labs",                   "Hands-on interactive simulations: Orbit, World Music, Languages, Ellis Island & more (Milestone 5).", ""},
        {"cmindmaz.dib", "Showcase",       "MindMaze Castle Trivia Game",            "Explore castle rooms and answer trivia questions drawn from Encarta (Milestone 4).", ""},
        {"cinterna.dib", "Showcase",       "International & Cultural Perspectives",  "World languages, folk music, architecture, and global heritage.", ""},
        {"nbrowsin.dib", "Tour & Features","Browsing the Encyclopedia",              "Navigate topics effortlessly using Pinpointer, Categories, and History.", ""},
        {"nexplori.dib", "Tour & Features","Exploring Multimedia",                   "Open high-resolution Lightbox plates, play audio, and watch interactive animations.", ""},
        {"nfinding.dib", "Tour & Features","Finding Information Fast",               "Instant prefix Title Search and full-text Body Search across all 26,249 articles.", ""},
        {"nsearchi.dib", "Tour & Features","Filtering by Subject & Media",           "Narrow searches by 9 Subject Categories, 93 Subcategories, or media type.", ""},
        {"nhighlig.dib", "Tour & Features","Feature Highlights",                     "Curated tours through Encarta '95's signature multimedia experiences.", ""},
        {"nencinac.dib", "Tour & Features","Encarta in Action",                      "Bringing history, science, geography, and performing arts to life.", ""},
        {"ncustomi.dib", "Tour & Features","Customizing Your Reading Experience",    "Toggle Parchment & Dark reading themes and 2x Visual Restoration on Windows 11.", ""},
        {"ngethelp.dib", "Tour & Features","Getting Around Encarta '95",             "Keyboard shortcuts: Ctrl+F Pinpointer, Alt+Left/Right History, Space Play/Pause.", ""},
        {"resrchtp.dib", "Research Tips",  "Research Tips & Study Workflow",         "Synthesize facts using Outlines, See Also links, and verified captions.", ""},
        {"rorganiz.dib", "Research Tips",  "Organizing Your Research",               "Group related articles across Physical Science, Life Science, History, and Arts.", ""},
        {"rcopyprt.dib", "Research Tips",  "Citations & Credits",                    "Every photograph, illustration, and audio clip preserves its authentic 1995 credit line.", ""},
        {"rencclas.dib", "Research Tips",  "Encarta in the Classroom",               "Visual demonstrations of physics, biology, aviation, and human anatomy.", ""},
        {"rfurtrea.dib", "Research Tips",  "Further Reading & Bibliography",         "Curated reference bibliographies and cross-disciplinary exploration.", ""},
        {"rhighlig.dib", "Research Tips",  "Research Highlights",                    "Key encyclopedic resources for deep-dive inquiry.", ""},
        {"about.dib",    "Credits",        "About Microsoft Encarta '95",            "Original 1995 edition preserved & remastered natively for modern Windows 11.", "enctheme.wav"},
        {"credits.dib",  "Credits",        "Encarta '95 Production Credits",         "Honoring the original Microsoft Encarta '95 editorial, art, and engineering teams.", "enctheme.wav"}
    };

    for (const auto& s : kSlides) {
        if (hilite_m12_.has_stream(s.stream)) {
            highlight_slides_.push_back({s.stream, s.cat, s.title, s.sub, s.wav});
        }
    }
}

bool EncartaDatabase::load_category_watermark(int cat_num, int subcat_num, ImageBGRA& out) const {
    if (!wtrmark_ne_.is_open()) return false;
    auto bms = wtrmark_ne_.list_by_type(NeResourceReader::kRtBitmap);
    if (bms.empty()) return false;

    static const char* kCatPrefixes[10] = {
        "", "W_PHYS_", "W_LIFE_", "W_GEO_", "W_HIST_", "W_SOC_", "W_REL_", "W_ART_", "W_PERF_", "W_SPRT_"
    };
    const char* pref = (cat_num >= 1 && cat_num <= 9) ? kCatPrefixes[cat_num] : "W_PHYS_";
    std::string exact = std::string(pref) + std::to_string(std::max(1, subcat_num));

    const NeResourceEntry* chosen = nullptr;
    for (const auto& e : bms) {
        std::string u = to_upper_ascii(e.res_name);
        if (u == exact) { chosen = &e; break; }
        if (!chosen && u.rfind(pref, 0) == 0) chosen = &e;
    }
    if (!chosen) {
        // Fallback by index across all 93 watermarks
        chosen = &bms[static_cast<size_t>(std::max(0, cat_num * 9 + subcat_num)) % bms.size()];
    }

    std::vector<uint8_t> raw;
    if (!wtrmark_ne_.read_resource(*chosen, raw)) return false;
    return MediaDecoders::decode_dib(raw, out);
}

bool EncartaDatabase::load_ui_wave(uint16_t res_id, std::vector<uint8_t>& out_wav) const {
    if (!encart95_ne_.is_open()) return false;
    return encart95_ne_.read_resource_by_name("WAVE", res_id, out_wav);
}

bool EncartaDatabase::load_hilite_image(const std::string& name, ImageBGRA& out) const {
    if (!hilite_m12_.is_open()) return false;
    std::vector<uint8_t> raw;
    if (!hilite_m12_.read_stream(name, raw)) return false;
    return MediaDecoders::decode_dib(raw, out);
}

bool EncartaDatabase::load_hilite_audio(const std::string& wav_name, std::vector<uint8_t>& out_wav) const {
    if (!hilite_m12_.is_open() || wav_name.empty()) return false;
    return hilite_m12_.read_stream(wav_name, out_wav);
}

} // namespace encarta
