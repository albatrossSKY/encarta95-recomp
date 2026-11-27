#pragma once

#include "atlas/atlas_engine.h"
#include "core/iso_fs.h"
#include "core/m12_archive.h"
#include "core/media_decoders.h"
#include "core/ne_resources.h"
#include "recomp/poem_fif.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace encarta {

// ============================================================================
// 1. Orbital Simulation (ORBIT.EXE)
// ============================================================================
struct OrbitAssets {
    std::string instructions;
    std::string challenges;
    std::string caveats;
    bool loaded = false;
};

// ============================================================================
// 2. World Languages (LANG.EXE + LANGBAG.M12) — 60 Languages × 18 Spoken Phrases
// ============================================================================
struct WorldLanguage {
    std::string display_name;       // e.g. "Japanese"
    std::string file_stem;          // e.g. "JAPAN" -> JAPAN.DI$ in LANGBAG.M12
    std::string map_stream;         // e.g. "T051129A.DI$" (optional)
    uint32_t encarta_ctx_id = 0;    // Link to Encarta article (from LANG.EXE)
    std::array<std::string, 18> phrase_wavs{}; // 18 spoken .WAV streams in LANGBAG.M12
};

// ============================================================================
// 3. Ellis Island & Immigration Explorer (ELLIS.EXE + ELLISBAG.M12)
// ============================================================================
struct EllisWhatHotspot {
    std::string ply_tag;    // "flag", "statue", "masses", "sole", "dates"
    std::string title;
    std::string detail_di;  // e.g. "T042233A.DI$"
    std::string wav_stream; // e.g. "T042245A.WAV"
};

struct EllisOriginRegion {
    std::string ply_tag;    // e.g. "italy", "ireland", "russia"
    std::string display_name;
    std::string thumb_dsm;  // e.g. "T042210A.DSM"
    std::string photo_di;   // e.g. "T042210A.DI$"
    std::string info_di;    // e.g. "T042270A.DI$"
};

struct EllisStage {
    std::string ply_tag;    // "leaving", "passage", "first sight", "processing", "medical", "tickets", "newamers"
    std::string title;
    std::string panel_dib;  // e.g. "T042303A.DIB" / "T042304A.DI$"
    std::string photo_di;   // e.g. "T042238A.DI$"
    std::string wav_stream; // e.g. "T042251A.WAV"
    std::string transcript; // Verbatim oral history transcript extracted from ELLIS.EXE CUSTOM!
};

// ============================================================================
// 4. World Music Explorer & Listening Game (WMUSIC.EXE + MUSEBAG.M12 + AUDIO.M12)
// ============================================================================
struct WorldMusicInstrument {
    std::string display_name;   // e.g. "Balalaika", "Sitar", "Steel Drums"
    std::string region_name;    // e.g. "Russia", "India", "Trinidad"
    std::string explore_tag;    // EXPLORE.PLY hotspot tag ("balalaika", "sitar", ...)
    std::string mapo_tag;       // MAPO.PLY game region tag ("russiabalalaika", "indiasitar", ...)
    std::string info_di;        // T042185A.DI$ (instrument description plate)
    std::string solo_di;        // T041921A.DI$ (solo instrument photograph)
    std::string ensemble_di;    // T041923A.DI$ (ensemble photograph)
    std::string solo_wav;       // T041962A.WAV (in MUSEBAG.M12)
    std::string ensemble_wav;   // T046328A.WAV (in AUDIO.M12!)
};

// ============================================================================
// 5. North America Climate & Population (POPCLIM.EXE) — 63 States/Provinces
// ============================================================================
struct PopCensusPoint {
    uint16_t year = 0;
    uint16_t total_k = 0;
    uint16_t urban_k = 0;
    uint16_t rural_k = 0;
    uint16_t male_k = 0;
    uint16_t female_k = 0;
};

struct PopRegion {
    std::string name;
    uint32_t encarta_ctx_id = 0;
    bool is_canada = false;
    std::vector<PopCensusPoint> points;
};

struct ClimCity {
    std::string name;
    int16_t jan_low_f = 0, jan_low_c = 0;
    int16_t jan_high_f = 0, jan_high_c = 0;
    int16_t jul_low_f = 0, jul_low_c = 0;
    int16_t jul_high_f = 0, jul_high_c = 0;
    int16_t ann_mean_f = 0, ann_mean_c = 0;
    int16_t precip_in = 0, precip_mm = 0;
    int16_t snow_in = 0, snow_cm = 0;
    int16_t wet_days = 0;
    int16_t hum_am = 0, hum_pm = 0;
};

struct ClimRegion {
    std::string state_name;
    uint32_t encarta_ctx_id = 0;
    std::vector<ClimCity> cities;
};

