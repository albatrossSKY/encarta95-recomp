#pragma once

#include "atlas/atlas_engine.h"
#include "core/iso_fs.h"
#include "core/m12_archive.h"
#include "core/media_decoders.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

struct TimelinePeriod {
    uint16_t x_px = 0;   // Exact X coordinate on the 15,840 px panorama (0..15200)
    int32_t year = 0;    // Negative = BC, positive = AD
    std::string label;   // e.g. "15,000,000 BC", "AD 1500", "AD 2000"
};

struct TimelineHotspot {
    Ply2Object geom;
    std::string title;
    uint32_t timeline_ctx_id = 0; // Key into TIMELINE.M12 |CONTEXT (exact hex value)
    std::string tmap_stream;      // Optional historical map stream (e.g. "TMAP013.RLE")
    bool is_map_icon = false;     // True if this hotspot is a dedicated TMAP medallion
    float center_x = 0.0f;
    float center_y = 0.0f;
};

struct TimelineEvent {
    int32_t year = 0;
    bool is_era_divider = false;  // flag == 0 in EVNTCRON.DB
    std::string title;
    int hotspot_idx = -1;         // Matched index in TimelineEngine::hotspots() (-1 if era divider)
    float x_px = 0.0f;            // Panorama X coordinate to pan to
    uint32_t timeline_ctx_id = 0;
};

struct TimelineEssayRun {
    std::wstring text;
    bool is_link = false;
    uint32_t encarta_ctx_id = 0;  // Target article context ID in ENCARTA.M12
};

struct TimelineEssayParagraph {
    std::vector<TimelineEssayRun> runs;
    std::wstring plain_text;
};

struct TimelineArticleLink {
    std::string label;
    uint32_t encarta_ctx_id = 0;
};

struct TimelineEssay {
    uint32_t timeline_ctx_id = 0;
    std::string title;
    std::vector<TimelineEssayParagraph> paragraphs;
    std::vector<TimelineArticleLink> article_links; // Deduplicated TimelineJump targets
    std::vector<std::string> media_rids;            // Attached R-IDs (e.g. "R035995") from TopicHeader
};

// Complete native Interactive Historical Timeline engine backed by ENCYC95/TIMELINE.M12.
class TimelineEngine {
public:
    static constexpr int kStripCount     = 99;
    static constexpr int kStripWidth     = 160;
    static constexpr int kPanoramaWidth  = kStripCount * kStripWidth; // 15,840 px
    static constexpr int kPanoramaHeight = 400;

    bool open(const IsoFilesystem& fs);
    void close();

    bool is_open() const { return open_; }

    const std::vector<TimelinePeriod>& periods() const { return periods_; }
    const std::vector<TimelineHotspot>& hotspots() const { return hotspots_; }
    const std::vector<TimelineEvent>& events() const { return events_; }
    size_t context_count() const { return ctx_to_topic_.size(); }

    // Decode panoramic mural strip `strip_idx` in [0..98] (TC001.RLE..TC099.RLE, 160x400 each)
    bool load_strip(int strip_idx, ImageBGRA& out) const;

    // Decode historical empire map overlay (TMAP000.RLE..TMAP062.RLE)
    bool load_historical_map(const std::string& tmap_stream, ImageBGRA& out, bool restore_2x = true) const;

    // Load full historical essay + TimelineJump Encyclopedia links + attached media R-IDs
    bool load_essay(uint32_t timeline_ctx_id, TimelineEssay& out) const;

    // Hit-test panorama coordinates (x in [0..15840), y in [0..400)) -> hotspot index or -1
    int hit_test_hotspot(float x, float y) const;

    // Piecewise interpolation across TP.DB anchors
    float year_to_x(int32_t year) const;
    int32_t x_to_year(float x) const;
    static std::string format_year(int32_t year);

private:
    bool load_periods();
    bool load_hotspots();
    bool load_events();
    bool load_catalog_and_context();
    bool read_topic_block(uint32_t blk_idx, std::vector<uint8_t>& out_dec, uint32_t& out_first_va) const;

    M12Archive timeline_m12_;
    bool open_ = false;

    std::vector<TimelinePeriod> periods_;
    std::vector<TimelineHotspot> hotspots_;
    std::vector<TimelineEvent> events_;

    std::vector<uint32_t> catalog_tpos_;               // tnum -> tpos
    std::unordered_map<uint32_t, uint32_t> tpos_to_tnum_;
    std::unordered_map<uint32_t, uint32_t> ctx_to_topic_; // timeline_ctx_id -> tnum
};

} // namespace encarta
