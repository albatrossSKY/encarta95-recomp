#pragma once

#include "atlas/atlas_engine.h"
#include "core/iso_fs.h"
#include "core/m12_archive.h"
#include "core/media_decoders.h"
#include "core/ne_resources.h"
#include "dict/dictionary_engine.h"
#include "interact/interactivities_engine.h"
#include "media/avi_indeo3.h"
#include "media/mmm_player.h"
#include "mindmaze/mindmaze_engine.h"
#include "recomp/poem_fif.h"
#include "timeline/timeline_engine.h"

#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

enum class MediaKind {
    Unknown,
    Image,        // Photo (.FIF/.FSM), Illustration/Map/Chart (.DI$/.DS$/.DIB/.RLE/.SHG)
    Audio,        // Spoken audio / Music (.WAV MS-ADPCM / PCM)
    Midi,         // MIDI track (.MID)
    Video,        // Indeo 3.2 AVI movie (.AVI)
    Animation,    // MacroMind Director (.MMM)
    Chart,        // Timeline / Chart / Table
    InterActivity // Interactive applet
};

enum class MediaFilter {
    All = 0,
    Images,
    Audio,
    Animations,
    Charts,
    InterActivities
};

struct MvFontDesc {
    uint8_t attr = 0;
    uint8_t face_index = 0;
    uint16_t style_id = 0;       // Encarta style ID (26=body, 27=link, 28=headword, 31=H1, 32=H2, 33=Title)
    std::wstring face_name;
    int32_t height_px = 13;
    int32_t weight = 400;
    bool italic = false;
    bool underline = false;
    uint32_t fg_rgb = 0x000000;
    bool is_symbol_font = false; // MS Reference 1/2 or Symbol
};

struct CategoryGroup {
    std::string grp_name;    // e.g. "CAT1.GRP" or "SUBCAT1_2.GRP"
    std::string title;       // e.g. "Physical Science & Technology"
    int cat_num = 0;         // 1..9
    int subcat_num = 0;      // 0 for top-level, 1..N for subcat
    uint32_t item_count = 0;
    uint32_t min_topic = 0;
    uint32_t max_topic = 0;
    uint32_t group_type = 0; // 1 = range, 2 = bitmap
    std::vector<uint8_t> bitmap;

    bool contains(uint32_t topic_id) const {
        if (group_type == 1) {
            return topic_id >= min_topic && topic_id <= max_topic;
        }
        if (group_type == 2) {
            size_t byte_idx = topic_id >> 3;
            if (byte_idx >= bitmap.size()) return false;
            return ((bitmap[byte_idx] >> (topic_id & 7)) & 1) != 0;
        }
        return false;
    }
};

struct ArticleSummary {
    uint32_t topic_id = 0;
    uint32_t topic_pos = 0;
    std::string title;
    std::string title_lower;
    uint8_t primary_cat = 0;    // 1..9
    uint8_t primary_subcat = 0; // 1..15
    uint32_t seealso_offset = 0;
};

struct MediaRef {
    std::string r_id;           // e.g. "R014993"
    std::string asset_stem;     // e.g. "T014993B" or "T045950A"
    std::string title;          // e.g. "Letter \"A\""
    std::string caption;        // Full caption from MEDIA.M12 |TOPIC
    std::string credit;         // Credit line (e.g. "Dorling Kindersley")
    MediaKind kind = MediaKind::Image;
    std::string source_archive; // Image/thumb archive ("MEDIA.M12", "ENCARTA.M12", or "ISO")
    std::string stream_name;    // Primary image/thumb stream name
    std::string thumb_stream;   // Small thumbnail stream (e.g. ".FSM" or ".DS$")
    std::string audio_archive;  // Playable audio/MIDI/video source ("AUDIO.M12" or "ISO")
    std::string audio_stream;   // Playable audio/MIDI/video stream or ISO path
    bool is_fractal = false;
    bool is_shg = false;
    uint32_t media_topic_pos = 0;
};

struct TextRun {
    std::wstring text;
    int font_id = 0;
    bool is_link = false;
    uint32_t link_context_id = 0;
    uint32_t link_topic_id = 0xFFFFFFFFu;
    bool is_line_break = false;
    bool is_tab = false;
};

struct ArticleParagraph {
    bool is_heading = false;
    bool is_title = false;
    int heading_level = 0;      // 1 = major section, 2 = subsection
    std::vector<TextRun> runs;
    std::vector<MediaRef> embedded_media;
    std::wstring plain_text;
};

struct OutlineItem {
    std::wstring heading;
    size_t paragraph_index = 0;
    int level = 1;
};

struct SeeAlsoItem {
    std::string title;
    uint32_t context_id = 0;
    uint32_t topic_id = 0xFFFFFFFFu;
};