// ============================================================================
// 6. Personal Nutrition / Diet Analyzer (DIET.EXE + BIGFOOD.FDB + 10 *.CAT)
// ============================================================================
struct DietFood {
    uint32_t id = 0;
    std::string name;
    std::string name_lower;
    // Exact 25 USDA floats from BIGFOOD.FDB (196-byte records):
    // 0:Weight(g) 1:Calories 2:Protein(g) 3:Fat(g) 4:SatFat(g) 5:UnsatFat(g)
    // 6:Cholesterol(mg) 7:Carbs(g) 8:Fiber(g) 9:VitA(RE) 10:VitC(mg) 11:VitE(mg)
    // 12:Thiamin(mg) 13:Riboflavin(mg) 14:Niacin(mg) 15:VitB6(mg) 16:VitB12(mcg)
    // 17:Folate(mcg) 18:Calcium(mg) 19:Phosphorus(mg) 20:Magnesium(mg)
    // 21:Iron(mg) 22:Zinc(mg) 23:Sodium(mg) 24:Potassium(mg)
    std::array<float, 25> n{};
};

struct DietCategory {
    std::string name;
    std::string cat_file;
    std::vector<uint32_t> food_indices;
};

struct DietNutrientEssay {
    std::string name;
    std::string body;
};

// ============================================================================
// 7. Country Fact Boxes (CFACTBOX.EXE + CFACTDIB.M12) — 40 Nations × 6 Sections
// ============================================================================
struct CountryFactBox {
    std::string name;
    std::string upper_key;
    std::string photo_fsm;          // e.g. "T000562A.FSM" (1:1 fractal country photo!)
    std::vector<std::string> di_streams; // Up to 10 .DI$ flags, maps & fact cards in CFACTDIB.M12
    std::array<uint32_t, 6> section_topic_pos{}; // |TOPIC byte positions for the 6 sections
    std::array<bool, 6> has_section{};
};

// ============================================================================
// 8. Exploring Fractals (WINTREE.EXE + TREEBAG.M12)
// ============================================================================
struct FractalAssets {
    std::string fern_inst, fern_learn;
    std::string mand_inst, unend_inst, unend_learn;
    std::string tree_inst, tree_learn;
    std::string credits;
    std::vector<std::string> fern_streams;  // 3 progressive fern magnification .DI$ plates
    std::vector<std::string> mand_streams;  // 10 progressive Mandelbrot zoom .DI$ plates
    bool loaded = false;
};

// ============================================================================
// Unified Engine for All 8 Encarta '95 InterActivities (Zero Disc Assets in Repo)
// ============================================================================
class InterActivitiesEngine {
public:
    InterActivitiesEngine() = default;
    ~InterActivitiesEngine() = default;

    bool open(const IsoFilesystem& fs, const M12Archive& audio_m12, PoemFifDecoder& poem_decoder);
    void close();
    bool is_open() const { return open_; }

    // 1. Orbital Simulation (ORBIT.EXE)
    bool ensure_orbit();
    const OrbitAssets& orbit() const { return orbit_; }
    bool load_orbit_backdrop(ImageBGRA& out, bool restore_2x = false) const;

    // 2. World Languages (LANG.EXE + LANGBAG.M12)
    bool ensure_languages();
    const std::vector<WorldLanguage>& languages() const { return languages_; }
    static const std::array<const char*, 18>& language_phrase_labels();
    bool load_language_card(const std::string& file_stem, ImageBGRA& out, bool restore_2x = false) const;
    bool load_language_wav(const std::string& wav_stream, std::vector<uint8_t>& out_wav) const;

    // 3. Ellis Island (ELLIS.EXE + ELLISBAG.M12)
    bool ensure_ellis();
    const std::vector<EllisWhatHotspot>& ellis_what_hotspots() const { return ellis_what_; }
    const std::vector<EllisOriginRegion>& ellis_origins() const { return ellis_origins_; }
    const std::vector<EllisStage>& ellis_stages() const { return ellis_stages_; }
    const Ply2File& ellis_what_ply() const { return ellis_what_ply_; }
    const Ply2File& ellis_pointof_ply() const { return ellis_pointof_ply_; }
    const Ply2File& ellis_immexp_ply() const { return ellis_immexp_ply_; }
    bool load_ellis_image(const std::string& stream, ImageBGRA& out, bool restore_2x = false) const;
    bool load_ellis_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const;

