#include "atlas/atlas_engine.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trim_nul_and_space(const uint8_t* p, size_t len) {
    size_t actual = 0;
    while (actual < len && p[actual] != 0) ++actual;
    std::string s(reinterpret_cast<const char*>(p), actual);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    if (start > 0) s.erase(0, start);
    return s;
}

std::string clean_ply_label(const std::string& raw) {
    std::string s = raw;
    // Strip internal Encarta PLY2 authoring tags like " - label", " - cold", " - COLD", " - hot"
    static const char* kSuffixes[] = {
        " - label", " - cold", " - hot", " - map", "-label", "-cold"
    };
    std::string low = to_lower_ascii(s);
    for (const char* suf : kSuffixes) {
        size_t slen = std::strlen(suf);
        if (low.size() > slen && low.compare(low.size() - slen, slen, suf) == 0) {
            s.resize(s.size() - slen);
            low.resize(low.size() - slen);
        }
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

} // namespace

bool Ply2Object::hit_test(float x, float y) const {
    if (shape_type == 0) {
        return x >= static_cast<float>(x1) && x <= static_cast<float>(x2) &&
               y >= static_cast<float>(y1) && y <= static_cast<float>(y2);
    }
    if (shape_type == 1) {
        float dx = x - static_cast<float>(cx);
        float dy = y - static_cast<float>(cy);
        float r = std::max<float>(static_cast<float>(radius), 5.5f);
        return (dx * dx + dy * dy) <= (r * r);
    }
    if (shape_type == 2 && points.size() >= 3) {
        if (x < static_cast<float>(x1) - 1.0f || x > static_cast<float>(x2) + 1.0f ||
            y < static_cast<float>(y1) - 1.0f || y > static_cast<float>(y2) + 1.0f) {
            return false;
        }
        bool inside = false;
        size_t n = points.size();
        for (size_t i = 0, j = n - 1; i < n; j = i++) {
            float xi = static_cast<float>(points[i].x);
            float yi = static_cast<float>(points[i].y);
            float xj = static_cast<float>(points[j].x);
            float yj = static_cast<float>(points[j].y);
            bool intersect = ((yi > y) != (yj > y)) &&
                             (x < (xj - xi) * (y - yi) / ((yj - yi) + 1e-6f) + xi);
            if (intersect) inside = !inside;
        }
        return inside;
    }
    return false;
}

bool parse_ply2(const uint8_t* data, size_t size, Ply2File& out) {
    out = {};
    if (!data || size < 46 || std::memcmp(data, "PLY2", 4) != 0) return false;

    uint16_t n_obj = rd_u16(data + 8);
    out.width = rd_u32(data + 12);
    out.height = rd_u32(data + 16);
    uint16_t bmp_name_len = rd_u16(data + 34);

    size_t pos = 46;
    if (pos + bmp_name_len > size) return false;
    out.bitmap_name = trim_nul_and_space(data + pos, bmp_name_len);
    pos += bmp_name_len;

    out.objects.reserve(n_obj);
    for (uint16_t i = 0; i < n_obj; ++i) {
        if (pos + 16 > size) break;
        Ply2Object obj;
        obj.shape_type = rd_u16(data + pos);
        obj.flags      = rd_u16(data + pos + 2);
        obj.id         = rd_u16(data + pos + 4);
        obj.x1         = rd_u16(data + pos + 6);
        obj.y1         = rd_u16(data + pos + 8);
        obj.x2         = rd_u16(data + pos + 10);
        obj.y2         = rd_u16(data + pos + 12);
        uint16_t llen  = rd_u16(data + pos + 14);
        pos += 16;

        if (pos + llen + 2 > size) break;
        obj.label = trim_nul_and_space(data + pos, llen);
        pos += llen;

        uint16_t dlen = rd_u16(data + pos);
        pos += 2;
        if (pos + dlen > size) break;
        obj.data = trim_nul_and_space(data + pos, dlen);
        pos += dlen;

        if (obj.shape_type == 1) {
            if (pos + 6 > size) break;
            obj.cx     = rd_u16(data + pos);
            obj.cy     = rd_u16(data + pos + 2);
            obj.radius = rd_u16(data + pos + 4);
            pos += 6;
            if (obj.x1 == 0 && obj.x2 == 0 && obj.radius > 0) {
                obj.x1 = (obj.cx > obj.radius) ? static_cast<uint16_t>(obj.cx - obj.radius) : 0;
                obj.y1 = (obj.cy > obj.radius) ? static_cast<uint16_t>(obj.cy - obj.radius) : 0;
                obj.x2 = static_cast<uint16_t>(obj.cx + obj.radius);
                obj.y2 = static_cast<uint16_t>(obj.cy + obj.radius);
            }
        } else if (obj.shape_type == 2) {
            if (pos + 2 > size) break;
            uint16_t npts = rd_u16(data + pos);
            pos += 2;
            if (pos + static_cast<size_t>(npts) * 4 > size) break;
            obj.points.reserve(npts);
            uint16_t minx = 0xFFFF, miny = 0xFFFF, maxx = 0, maxy = 0;
            for (uint16_t k = 0; k < npts; ++k) {
                uint16_t px = rd_u16(data + pos + k * 4);
                uint16_t py = rd_u16(data + pos + k * 4 + 2);
                obj.points.push_back({px, py});
                minx = std::min(minx, px);
                miny = std::min(miny, py);
                maxx = std::max(maxx, px);
                maxy = std::max(maxy, py);
            }
            pos += static_cast<size_t>(npts) * 4;
            if (npts > 0 && obj.x2 <= obj.x1) {
                obj.x1 = minx;
                obj.y1 = miny;
                obj.x2 = maxx;
                obj.y2 = maxy;
            }
        }

        out.objects.push_back(std::move(obj));
    }
    return !out.objects.empty();
}

bool AtlasEngine::open(const IsoFilesystem& fs) {
    close();
    if (!atlas_m12_.open(fs, "ENCYC95/ATLAS.M12")) {
        return false;
    }
    if (!load_map_db()) {
        close();
        return false;
    }
    load_feature_db();
    open_ = true;
    return true;
}

void AtlasEngine::close() {
    atlas_m12_.close();
    maps_.clear();
    features_.clear();
    map_id_to_idx_.clear();
    feat_by_off_.clear();
    default_globe_idx_ = 1;
    open_ = false;
}

bool AtlasEngine::load_map_db() {
    std::vector<uint8_t> buf;
    if (!atlas_m12_.read_stream("MAP.DB", buf) || buf.size() < 2) return false;

    uint16_t count = rd_u16(buf.data());
    maps_.clear();
    maps_.reserve(count);
    map_id_to_idx_.clear();
    map_id_to_idx_.reserve(count * 2);

    size_t pos = 2;
    int first_globe = 0;
    for (int idx = 1; idx <= static_cast<int>(count); ++idx) {
        if (pos + 24 > buf.size()) break;
        const uint8_t* r = buf.data() + pos;
        AtlasMap m;
        m.index       = idx;
        m.level       = rd_u16(r + 0);
        m.map_id      = rd_u32(r + 2);
        m.parent_idx  = rd_u16(r + 6);
        m.scale_miles = rd_u16(r + 8);
        m.scale_px_w  = rd_u16(r + 10);
        m.scale_px_h  = rd_u16(r + 12);
        m.compass_n   = rd_u16(r + 14);
        m.compass_s   = rd_u16(r + 16);
        m.compass_w   = rd_u16(r + 18);
        m.compass_e   = rd_u16(r + 20);
        uint16_t nlen = rd_u16(r + 22);
        pos += 24;

        if (pos + nlen > buf.size()) break;
        m.name = trim_nul_and_space(buf.data() + pos, nlen);
        m.name_lower = to_lower_ascii(m.name);
        pos += nlen;

        char stem[32];
        std::snprintf(stem, sizeof(stem), "T%06uA", m.map_id);
        m.stream_stem = stem;
        if (!atlas_m12_.has_stream(m.stream_stem + ".DI$")) {
            // Fallback probe for alternate letter suffix if ever used
            for (char ch = 'B'; ch <= 'Z'; ++ch) {
                std::snprintf(stem, sizeof(stem), "T%06u%c", m.map_id, ch);
                if (atlas_m12_.has_stream(std::string(stem) + ".DI$")) {
                    m.stream_stem = stem;
                    break;
                }
            }
        }

        if (m.level == 1) {
            if (first_globe == 0) first_globe = idx;
            if (m.name_lower == "north america") {
                default_globe_idx_ = idx;
            }
        }

        map_id_to_idx_[m.map_id] = idx;
        maps_.push_back(std::move(m));
    }

    if (default_globe_idx_ == 1 && first_globe != 0) {
        default_globe_idx_ = first_globe;
    }
    return !maps_.empty();
}

bool AtlasEngine::load_feature_db() {
    std::vector<uint8_t> buf;
    if (!atlas_m12_.read_stream("FEATURE.DB", buf) || buf.size() < 2) return false;

    uint16_t count = rd_u16(buf.data());
    features_.clear();
    features_.reserve(count);
    feat_by_off_.clear();
    feat_by_off_.reserve(count * 2);

    size_t pos = 2;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 17 > buf.size()) break;
        AtlasFeature f;
        f.byte_offset = static_cast<uint32_t>(pos);
        f.type        = rd_u16(buf.data() + pos);
        f.map_id      = rd_u32(buf.data() + pos + 2);
        f.flags       = rd_u16(buf.data() + pos + 6);

        std::string audio_tag = trim_nul_and_space(buf.data() + pos + 8, 9);
        pos += 17;

        if (audio_tag.size() >= 2 && (audio_tag[0] == 'a' || audio_tag[0] == 'A')) {
            std::string cand = "C" + audio_tag.substr(1) + ".WAV";
            if (atlas_m12_.has_stream(cand)) {
                f.wav_stream = std::move(cand);
            }
        }

        if (pos + 2 > buf.size()) break;
        uint16_t ctx_len = rd_u16(buf.data() + pos);
        pos += 2;
        if (pos + ctx_len + 2 > buf.size()) break;
        std::string ctx_hex = trim_nul_and_space(buf.data() + pos, ctx_len);
        pos += ctx_len;
        if (!ctx_hex.empty()) {
            uint32_t raw_ctx = static_cast<uint32_t>(std::strtoul(ctx_hex.c_str(), nullptr, 16));
            if (raw_ctx != 0) f.context_id = raw_ctx | 1u;
        }

        uint16_t name_len = rd_u16(buf.data() + pos);
        pos += 2;
        if (pos + name_len > buf.size()) break;
        f.name = trim_nul_and_space(buf.data() + pos, name_len);
        f.name_lower = to_lower_ascii(f.name);
        pos += name_len;

        auto mit = map_id_to_idx_.find(f.map_id);
        if (mit != map_id_to_idx_.end()) {
            f.map_idx = mit->second;
        }

        int feat_idx = static_cast<int>(features_.size());
        feat_by_off_[f.byte_offset] = feat_idx;
        features_.push_back(std::move(f));
    }
    return !features_.empty();
}