struct ArticleContent {
    uint32_t topic_id = 0;
    uint32_t context_id = 0;
    std::string title;
    std::wstring wtitle;
    uint8_t primary_cat = 0;
    uint8_t primary_subcat = 0;
    std::string category_name;
    std::vector<ArticleParagraph> paragraphs;
    std::vector<OutlineItem> outline;
    std::vector<MediaRef> media;
    std::vector<SeeAlsoItem> see_also;
};

struct GalleryEntry {
    std::string r_id;
    std::string asset_stem;
    std::string title;
    std::string type_code;      // "PHO", "ILL", "MAP", "SIO", "AUN", "VID", etc.
    MediaKind kind = MediaKind::Image;
    uint32_t media_topic_pos = 0;
    uint32_t article_topic_id = 0xFFFFFFFFu;
    std::string article_title;
};

struct AnatomyPlate {
    std::string r_id;
    std::string dib_stream;
    std::string title;
    std::string caption;
    std::string credit;
    uint32_t article_topic_id = 0xFFFFFFFFu;
    ShgHotspot hotspot{};
};

struct AnatomySystem {
    std::string name;
    std::string shg_stream;
    std::string article_title;
    uint32_t article_topic_id = 0xFFFFFFFFu;
    int image_w = 0;
    int image_h = 0;
    std::vector<AnatomyPlate> plates;
};

struct HighlightSlide {
    std::string stream_name;
    std::string category;
    std::string title;
    std::string subtitle;
    std::string paired_wav;
};

// Complete Microsoft Encarta 95 Database Engine backed directly by disk01.iso.
class EncartaDatabase {
public:
    EncartaDatabase() = default;
    ~EncartaDatabase();

    bool open(const std::filesystem::path& iso_or_dir);
    void close();

    bool is_open() const { return open_; }
    const std::string& last_error() const { return last_error_; }
    const std::string& poem_last_error() const { return poem_decoder_.last_error(); }
    const IsoFilesystem& fs() const { return fs_; }

    // Articles & Pinpointer Search
    size_t article_count() const { return articles_.size(); }
    const ArticleSummary* get_summary(uint32_t topic_id) const;
    uint32_t resolve_context_id(uint32_t context_id) const;
    uint32_t find_article_by_title(const std::string& title) const;

    // Instant title/category/media-filtered Pinpointer search across all 26,249 articles
    std::vector<uint32_t> search_pinpointer(
        const std::string& query,
        const std::string& category_grp = "",
        MediaFilter media_filter = MediaFilter::All,
        size_t max_results = 400) const;

    // Fast body full-text search (scans topics matching optional category filter)
    std::vector<uint32_t> search_full_text(
        const std::string& query,
        const std::string& category_grp = "",
        size_t max_results = 100) const;

    // Category hierarchy & filters
    const std::vector<CategoryGroup>& top_categories() const { return top_categories_; }
    const std::vector<CategoryGroup>& subcategories(int cat_num) const;
    const CategoryGroup* find_group(const std::string& grp_name) const;

    // Full article loading
    bool load_article(uint32_t topic_id, ArticleContent& out) const;
    const std::vector<MvFontDesc>& fonts() const { return fonts_; }
    // MSREF1/MSREF2 TrueType images (empty on Windows, where they are registered with GDI)
    const std::vector<std::vector<uint8_t>>& private_fonts() const { return private_fonts_; }

    // Media Gallery browsing & decoding
    const std::vector<GalleryEntry>& gallery_entries() const { return gallery_; }
    std::vector<size_t> search_gallery(const std::string& query, MediaKind filter_kind = MediaKind::Unknown, size_t max_results = 300) const;
    bool resolve_media_ref(const std::string& r_id, const std::string& fallback_title, char kind_hint, MediaRef& out) const;
    bool load_media_caption(MediaRef& ref) const;

    // Image decoding (uses 1:1 POEMWINC.DLL for .FIF/.FSM with 1x/2x/3x fractal super-resolution!)
    bool load_media_image(const MediaRef& ref, ImageBGRA& out, bool prefer_thumb = false, int fractal_scale = 2, bool restore_dib = true) const;

    // Audio / MIDI / Video / Animation loading
    bool load_media_audio(const MediaRef& ref, std::vector<uint8_t>& out_bytes, bool& is_midi) const;
    bool load_video_bytes(const MediaRef& ref, std::vector<uint8_t>& out_avi) const;
    bool load_animation_bytes(const MediaRef& ref, std::vector<uint8_t>& out_mmm, std::vector<uint8_t>& out_wav) const;
    const Indeo3Tables& indeo3_tables() const { return indeo3_tables_; }

    // Interactive Human Anatomy (ENCYC95/ANATOMY.M12)
    const std::vector<AnatomySystem>& anatomy_systems() const { return anatomy_systems_; }
    bool load_anatomy_system_image(size_t sys_idx, ImageBGRA& out, std::vector<ShgHotspot>& hotspots, bool restore_2x = false) const;
    bool load_anatomy_plate_image(const std::string& dib_stream, ImageBGRA& out, bool restore_2x = false) const;