    // 4. World Music (WMUSIC.EXE + MUSEBAG.M12 + AUDIO.M12)
    bool ensure_world_music();
    const std::vector<WorldMusicInstrument>& music_instruments() const { return music_insts_; }
    const Ply2File& music_explore_ply() const { return music_explore_ply_; }
    const Ply2File& music_mapo_ply() const { return music_mapo_ply_; }
    const std::string& music_explore_help() const { return music_explore_help_; }
    const std::string& music_game_help() const { return music_game_help_; }
    bool load_music_image(const std::string& stream, ImageBGRA& out, bool restore_2x = false) const;
    bool load_music_solo_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const;
    bool load_music_ensemble_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const;

    // 5. Climate & Population (POPCLIM.EXE)
    bool ensure_popclim();
    const std::vector<PopRegion>& pop_regions() const { return pop_regions_; }
    const std::vector<ClimRegion>& clim_regions() const { return clim_regions_; }
    const std::string& popclim_usa_notes() const { return usa_notes_; }
    const std::string& popclim_can_notes() const { return can_notes_; }
    bool load_popclim_map(bool climate_map, ImageBGRA& out, bool restore_2x = false) const;

    // 6. Personal Nutrition / Diet Analyzer (DIET.EXE + BIGFOOD.FDB + *.CAT)
    bool ensure_diet();
    const std::vector<DietFood>& diet_foods() const { return diet_foods_; }
    const std::vector<DietCategory>& diet_categories() const { return diet_cats_; }
    const std::vector<DietNutrientEssay>& diet_essays() const { return diet_essays_; }
    static const std::array<const char*, 25>& diet_nutrient_names();
    static const std::array<const char*, 25>& diet_nutrient_units();
    // Authentic 1989 NRC Recommended Dietary Allowances for age_group (0..6), female, activity (0=Light,1=Mod,2=Heavy)
    static std::array<float, 25> compute_nrc_rda(int age_group, bool female, int activity);

    // 7. Country Fact Boxes (CFACTBOX.EXE + CFACTDIB.M12)
    bool ensure_country_factbox();
    const std::vector<CountryFactBox>& countries() const { return countries_; }
    static const std::array<const char*, 6>& country_section_names();
    bool load_country_section_text(size_t country_idx, int section_idx, std::vector<std::string>& out_paragraphs) const;
    bool load_country_image(const std::string& stream, ImageBGRA& out, bool restore_2x = false) const;

    // 8. Exploring Fractals (WINTREE.EXE + TREEBAG.M12)
    bool ensure_fractals();
    const FractalAssets& fractals() const { return fractals_; }
    bool load_fractal_plate(const std::string& stream, ImageBGRA& out, bool restore_2x = false) const;

private:
    static bool read_ne_custom_text(const NeResourceReader& ne, const std::string& res_name, std::string& out);
    static bool read_ne_custom_bytes(const NeResourceReader& ne, const std::string& res_name, std::vector<uint8_t>& out);
    static bool read_ne_bitmap_by_name(const NeResourceReader& ne, const std::string& name, ImageBGRA& out, bool restore_2x);

    const IsoFilesystem* fs_ = nullptr;
    const M12Archive* audio_m12_ = nullptr;
    PoemFifDecoder* poem_ = nullptr;
    bool open_ = false;

    // 1. Orbit
    NeResourceReader orbit_ne_;
    OrbitAssets orbit_;

    // 2. World Languages
    M12Archive lang_bag_;
    bool lang_loaded_ = false;
    std::vector<WorldLanguage> languages_;

    // 3. Ellis Island
    M12Archive ellis_bag_;
    bool ellis_loaded_ = false;
    std::vector<EllisWhatHotspot> ellis_what_;
    std::vector<EllisOriginRegion> ellis_origins_;
    std::vector<EllisStage> ellis_stages_;
    Ply2File ellis_what_ply_, ellis_pointof_ply_, ellis_immexp_ply_;

    // 4. World Music
    M12Archive muse_bag_;
    bool music_loaded_ = false;
    std::vector<WorldMusicInstrument> music_insts_;
    Ply2File music_explore_ply_, music_mapo_ply_;
    std::string music_explore_help_, music_game_help_;

    // 5. PopClim
    NeResourceReader popclim_ne_;
    bool popclim_loaded_ = false;
    std::vector<PopRegion> pop_regions_;
    std::vector<ClimRegion> clim_regions_;
    std::string usa_notes_, can_notes_;

    // 6. Diet
    bool diet_loaded_ = false;
    std::vector<DietFood> diet_foods_;
    std::vector<DietCategory> diet_cats_;
    std::vector<DietNutrientEssay> diet_essays_;

    // 7. Country Fact Boxes
    M12Archive cfact_m12_;
    bool cfact_loaded_ = false;
    std::vector<CountryFactBox> countries_;

    // 8. Fractals
    M12Archive tree_bag_;
    FractalAssets fractals_;
};

} // namespace encarta