const AtlasMap* AtlasEngine::get_map(int map_idx_1based) const {
    if (map_idx_1based < 1 || map_idx_1based > static_cast<int>(maps_.size())) {
        return nullptr;
    }
    return &maps_[static_cast<size_t>(map_idx_1based - 1)];
}

int AtlasEngine::find_map_by_name(const std::string& name) const {
    std::string q = to_lower_ascii(name);
    if (q.empty()) return 0;
    // Exact match first (prefer higher detail non-globe if duplicate, or globe if explicitly asked)
    int best_exact = 0;
    int best_sub = 0;
    for (const auto& m : maps_) {
        if (m.name_lower == q) {
            if (best_exact == 0 || m.level > maps_[best_exact - 1].level) {
                best_exact = m.index;
            }
        } else if (best_sub == 0 && m.name_lower.find(q) != std::string::npos) {
            best_sub = m.index;
        }
    }
    return best_exact != 0 ? best_exact : best_sub;
}

bool AtlasEngine::load_map_image(int map_idx_1based, ImageBGRA& out, bool restore_2x) const {
    const AtlasMap* m = get_map(map_idx_1based);
    if (!m) return false;

    std::vector<uint8_t> raw;
    if (!atlas_m12_.read_stream(m->stream_stem + ".DI$", raw)) {
        return false;
    }
    ImageBGRA native_img;
    if (!MediaDecoders::decode_dib(raw, native_img) || !native_img.valid()) {
        return false;
    }
    if (restore_2x) {
        out = MediaDecoders::upscale_restore(native_img, native_img.width * 2, native_img.height * 2, 0.30f);
    } else {
        out = std::move(native_img);
    }
    return out.valid();
}

