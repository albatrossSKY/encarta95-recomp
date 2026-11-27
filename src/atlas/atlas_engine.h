#pragma once

#include "core/iso_fs.h"
#include "core/m12_archive.h"
#include "core/media_decoders.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

struct Ply2Point {
    uint16_t x = 0;
    uint16_t y = 0;
};

// Shared Encarta 95 PLY2 vector hotspot (used by all 342 ATLAS.M12 maps & TIMELINE.M12 TIMESHED.PLY)
struct Ply2Object {
    uint16_t shape_type = 0; // 0 = Rect, 1 = Circle, 2 = Polygon
    uint16_t flags = 0;
    uint16_t id = 0;
    uint16_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    uint16_t cx = 0, cy = 0, radius = 0; // Valid when shape_type == 1
    std::string label;
    std::string data;
    std::vector<Ply2Point> points;       // Valid when shape_type == 2

    bool hit_test(float x, float y) const;
    float area_estimate() const {
        return static_cast<float>(std::max<int>(1, static_cast<int>(x2) - static_cast<int>(x1))) *
               static_cast<float>(std::max<int>(1, static_cast<int>(y2) - static_cast<int>(y1)));
    }
};

struct Ply2File {
    uint32_t width = 0;
    uint32_t height = 0;
    std::string bitmap_name;
    std::vector<Ply2Object> objects;
};

bool parse_ply2(const uint8_t* data, size_t size, Ply2File& out);

struct AtlasMap {
    int index = 0;           // 1-based MAP.DB index (1..342)
    uint16_t level = 3;      // 1 = 3D Globe (35), 2 = Continent/Ocean (22), 3 = Country (169), 4 = State/Region (75), 5 = Metro/City (41)
    uint32_t map_id = 0;     // e.g. 10726 -> T010726A.DI$ / T010726A.PLY
    int parent_idx = 0;      // 1-based parent MAP.DB index (0 = root globe)
    uint16_t scale_miles = 0;
    uint16_t scale_px_w = 0;
    uint16_t scale_px_h = 0;
    int compass_n = 0;       // 1-based Level-1 globe rotation neighbors (N/S/W/E)
    int compass_s = 0;
    int compass_w = 0;
    int compass_e = 0;
    std::string name;
    std::string name_lower;
    std::string stream_stem; // e.g. "T010726A"
};

struct AtlasFeature {
    uint32_t byte_offset = 0; // Exact byte offset in FEATURE.DB (matched by PLY2 data "0^<off>^<zoom>")
    uint16_t type = 0;
    uint32_t map_id = 0;
    int map_idx = 0;          // 1-based MAP.DB index (0 if unmapped)
    uint16_t flags = 0;
    std::string wav_stream;   // e.g. "C0001000.WAV" (GSM 6.10 spoken pronunciation in ATLAS.M12)
    uint32_t context_id = 0;  // Encyclopedia |CONTEXT ID (low nibble forced to 1)
    std::string name;
    std::string name_lower;
};

struct AtlasHotspot {
    Ply2Object geom;
    std::string display_name;
    int feature_idx = -1;     // Index into AtlasEngine::features() (-1 if none)
    int zoom_map_idx = 0;     // 1-based MAP.DB index to zoom into when clicked (0 if none)
    uint32_t context_id = 0;  // Linked Encyclopedia article context ID
    std::string wav_stream;   // Spoken GSM 6.10 pronunciation stream in ATLAS.M12
};

// Complete native Interactive World Atlas engine backed by ENCYC95/ATLAS.M12.
class AtlasEngine {
public:
    bool open(const IsoFilesystem& fs);
    void close();

    bool is_open() const { return open_; }
    size_t map_count() const { return maps_.size(); }
    size_t feature_count() const { return features_.size(); }

    const std::vector<AtlasMap>& maps() const { return maps_; }
    const std::vector<AtlasFeature>& features() const { return features_; }

    // 1-based MAP.DB lookup (1..342)
    const AtlasMap* get_map(int map_idx_1based) const;
    int find_map_by_name(const std::string& name) const;
    int default_globe_map_idx() const { return default_globe_idx_; }

    // Load map imagery (KWAJ .DI$), interactive vector polygons (.PLY), legend, and GSM 6.10 pronunciation audio
    bool load_map_image(int map_idx_1based, ImageBGRA& out, bool restore_2x = true) const;
    bool load_map_hotspots(int map_idx_1based, std::vector<AtlasHotspot>& out_hotspots, int& out_w, int& out_h) const;
    bool load_legend_image(ImageBGRA& out) const;
    bool load_pronunciation_wav(const std::string& wav_stream, std::vector<uint8_t>& out_wav) const;

    // Instant prefix + substring search across all 5,768 Atlas places
    std::vector<size_t> search_features(const std::string& query, size_t max_results = 250) const;

    // Human-readable level label
    static const char* level_label(uint16_t level);

private:
    bool load_map_db();
    bool load_feature_db();

    M12Archive atlas_m12_;
    bool open_ = false;
    int default_globe_idx_ = 1;

    std::vector<AtlasMap> maps_;                      // 0-indexed storage for 1-based indices 1..N
    std::vector<AtlasFeature> features_;
    std::unordered_map<uint32_t, int> map_id_to_idx_; // map_id -> 1-based MAP.DB index
    std::unordered_map<uint32_t, int> feat_by_off_;   // FEATURE.DB byte_offset -> index into features_
};

} // namespace encarta