    // 1995 Highlights / Guided Tour & Iconic Theme Music (ENCYC95/HILITE.M12)
    const std::vector<HighlightSlide>& highlight_slides() const { return highlight_slides_; }
    bool load_hilite_image(const std::string& name, ImageBGRA& out) const;
    bool load_hilite_audio(const std::string& wav_name, std::vector<uint8_t>& out_wav) const;

    // Milestone 3: Interactive World Atlas (ATLAS.M12) & Historical Timeline (TIMELINE.M12)
    const AtlasEngine& atlas() const { return atlas_; }
    const TimelineEngine& timeline() const { return timeline_; }

    // Milestone 4: MindMaze Castle Trivia Adventure (MM95.EXE, MINDMAZE.DB/IDX, MM95BAG.M12)
    const MindMazeEngine& mindmaze() const { return mindmaze_; }

    // Milestone 5: American Heritage Dictionary/Thesaurus & All 8 InterActivities
    DictionaryEngine& dictionary() const { return dictionary_; }
    InterActivitiesEngine& interactivities() const { return interactivities_; }

    // Authentic Encarta 95 resources (WTRMARK.DLL watermarks, ENCART95.EXE UI sounds)
    bool load_category_watermark(int cat_num, int subcat_num, ImageBGRA& out) const;
    bool load_ui_wave(uint16_t res_id, std::vector<uint8_t>& out_wav) const;

    // Helper: Windows-1252 -> UTF-16 wstring
    static std::wstring cp1252_to_wide(const std::string& s);
    static std::string to_lower_ascii(const std::string& s);

private:
    bool load_fonts();
    bool load_categories_and_groups();
    bool load_catalog_and_titles();
    bool load_context_map();
    bool load_encart95_dat();
    bool load_media_indexes();
    void load_anatomy_index();
    void load_highlights_index();
    void load_private_ttf_fonts();

    // Cached 4KB |TOPIC block decompression
    bool read_topic_block(const M12Archive& arch, const M12StreamInfo& topic_info, uint32_t blk_idx, std::vector<uint8_t>& out_dec, uint32_t& out_first_va) const;
    void parse_mv2_paragraph(const uint8_t* p1, size_t p1_len, const uint8_t* p2, size_t p2_len, ArticleParagraph& out_para, bool is_title_para) const;

    IsoFilesystem fs_;
    M12Archive encarta_m12_;
    M12Archive media_m12_;
    M12Archive audio_m12_;
    M12Archive biblio_m12_;
    M12Archive hilite_m12_;
    M12Archive anatomy_m12_;
    NeResourceReader wtrmark_ne_;
    NeResourceReader encart95_ne_;
    mutable PoemFifDecoder poem_decoder_;
    Indeo3Tables indeo3_tables_;

    bool open_ = false;
    std::string last_error_;

    // Encyclopedia index data
    std::vector<MvFontDesc> fonts_;
    std::vector<ArticleSummary> articles_;
    std::unordered_map<uint32_t, uint32_t> tpos_to_topic_;
    std::unordered_map<uint32_t, uint32_t> context_to_topic_;

    std::vector<CategoryGroup> top_categories_;
    std::vector<std::vector<CategoryGroup>> subcats_by_cat_; // 1..9
    std::unordered_map<std::string, CategoryGroup> media_groups_;

    // Media resolution indexes
    struct RIdMapping {
        std::string asset_stem;
        uint32_t media_topic_pos = 0;
        std::string article_title;
        uint32_t article_ctx_id = 0;
    };
    std::unordered_map<std::string, RIdMapping> rid_map_;
    std::vector<GalleryEntry> gallery_;

    // Milestone 2: Interactive Anatomy & Highlights
    std::vector<AnatomySystem> anatomy_systems_;
    std::vector<HighlightSlide> highlight_slides_;

    // Milestone 3, 4 & 5: World Atlas, Historical Timeline, MindMaze, Dictionary & InterActivities
    AtlasEngine atlas_;
    TimelineEngine timeline_;
    MindMazeEngine mindmaze_;
    mutable DictionaryEngine dictionary_;
    mutable InterActivitiesEngine interactivities_;

    // Strings & SeeAlso
    std::vector<uint8_t> enc95f_str_;
    std::vector<uint8_t> seealso_dat_;

    // Private font handles registered via AddFontMemResourceEx
    std::vector<void*> private_font_handles_;
    std::vector<std::vector<uint8_t>> private_fonts_;

    // Small LRU cache for decompressed |TOPIC blocks
    struct CachedBlock {
        uint64_t key = 0; // (archive_tag << 32) | blk_idx
        uint32_t first_va = 0;
        std::vector<uint8_t> data;
    };
    mutable std::mutex cache_mutex_;
    mutable std::list<CachedBlock> block_cache_;
    mutable std::unordered_map<uint64_t, std::list<CachedBlock>::iterator> block_cache_map_;
};

} // namespace encarta