bool AtlasEngine::load_map_hotspots(int map_idx_1based, std::vector<AtlasHotspot>& out_hotspots, int& out_w, int& out_h) const {
    out_hotspots.clear();
    out_w = 418;
    out_h = 328;
    const AtlasMap* m = get_map(map_idx_1based);
    if (!m) return false;

    std::vector<uint8_t> raw;
    if (!atlas_m12_.read_stream(m->stream_stem + ".PLY", raw)) {
        return false;
    }
    Ply2File ply;
    if (!parse_ply2(raw.data(), raw.size(), ply)) {
        return false;
    }
    if (ply.width > 0) out_w = static_cast<int>(ply.width);
    if (ply.height > 0) out_h = static_cast<int>(ply.height);

    out_hotspots.reserve(ply.objects.size());
    for (auto& obj : ply.objects) {
        AtlasHotspot hs;
        hs.geom = std::move(obj);
        hs.display_name = clean_ply_label(hs.geom.label);

        const std::string& d = hs.geom.data;
        if (!d.empty()) {
            auto c1 = d.find('^');
            if (c1 != std::string::npos) {
                auto c2 = d.find('^', c1 + 1);
                std::string s_off = (c2 != std::string::npos) ? d.substr(c1 + 1, c2 - c1 - 1) : d.substr(c1 + 1);
                std::string s_zoom = (c2 != std::string::npos) ? d.substr(c2 + 1) : "";
                uint32_t feat_off = static_cast<uint32_t>(std::strtoul(s_off.c_str(), nullptr, 10));
                int zoom_idx = s_zoom.empty() ? 0 : std::atoi(s_zoom.c_str());

                if (zoom_idx >= 1 && zoom_idx <= static_cast<int>(maps_.size())) {
                    hs.zoom_map_idx = zoom_idx;
                }
                auto fit = feat_by_off_.find(feat_off);
                if (fit != feat_by_off_.end()) {
                    hs.feature_idx = fit->second;
                    const auto& f = features_[static_cast<size_t>(hs.feature_idx)];
                    if (!f.name.empty()) hs.display_name = f.name;
                    hs.context_id = f.context_id;
                    hs.wav_stream = f.wav_stream;
                }
            } else {
                // Direct 1-based MAP.DB zoom target index (e.g. "50" = Honduras)
                bool all_digits = true;
                for (char ch : d) {
                    if (!std::isdigit(static_cast<unsigned char>(ch))) {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    int zoom_idx = std::atoi(d.c_str());
                    if (zoom_idx >= 1 && zoom_idx <= static_cast<int>(maps_.size())) {
                        hs.zoom_map_idx = zoom_idx;
                        const AtlasMap* zm = get_map(zoom_idx);
                        if (zm) {
                            if (hs.display_name.empty()) hs.display_name = zm->name;
                            // Opportunistically attach pronunciation & encyclopedia link from matching feature
                            for (size_t fi = 0; fi < features_.size(); ++fi) {
                                if (features_[fi].name_lower == zm->name_lower) {
                                    hs.feature_idx = static_cast<int>(fi);
                                    hs.context_id = features_[fi].context_id;
                                    hs.wav_stream = features_[fi].wav_stream;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        if (hs.display_name.empty() && hs.zoom_map_idx == 0 && hs.feature_idx < 0) {
            continue;
        }
        out_hotspots.push_back(std::move(hs));
    }

    // Sort smallest bounding area first so small cities/islands take hit-test priority over countries/oceans
    std::stable_sort(out_hotspots.begin(), out_hotspots.end(),
        [](const AtlasHotspot& a, const AtlasHotspot& b) {
            return a.geom.area_estimate() < b.geom.area_estimate();
        });
    return true;
}

bool AtlasEngine::load_legend_image(ImageBGRA& out) const {
    std::vector<uint8_t> raw;
    if (!atlas_m12_.read_stream("LEGEND.DIB", raw)) return false;
    return MediaDecoders::decode_dib(raw, out);
}

bool AtlasEngine::load_pronunciation_wav(const std::string& wav_stream, std::vector<uint8_t>& out_wav) const {
    if (wav_stream.empty()) return false;
    return atlas_m12_.read_stream(wav_stream, out_wav);
}

std::vector<size_t> AtlasEngine::search_features(const std::string& query, size_t max_results) const {
    std::string q = to_lower_ascii(query);
    while (!q.empty() && q.front() == ' ') q.erase(q.begin());
    while (!q.empty() && q.back() == ' ') q.pop_back();

    std::vector<size_t> prefix_hits;
    std::vector<size_t> substr_hits;
    prefix_hits.reserve(std::min<size_t>(max_results, 256));

    for (size_t i = 0; i < features_.size(); ++i) {
        const auto& f = features_[i];
        if (f.name.empty()) continue;
        if (q.empty()) {
            // Default listing: prioritize spoken places & mapped landmarks cleanly
            prefix_hits.push_back(i);
            if (prefix_hits.size() >= max_results) break;
        } else {
            auto pos = f.name_lower.find(q);
            if (pos == 0) {
                prefix_hits.push_back(i);
            } else if (pos != std::string::npos && substr_hits.size() < max_results) {
                substr_hits.push_back(i);
            }
        }
    }

    if (prefix_hits.size() > max_results) {
        prefix_hits.resize(max_results);
    } else if (prefix_hits.size() < max_results && !substr_hits.empty()) {
        size_t need = max_results - prefix_hits.size();
        for (size_t i = 0; i < std::min(need, substr_hits.size()); ++i) {
            prefix_hits.push_back(substr_hits[i]);
        }
    }
    return prefix_hits;
}

const char* AtlasEngine::level_label(uint16_t level) {
    switch (level) {
        case 1: return "3D Globe";
        case 2: return "Continent / Ocean";
        case 3: return "Country / Region";
        case 4: return "State / Province";
        case 5: return "City / Metro Area";
        default: return "Map";
    }
}

} // namespace encarta
