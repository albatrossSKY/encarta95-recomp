#include "interact/interactivities_engine.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_map>

namespace encarta {

namespace {

uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
int16_t rd_i16(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16(p));
}
uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}
float rd_f32(const uint8_t* p) {
    float v = 0.0f;
    std::memcpy(&v, p, sizeof(float));
    return v;
}

std::string to_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string clean_custom_text(const std::vector<uint8_t>& raw) {
    std::string s;
    s.reserve(raw.size());
    for (uint8_t b : raw) {
        if (b == 0) break;
        if (b == '\r') continue;
        s.push_back(static_cast<char>(b));
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

bool decode_m12_dib_stream(const M12Archive& bag, const std::string& name, ImageBGRA& out, bool restore_2x) {
    if (!bag.is_open() || name.empty()) return false;
    std::vector<uint8_t> raw;
    if (!bag.read_stream(name, raw)) return false;
    ImageBGRA img;
    if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;
    if (restore_2x) {
        out = MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.25f);
    } else {
        out = std::move(img);
    }
    return out.valid();
}

std::string read_cstr_bounded(const uint8_t* p, size_t max_len) {
    size_t n = 0;
    while (n < max_len && p[n] != 0) ++n;
    return std::string(reinterpret_cast<const char*>(p), n);
}

// Parse contiguous null-separated printable ASCII tokens from a byte range in a Win16 EXE.
std::vector<std::string> scan_ascii_tokens(const uint8_t* data, size_t start, size_t end, size_t min_len = 2) {
    std::vector<std::string> out;
    size_t p = start;
    while (p < end) {
        while (p < end && !(data[p] >= 32 && data[p] < 127)) ++p;
        size_t s0 = p;
        while (p < end && data[p] >= 32 && data[p] < 127) ++p;
        if (p - s0 >= min_len) {
            out.emplace_back(reinterpret_cast<const char*>(data + s0), p - s0);
        }
    }
    return out;
}

bool looks_like_t_stream(const std::string& s) {
    if (s.size() < 8) return false;
    if ((s[0] != 'T' && s[0] != 't') || s[1] != '0') return false;
    for (int i = 2; i <= 6; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    return std::isalpha(static_cast<unsigned char>(s[7])) != 0;
}

} // namespace

bool InterActivitiesEngine::read_ne_custom_bytes(const NeResourceReader& ne, const std::string& res_name, std::vector<uint8_t>& out) {
    std::string target = to_upper(res_name);
    for (const auto& e : ne.list_by_type_name("CUSTOM")) {
        if (to_upper(e.res_name) == target) {
            return ne.read_resource(e, out);
        }
    }
    return false;
}

bool InterActivitiesEngine::read_ne_custom_text(const NeResourceReader& ne, const std::string& res_name, std::string& out) {
    std::vector<uint8_t> raw;
    if (!read_ne_custom_bytes(ne, res_name, raw)) return false;
    out = clean_custom_text(raw);
    return !out.empty();
}

bool InterActivitiesEngine::read_ne_bitmap_by_name(const NeResourceReader& ne, const std::string& name, ImageBGRA& out, bool restore_2x) {
    std::string target = to_upper(name);
    for (const auto& e : ne.list_by_type(NeResourceReader::kRtBitmap)) {
        if (to_upper(e.res_name) == target) {
            std::vector<uint8_t> raw;
            if (!ne.read_resource(e, raw)) return false;
            ImageBGRA img;
            if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;
            out = restore_2x ? MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.25f) : std::move(img);
            return out.valid();
        }
    }
    return false;
}

bool InterActivitiesEngine::open(const IsoFilesystem& fs, const M12Archive& audio_m12, PoemFifDecoder& poem_decoder) {
    close();
    fs_ = &fs;
    audio_m12_ = &audio_m12;
    poem_ = &poem_decoder;
    open_ = fs.exists("ENCYC95/MM/INTERACT/ORBIT.EXE") ||
            fs.exists("ENCYC95/MM/INTERACT/LANGBAG.M12");
    return open_;
}

void InterActivitiesEngine::close() {
    open_ = false;
    orbit_ne_.close();
    orbit_ = {};
    lang_bag_.close();
    lang_loaded_ = false;
    languages_.clear();
    ellis_bag_.close();
    ellis_loaded_ = false;
    ellis_what_.clear();
    ellis_origins_.clear();
    ellis_stages_.clear();
    muse_bag_.close();
    music_loaded_ = false;
    music_insts_.clear();
    popclim_ne_.close();
    popclim_loaded_ = false;
    pop_regions_.clear();
    clim_regions_.clear();
    diet_loaded_ = false;
    diet_foods_.clear();
    diet_cats_.clear();
    diet_essays_.clear();
    cfact_m12_.close();
    cfact_loaded_ = false;
    countries_.clear();
    tree_bag_.close();
    fractals_ = {};
}

// ============================================================================
// 1. Orbital Simulation (ORBIT.EXE)
// ============================================================================

bool InterActivitiesEngine::ensure_orbit() {
    if (orbit_.loaded) return true;
    if (!fs_) return false;
    if (!orbit_ne_.open(*fs_, "ENCYC95/MM/INTERACT/ORBIT.EXE")) return false;
    read_ne_custom_text(orbit_ne_, "INSTRUCT", orbit_.instructions);
    read_ne_custom_text(orbit_ne_, "CHALLENG", orbit_.challenges);
    read_ne_custom_text(orbit_ne_, "CAVEATS",  orbit_.caveats);
    orbit_.loaded = true;
    return true;
}

bool InterActivitiesEngine::load_orbit_backdrop(ImageBGRA& out, bool restore_2x) const {
    if (!orbit_ne_.is_open()) return false;
    std::vector<uint8_t> raw;
    if (!orbit_ne_.read_resource_by_id(NeResourceReader::kRtBitmap, 105, raw)) return false;
    ImageBGRA img;
    if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;
    out = restore_2x ? MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.25f) : std::move(img);
    return out.valid();
}

// ============================================================================
// 2. World Languages (LANG.EXE + LANGBAG.M12)
// ============================================================================

const std::array<const char*, 18>& InterActivitiesEngine::language_phrase_labels() {
    static const std::array<const char*, 18> kLabels = {
        "Greeting", "My Name Is...", "Language", "Thanks", "Goodbye",
        "Proverb", "Yes", "No",
        "One (1)", "Two (2)", "Three (3)", "Four (4)", "Five (5)",
        "Six (6)", "Seven (7)", "Eight (8)", "Nine (9)", "Ten (10)"
    };
    return kLabels;
}

bool InterActivitiesEngine::ensure_languages() {
    if (lang_loaded_) return true;
    if (!fs_) return false;
    if (!lang_bag_.open(*fs_, "ENCYC95/MM/INTERACT/LANGBAG.M12")) return false;

    std::vector<uint8_t> exe;
    NeResourceReader lang_ne;
    if (!fs_->read_file("ENCYC95/MM/INTERACT/LANG.EXE", exe)) return false;
    lang_ne.open(*fs_, "ENCYC95/MM/INTERACT/LANG.EXE");

    // 1. Extract the 60 language stems & Encarta article IDs from LANG.EXE ("Albanian", "35924", ...)
    const char* needle = "35924";
    auto it = std::search(exe.begin(), exe.end(), needle, needle + 5);
    if (it == exe.end()) return false;
    size_t stem_pos = static_cast<size_t>(it - exe.begin());
    stem_pos = (stem_pos > 24) ? stem_pos - 24 : 0;
    auto stem_toks = scan_ascii_tokens(exe.data(), stem_pos, std::min(exe.size(), stem_pos + 2400), 2);
    // Advance to "Albanian"
    size_t s_start = 0;
    while (s_start < stem_toks.size() && stem_toks[s_start] != "Albanian") ++s_start;

    std::vector<std::pair<std::string, uint32_t>> stem_pairs;
    for (size_t i = s_start; i + 1 < stem_toks.size() && stem_pairs.size() < 60; i += 2) {
        if (!std::isdigit(static_cast<unsigned char>(stem_toks[i + 1][0]))) break;
        uint32_t ctx = static_cast<uint32_t>(std::strtoul(stem_toks[i + 1].c_str(), nullptr, 10));
        stem_pairs.push_back({to_upper(stem_toks[i]), ctx});
    }

    // 2. Read all 60 exact English display names directly from LANG.EXE NE RT_STRING IDs 62100..62159!
    std::vector<std::string> disp_names(60);
    for (uint16_t i = 0; i < 60; ++i) {
        std::string s;
        if (lang_ne.read_string(static_cast<uint16_t>(62100 + i), s)) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
            disp_names[i] = s;
        }
    }

    // 3. Extract the 60 × 18 = 1,080 spoken WAV stream IDs right before stem_pos in LANG.EXE!
    // Look for "T054058A" (start of the 1,080-entry WAV block in DGROUP)
    const char* wneedle = "T054058A";
    auto wit = std::search(exe.begin(), exe.end(), wneedle, wneedle + 8);
    std::vector<std::string> all_t_ids;
    if (wit != exe.end()) {
        size_t wp = static_cast<size_t>(wit - exe.begin());
        auto toks = scan_ascii_tokens(exe.data(), wp, std::min(exe.size(), stem_pos), 8);
        for (const auto& t : toks) {
            if (t.size() == 8 && looks_like_t_stream(t)) {
                all_t_ids.push_back(to_upper(t));
            }
        }
    }

    languages_.clear();
    for (size_t i = 0; i < stem_pairs.size(); ++i) {
        WorldLanguage wl;
        wl.file_stem = stem_pairs[i].first;
        wl.encarta_ctx_id = stem_pairs[i].second;
        wl.display_name = (i < disp_names.size()) ? disp_names[i] : stem_pairs[i].first;
        for (size_t p = 0; p < 18; ++p) {
            size_t idx = i * 18 + p;
            if (idx < all_t_ids.size()) {
                std::string cand = all_t_ids[idx] + ".WAV";
                if (lang_bag_.has_stream(cand)) {
                    wl.phrase_wavs[p] = cand;
                }
            }
        }
        // Optional map/callout DI$ sits right after the 1,080 WAVs
        size_t map_idx = 60 * 18 + i;
        if (map_idx < all_t_ids.size()) {
            std::string mcand = all_t_ids[map_idx] + ".DI$";
            if (lang_bag_.has_stream(mcand)) wl.map_stream = mcand;
        }
        languages_.push_back(std::move(wl));
    }

    lang_loaded_ = !languages_.empty();
    return lang_loaded_;
}

bool InterActivitiesEngine::load_language_card(const std::string& file_stem, ImageBGRA& out, bool restore_2x) const {
    return decode_m12_dib_stream(lang_bag_, file_stem + ".DI$", out, restore_2x);
}

bool InterActivitiesEngine::load_language_wav(const std::string& wav_stream, std::vector<uint8_t>& out_wav) const {
    return lang_bag_.is_open() && !wav_stream.empty() && lang_bag_.read_stream(wav_stream, out_wav);
}

// ============================================================================
// 3. Ellis Island & Immigration Explorer (ELLIS.EXE + ELLISBAG.M12)
// ============================================================================

bool InterActivitiesEngine::ensure_ellis() {
    if (ellis_loaded_) return true;
    if (!fs_) return false;
    if (!ellis_bag_.open(*fs_, "ENCYC95/MM/INTERACT/ELLISBAG.M12")) return false;

    std::vector<uint8_t> exe;
    NeResourceReader ellis_ne;
    if (!fs_->read_file("ENCYC95/MM/INTERACT/ELLIS.EXE", exe)) return false;
    ellis_ne.open(*fs_, "ENCYC95/MM/INTERACT/ELLIS.EXE");

    // Parse all 3 authentic PLY2 interactive hotspot maps!
    auto load_ply = [&](const char* nm, Ply2File& dst) {
        std::vector<uint8_t> b;
        if (ellis_bag_.read_stream(nm, b)) parse_ply2(b.data(), b.size(), dst);
    };
    load_ply("WHATIS.PLY",  ellis_what_ply_);
    load_ply("POINTOF.PLY", ellis_pointof_ply_);
    load_ply("IMMEXP.PLY",  ellis_immexp_ply_);

    // 1. Parse "What is Ellis Island?" 5 clickable hotspots dynamically from ELLIS.EXE
    const char* wmark = "T042234A.DI$";
    auto wit = std::search(exe.begin(), exe.end(), wmark, wmark + 12);
    if (wit != exe.end()) {
        size_t p = static_cast<size_t>(wit - exe.begin());
        auto toks = scan_ascii_tokens(exe.data(), p, std::min(exe.size(), p + 1800), 3);
        const std::unordered_map<std::string, std::string> nice_what = {
            {"flag",   "Pursuit of Happiness"},
            {"statue", "Statue of Liberty"},
            {"masses", "The Huddled Masses"},
            {"sole",   "A Sole Gateway"},
            {"dates",  "1892-1954 Timeline"}
        };
        const std::unordered_map<std::string, std::string> nice_origin = {
            {"portugal", "Portugal"}, {"italy", "Italy"}, {"russia", "Russia"},
            {"aust/hung", "Austria-Hungary"}, {"germany", "Germany"}, {"england", "England"},
            {"ireland", "Ireland"}, {"sweden", "Sweden"}, {"greece", "Greece"},
            {"norway", "Norway"}, {"scotland", "Scotland"}, {"westindies", "West Indies"},
            {"poland", "Poland"}, {"france", "France"}, {"denmark", "Denmark"},
            {"romania", "Romania"}, {"netherlands", "Netherlands"}, {"spain", "Spain"},
            {"finland", "Finland"}, {"czech", "Czechoslovakia"}, {"belgium", "Belgium"},
            {"yugosla", "Yugoslavia"}, {"ottoman", "Ottoman Empire"}
        };

        // First 5 triples: (detail.di$, tag, wav)
        size_t i = 0;
        while (i + 2 < toks.size() && ellis_what_.size() < 5) {
            if (toks[i].ends_with(".DI$") && toks[i + 2].ends_with(".WAV")) {
                EllisWhatHotspot h;
                h.detail_di  = toks[i];
                h.ply_tag    = to_lower(toks[i + 1]);
                h.wav_stream = toks[i + 2];
                auto nit = nice_what.find(h.ply_tag);
                h.title = (nit != nice_what.end()) ? nit->second : h.ply_tag;
                ellis_what_.push_back(std::move(h));
                i += 3;
            } else {
                ++i;
            }
        }
        // Following origin records: (thumb.dsm, photo.di$, info.di$, tag)
        while (i + 3 < toks.size()) {
            if (toks[i].ends_with(".DSM") && toks[i + 1].ends_with(".DI$") && toks[i + 2].ends_with(".DI$")) {
                EllisOriginRegion r;
                r.thumb_dsm = toks[i];
                r.photo_di  = toks[i + 1];
                r.info_di   = toks[i + 2];
                std::string tag = to_lower(toks[i + 3]);
                // Handle "aust/hung" which splits on '/' if scanned by alphanumeric — reconstruct cleanly
                if (tag == "aust" && i + 4 < toks.size() && to_lower(toks[i + 4]) == "hung") {
                    tag = "aust/hung";
                    ++i;
                }
                r.ply_tag = tag;
                auto nit = nice_origin.find(tag);
                r.display_name = (nit != nice_origin.end()) ? nit->second : tag;
                ellis_origins_.push_back(std::move(r));
                i += 4;
            } else if (toks[i] == "leaving") {
                break;
            } else {
                ++i;
            }
        }
    }

    // 2. Parse 7 "Immigrant Experience" stages + authentic oral history transcripts from ELLIS.EXE!
    const char* smark = "T042303A.DIB";
    auto sit = std::search(exe.begin(), exe.end(), smark, smark + 12);
    struct StageMeta { const char* tag; const char* title; const char* trans; };
    const StageMeta kStages[7] = {
        {"leaving",     "1. Leaving Home",        "LVTRANS"},
        {"passage",     "2. The Ocean Passage",   "PSTRANS"},
        {"first sight", "3. First Sight of Land", "ARTRANS"},
        {"processing",  "4. Tagging & Registry",  "TGTRANS"},
        {"medical",     "5. Medical Inspection",  "MDTRANS"},
        {"tickets",     "6. Railroad & Onward",   "TKTRANS"},
        {"newamers",    "7. New Americans",       "NATRANS"}
    };
    if (sit != exe.end()) {
        size_t sp = static_cast<size_t>(sit - exe.begin());
        auto stoks = scan_ascii_tokens(exe.data(), sp, std::min(exe.size(), sp + 600), 4);
        size_t ti = 0;
        for (int s = 0; s < 7; ++s) {
            EllisStage st;
            st.ply_tag = kStages[s].tag;
            st.title   = kStages[s].title;
            // Find next (panel, photo, wav, TRANS) tuple
            while (ti + 3 < stoks.size()) {
                if (stoks[ti + 2].ends_with(".WAV")) {
                    st.panel_dib  = stoks[ti];
                    st.photo_di   = stoks[ti + 1];
                    st.wav_stream = stoks[ti + 2];
                    ti += 4;
                    break;
                }
                ++ti;
            }
            read_ne_custom_text(ellis_ne, kStages[s].trans, st.transcript);
            ellis_stages_.push_back(std::move(st));
        }
    }

    ellis_loaded_ = !ellis_what_.empty() && !ellis_stages_.empty();
    return ellis_loaded_;
}

bool InterActivitiesEngine::load_ellis_image(const std::string& stream, ImageBGRA& out, bool restore_2x) const {
    return decode_m12_dib_stream(ellis_bag_, stream, out, restore_2x);
}

bool InterActivitiesEngine::load_ellis_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const {
    return ellis_bag_.is_open() && !stream.empty() && ellis_bag_.read_stream(stream, out_wav);
}

// ============================================================================
// 4. World Music Explorer & Listening Game (WMUSIC.EXE + MUSEBAG.M12 + AUDIO.M12)
// ============================================================================

bool InterActivitiesEngine::ensure_world_music() {
    if (music_loaded_) return true;
    if (!fs_) return false;
    if (!muse_bag_.open(*fs_, "ENCYC95/MM/INTERACT/MUSEBAG.M12")) return false;

    std::vector<uint8_t> exe;
    NeResourceReader wm_ne;
    if (!fs_->read_file("ENCYC95/MM/INTERACT/WMUSIC.EXE", exe)) return false;
    wm_ne.open(*fs_, "ENCYC95/MM/INTERACT/WMUSIC.EXE");
    read_ne_custom_text(wm_ne, "EXPLORE", music_explore_help_);
    read_ne_custom_text(wm_ne, "GAME",    music_game_help_);

    std::vector<uint8_t> b1, b2;
    if (muse_bag_.read_stream("EXPLORE.PLY", b1)) parse_ply2(b1.data(), b1.size(), music_explore_ply_);
    if (muse_bag_.read_stream("MAPO.PLY", b2))    parse_ply2(b2.data(), b2.size(), music_mapo_ply_);

    // Dynamically extract all 20 instruments right from WMUSIC.EXE starting at T042185A.DI$!
    const char* mark = "T042185A.DI$";
    auto it = std::search(exe.begin(), exe.end(), mark, mark + 12);
    if (it == exe.end()) return false;
    size_t p0 = static_cast<size_t>(it - exe.begin());
    // Preceding ensemble photo for Veracruz Harp / Balalaika sits right before p0 (`T041941A.DI$`)
    auto toks = scan_ascii_tokens(exe.data(), (p0 > 24 ? p0 - 24 : 0), std::min(exe.size(), p0 + 2000), 2);

    const std::unordered_map<std::string, std::pair<std::string, std::string>> nice_names = {
        {"balalaika",     {"Balalaika",      "Russia"}},
        {"banjo",         {"Banjo",          "Appalachia, USA"}},
        {"bonang",        {"Bonang",         "Java, Indonesia"}},
        {"cello",         {"Cello",          "Southern Europe"}},
        {"congas",        {"Conga Drums",    "Dominican Republic"}},
        {"didjeridu",     {"Didjeridu",      "Australia"}},
        {"guitar",        {"Blues Guitar",   "Chicago, USA"}},
        {"harpsichord",   {"Harpsichord",    "Northern Europe"}},
        {"hurdygurdy",    {"Hurdy-Gurdy",    "France"}},
        {"khean",         {"Khaen",          "Thailand / Laos"}},
        {"kora",          {"Kora",           "The Gambia"}},
        {"mbira",         {"Mbira",          "Zimbabwe"}},
        {"ney",           {"Ney Flute",      "Turkey"}},
        {"odaiko",        {"Odaiko Drum",    "Japan"}},
        {"panpipes",      {"Panpipes",       "Bolivia / Andes"}},
        {"sax",           {"Jazz Saxophone", "New York, USA"}},
        {"sitar",         {"Sitar",          "India"}},
        {"steeldrums",    {"Steel Drums",    "Trinidad & Tobago"}},
        {"ud",            {"Oud (Ud)",       "Egypt / Middle East"}},
        {"veracruz harp", {"Veracruz Harp",  "Veracruz, Mexico"}}
    };

    music_insts_.clear();
    std::string prev_ens = "T041941A.DI$";
    for (size_t i = 0; i + 5 < toks.size() && music_insts_.size() < 20; ++i) {
        if (toks[i].rfind("T042", 0) == 0 && toks[i].ends_with(".DI$") &&
            toks[i + 1].ends_with(".DI$") &&
            toks[i + 2].ends_with(".WAV") &&
            toks[i + 3].ends_with(".WAV")) {
            WorldMusicInstrument inst;
            inst.info_di      = toks[i];
            inst.solo_di      = toks[i + 1];
            inst.solo_wav     = toks[i + 2];
            inst.ensemble_wav = toks[i + 3];
            inst.mapo_tag     = to_lower(toks[i + 4]);
            inst.explore_tag  = to_lower(toks[i + 5]);
            if (inst.explore_tag == "veracruz" && i + 6 < toks.size() && to_lower(toks[i + 6]) == "harp") {
                inst.explore_tag = "veracruz harp";
                inst.ensemble_di = prev_ens;
            } else if (i + 6 < toks.size() && toks[i + 6].ends_with(".DI$")) {
                inst.ensemble_di = toks[i + 6];
            } else {
                inst.ensemble_di = prev_ens;
            }
            auto nit = nice_names.find(inst.explore_tag);
            if (nit != nice_names.end()) {
                inst.display_name = nit->second.first;
                inst.region_name  = nit->second.second;
            } else {
                inst.display_name = inst.explore_tag;
                inst.region_name  = inst.mapo_tag;
            }
            music_insts_.push_back(std::move(inst));
            i += 5;
        }
    }

    music_loaded_ = !music_insts_.empty();
    return music_loaded_;
}

bool InterActivitiesEngine::load_music_image(const std::string& stream, ImageBGRA& out, bool restore_2x) const {
    return decode_m12_dib_stream(muse_bag_, stream, out, restore_2x);
}

bool InterActivitiesEngine::load_music_solo_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const {
    return muse_bag_.is_open() && !stream.empty() && muse_bag_.read_stream(stream, out_wav);
}

bool InterActivitiesEngine::load_music_ensemble_wav(const std::string& stream, std::vector<uint8_t>& out_wav) const {
    if (audio_m12_ && audio_m12_->is_open() && !stream.empty() && audio_m12_->read_stream(stream, out_wav)) {
        return true;
    }
    return muse_bag_.is_open() && !stream.empty() && muse_bag_.read_stream(stream, out_wav);
}

// ============================================================================
// 5. North America Climate & Population (POPCLIM.EXE)
// ============================================================================

bool InterActivitiesEngine::ensure_popclim() {
    if (popclim_loaded_) return true;
    if (!fs_) return false;
    if (!popclim_ne_.open(*fs_, "ENCYC95/MM/INTERACT/POPCLIM.EXE")) return false;

    read_ne_custom_text(popclim_ne_, "USANOTES", usa_notes_);
    read_ne_custom_text(popclim_ne_, "CANNOTES", can_notes_);

    // 1. Parse POPDATA (63 regions × 258 bytes: char name[26], u32 ctx, 19 × (year, total, urban, rural, male, female))
    std::vector<uint8_t> pop;
    if (read_ne_custom_bytes(popclim_ne_, "POPDATA", pop)) {
        constexpr size_t kPopStride = 258;
        for (size_t off = 0; off + kPopStride <= pop.size(); off += kPopStride) {
            std::string nm = read_cstr_bounded(pop.data() + off, 26);
            if (nm.empty()) break;
            PopRegion reg;
            reg.name = nm;
            reg.encarta_ctx_id = rd_u32(pop.data() + off + 26);
            for (int k = 0; k < 19; ++k) {
                const uint8_t* p = pop.data() + off + 30 + k * 12;
                uint16_t yr = rd_u16(p + 0);
                if (yr < 1700 || yr > 2050) continue;
                PopCensusPoint pt;
                pt.year     = yr;
                pt.total_k  = rd_u16(p + 2);
                pt.urban_k  = rd_u16(p + 4);
                pt.rural_k  = rd_u16(p + 6);
                pt.male_k   = rd_u16(p + 8);
                pt.female_k = rd_u16(p + 10);
                reg.points.push_back(pt);
            }
            reg.is_canada = (!reg.points.empty() && (reg.points[0].year % 10 == 1));
            pop_regions_.push_back(std::move(reg));
        }
    }

    // 2. Parse CLIMDATA (63 regions × 146 bytes: char state[26], u32 ctx, 2 × (char city[24], 17 × i16))
    std::vector<uint8_t> clim;
    if (read_ne_custom_bytes(popclim_ne_, "CLIMDATA", clim)) {
        constexpr size_t kClimStride = 146;
        for (size_t off = 0; off + kClimStride <= clim.size(); off += kClimStride) {
            std::string nm = read_cstr_bounded(clim.data() + off, 26);
            if (nm.empty()) break;
            ClimRegion cr;
            cr.state_name = nm;
            cr.encarta_ctx_id = rd_u32(clim.data() + off + 26);
            for (int c = 0; c < 2; ++c) {
                const uint8_t* cp = clim.data() + off + 30 + c * 58;
                std::string cname = read_cstr_bounded(cp, 24);
                if (cname.empty()) continue;
                const uint8_t* v = cp + 24;
                ClimCity city;
                city.name       = cname;
                city.jan_low_f  = rd_i16(v + 0);  city.jan_low_c  = rd_i16(v + 2);
                city.jan_high_f = rd_i16(v + 4);  city.jan_high_c = rd_i16(v + 6);
                city.jul_low_f  = rd_i16(v + 8);  city.jul_low_c  = rd_i16(v + 10);
                city.jul_high_f = rd_i16(v + 12); city.jul_high_c = rd_i16(v + 14);
                city.ann_mean_f = rd_i16(v + 16); city.ann_mean_c = rd_i16(v + 18);
                city.precip_in  = rd_i16(v + 20); city.precip_mm  = rd_i16(v + 22);
                city.snow_in    = rd_i16(v + 24); city.snow_cm    = rd_i16(v + 26);
                city.wet_days   = rd_i16(v + 28);
                city.hum_am     = rd_i16(v + 30); city.hum_pm     = rd_i16(v + 32);
                cr.cities.push_back(std::move(city));
            }
            clim_regions_.push_back(std::move(cr));
        }
    }

    popclim_loaded_ = !pop_regions_.empty() && !clim_regions_.empty();
    return popclim_loaded_;
}

bool InterActivitiesEngine::load_popclim_map(bool climate_map, ImageBGRA& out, bool restore_2x) const {
    return read_ne_bitmap_by_name(popclim_ne_, climate_map ? "DIB_BITMAP2" : "DIB_BITMAP", out, restore_2x);
}

// ============================================================================
// 6. Personal Nutrition / Diet Analyzer (DIET.EXE + BIGFOOD.FDB + 10 *.CAT)
// ============================================================================

const std::array<const char*, 25>& InterActivitiesEngine::diet_nutrient_names() {
    static const std::array<const char*, 25> kNames = {
        "Serving Weight", "Energy (Calories)", "Protein", "Total Fat", "Saturated Fat",
        "Unsaturated Fat", "Cholesterol", "Carbohydrate", "Dietary Fiber",
        "Vitamin A", "Vitamin C", "Vitamin E", "Thiamin (B1)", "Riboflavin (B2)",
        "Niacin (B3)", "Vitamin B6", "Vitamin B12", "Folate",
        "Calcium", "Phosphorus", "Magnesium", "Iron", "Zinc", "Sodium", "Potassium"
    };
    return kNames;
}

const std::array<const char*, 25>& InterActivitiesEngine::diet_nutrient_units() {
    static const std::array<const char*, 25> kUnits = {
        "g", "kcal", "g", "g", "g",
        "g", "mg", "g", "g",
        "RE", "mg", "mg", "mg", "mg",
        "mg", "mg", "mcg", "mcg",
        "mg", "mg", "mg", "mg", "mg", "mg", "mg"
    };
    return kUnits;
}

std::array<float, 25> InterActivitiesEngine::compute_nrc_rda(int age_group, bool female, int activity) {
    // Authentic 1989 National Research Council Recommended Dietary Allowances (10th Ed.)
    // age_group: 0=4-6, 1=7-10, 2=11-14, 3=15-18, 4=19-24, 5=25-50, 6=51+
    static const float kKcalM[7] = {1800, 2000, 2500, 3000, 2900, 2900, 2300};
    static const float kKcalF[7] = {1800, 2000, 2200, 2200, 2200, 2200, 1900};
    static const float kProtM[7] = {24, 28, 45, 59, 58, 63, 63};
    static const float kProtF[7] = {24, 28, 46, 44, 46, 50, 50};
    int ag = std::clamp(age_group, 0, 6);
    float act_mult = (activity == 0) ? 0.90f : ((activity == 2) ? 1.18f : 1.00f);
    float kcal = (female ? kKcalF[ag] : kKcalM[ag]) * act_mult;
    float prot = female ? kProtF[ag] : kProtM[ag];

    std::array<float, 25> rda{};
    rda[0]  = 0.0f;
    rda[1]  = kcal;
    rda[2]  = prot;
    rda[3]  = kcal * 0.30f / 9.0f;       // <=30% calories from fat
    rda[4]  = kcal * 0.10f / 9.0f;       // <=10% sat fat
    rda[5]  = kcal * 0.20f / 9.0f;
    rda[6]  = 300.0f;                     // Cholesterol ceiling (mg)
    rda[7]  = kcal * 0.55f / 4.0f;       // ~55% carbs
    rda[8]  = (ag <= 1) ? 15.0f : 25.0f; // Fiber (g)
    rda[9]  = (ag == 0) ? 500.0f : ((ag == 1) ? 700.0f : (female ? 800.0f : 1000.0f)); // Vit A (RE)
    rda[10] = (ag <= 1) ? 45.0f : ((ag == 2) ? 50.0f : 60.0f);                         // Vit C (mg)
    rda[11] = (ag <= 1) ? 7.0f : (female ? 8.0f : 10.0f);                              // Vit E (mg)
    rda[12] = (ag <= 1) ? 1.0f : (female ? 1.1f : 1.5f);                               // Thiamin
    rda[13] = (ag <= 1) ? 1.2f : (female ? 1.3f : 1.7f);                               // Riboflavin
    rda[14] = (ag <= 1) ? 13.0f : (female ? 15.0f : 19.0f);                            // Niacin
    rda[15] = (ag <= 1) ? 1.4f : (female ? 1.6f : 2.0f);                               // Vit B6
    rda[16] = (ag == 0) ? 1.0f : ((ag == 1) ? 1.4f : 2.0f);                            // Vit B12
    rda[17] = (ag == 0) ? 75.0f : ((ag == 1) ? 100.0f : (female ? 180.0f : 200.0f));   // Folate
    rda[18] = (ag >= 2 && ag <= 4) ? 1200.0f : 800.0f;                                 // Calcium
    rda[19] = (ag >= 2 && ag <= 4) ? 1200.0f : 800.0f;                                 // Phosphorus
    rda[20] = (ag == 0) ? 120.0f : ((ag == 1) ? 170.0f : (female ? 280.0f : 350.0f));  // Magnesium
    rda[21] = (ag <= 1) ? 10.0f : ((female && ag <= 5) ? 15.0f : 10.0f);               // Iron
    rda[22] = (ag <= 1) ? 10.0f : (female ? 12.0f : 15.0f);                            // Zinc
    rda[23] = 2400.0f;                                                                 // Sodium ceiling
    rda[24] = (ag <= 1) ? 1600.0f : 2000.0f;                                           // Potassium
    return rda;
}

bool InterActivitiesEngine::ensure_diet() {
    if (diet_loaded_) return true;
    if (!fs_) return false;

    std::vector<uint8_t> fdb;
    if (!fs_->read_file("ENCYC95/MM/INTERACT/BIGFOOD.FDB", fdb)) return false;

    constexpr size_t kRecSize = 196;
    size_t count = fdb.size() / kRecSize;
    diet_foods_.clear();
    diet_foods_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* r = fdb.data() + i * kRecSize;
        DietFood f;
        f.id = static_cast<uint32_t>(i);
        f.name = read_cstr_bounded(r, 80);
        f.name_lower = to_lower(f.name);
        for (int k = 0; k < 25; ++k) f.n[k] = rd_f32(r + 96 + k * 4);
        diet_foods_.push_back(std::move(f));
    }

    // Load all 10 USDA food-group index files (*.CAT — 124-byte header + count * u32 FDB byte offsets!)
    struct CatDef { const char* name; const char* file; };
    const CatDef kCats[] = {
        {"All Foods",         "ALL.CAT"},
        {"Grains & Breads",   "GRAIN.CAT"},
        {"Fruits",            "FRUIT.CAT"},
        {"Vegetables",        "VEGETABL.CAT"},
        {"Meat & Poultry",    "MEAT.CAT"},
        {"Milk & Dairy",      "MILK.CAT"},
        {"Eggs",              "EGGS.CAT"},
        {"Legumes & Nuts",    "LEGUMES.CAT"},
        {"Fats & Oils",       "FAT.CAT"},
        {"Sugars & Sweets",   "SUGAR.CAT"}
    };
    diet_cats_.clear();
    for (const auto& cd : kCats) {
        DietCategory cat;
        cat.name = cd.name;
        cat.cat_file = cd.file;
        std::vector<uint8_t> raw;
        if (fs_->read_file(std::string("ENCYC95/MM/INTERACT/") + cd.file, raw) && raw.size() >= 124) {
            uint32_t cnt = rd_u32(raw.data() + 4);
            size_t hdr = (raw.size() >= static_cast<size_t>(cnt) * 4) ? (raw.size() - static_cast<size_t>(cnt) * 4) : 124;
            cat.food_indices.reserve(cnt);
            for (uint32_t k = 0; k < cnt && hdr + (k + 1) * 4 <= raw.size(); ++k) {
                uint32_t boff = rd_u32(raw.data() + hdr + k * 4);
                uint32_t fidx = boff / static_cast<uint32_t>(kRecSize);
                if (fidx < diet_foods_.size()) cat.food_indices.push_back(fidx);
            }
        }
        diet_cats_.push_back(std::move(cat));
    }

    // Extract authentic Nutrient Encyclopedia essays straight from DIET.EXE!
    std::vector<uint8_t> exe;
    if (fs_->read_file("ENCYC95/MM/INTERACT/DIET.EXE", exe)) {
        const char* start_key = "Calcium";
        auto it = std::search(exe.begin(), exe.end(), start_key, start_key + 7);
        while (it != exe.end()) {
            size_t pos = static_cast<size_t>(it - exe.begin());
            // Check if followed by "Calcium is the most" or "Calcium is"
            if (pos + 24 < exe.size() && std::memcmp(exe.data() + pos + 8, "Calcium", 7) == 0) {
                auto toks = scan_ascii_tokens(exe.data(), pos, std::min(exe.size(), pos + 9000), 3);
                for (size_t i = 0; i + 1 < toks.size() && diet_essays_.size() < 20; ++i) {
                    if (toks[i].size() <= 24 && toks[i + 1].size() >= 80) {
                        diet_essays_.push_back({toks[i], toks[i + 1]});
                        ++i;
                    }
                }
                break;
            }
            it = std::search(it + 1, exe.end(), start_key, start_key + 7);
        }
    }

    diet_loaded_ = !diet_foods_.empty();
    return diet_loaded_;
}

// ============================================================================
// 7. Country Fact Boxes (CFACTBOX.EXE + CFACTDIB.M12)
// ============================================================================

const std::array<const char*, 6>& InterActivitiesEngine::country_section_names() {
    static const std::array<const char*, 6> kSecs = {
        "General Information",
        "Land and Climate",
        "Population",
        "Economy",
        "Government and Education",
        "History"
    };
    return kSecs;
}

bool InterActivitiesEngine::ensure_country_factbox() {
    if (cfact_loaded_) return true;
    if (!fs_) return false;
    if (!cfact_m12_.open(*fs_, "ENCYC95/MM/INTERACT/CFACTDIB.M12")) return false;

    std::vector<uint8_t> exe;
    if (!fs_->read_file("ENCYC95/MM/INTERACT/CFACTBOX.EXE", exe)) return false;

    // 1. Parse all 40 countries & their media stream IDs dynamically from CFACTBOX.EXE!
    // Each record in CFACTBOX.EXE is laid out as:
    //   [R04xxxx anthem, T04xxxxA flag/banner .DI$], UPPER_KEY, DisplayName, 8 chart .DI$ plates, 1 landmark .FSM photo.
    // Start 48 bytes before "ARGENTINA" so Argentina's leading flag/banner plate is captured too!
    const char* mark = "ARGENTINA";
    auto it = std::search(exe.begin(), exe.end(), mark, mark + 9);
    if (it == exe.end()) return false;
    size_t pos = static_cast<size_t>(it - exe.begin());
    size_t scan_start = (pos >= 48) ? (pos - 48) : 0;
    auto toks = scan_ascii_tokens(exe.data(), scan_start, std::min(exe.size(), pos + 13500), 2);

    countries_.clear();
    CountryFactBox* cur = nullptr;
    for (size_t i = 0; i < toks.size(); ++i) {
        const std::string& t = toks[i];
        bool is_upper_country = (t.size() >= 3 && !t.starts_with("R0") && !t.starts_with("T0") &&
                                 std::all_of(t.begin(), t.end(), [](unsigned char c) {
                                     return std::isupper(c) || c == '.' || c == ' ' || c == ',' || c == '-';
                                 }));
        if (is_upper_country && i + 1 < toks.size() && !toks[i + 1].starts_with("R0")) {
            if (countries_.size() >= 40) break;
            CountryFactBox cf;
            cf.upper_key = t;
            cf.name = toks[i + 1];
            // Capture this nation's own leading Flag & Header Banner .DI$ immediately preceding UPPER_KEY!
            for (size_t back = 1; back <= 4 && i >= back; ++back) {
                const std::string& prev = toks[i - back];
                if (looks_like_t_stream(prev) && prev.size() == 8) {
                    std::string up = to_upper(prev);
                    if (cfact_m12_.has_stream(up + ".DI$")) {
                        cf.di_streams.push_back(up + ".DI$");
                        break;
                    }
                }
            }
            countries_.push_back(std::move(cf));
            cur = &countries_.back();
            ++i;
        } else if (cur && cur->photo_fsm.empty() && looks_like_t_stream(t) && t.size() == 8) {
            // Stop appending to `cur` once its landmark .FSM photo has been read — subsequent .DI$ belongs to the next nation!
            std::string up = to_upper(t);
            if (cfact_m12_.has_stream(up + ".FSM")) {
                cur->photo_fsm = up + ".FSM";
            } else if (cfact_m12_.has_stream(up + ".DI$")) {
                cur->di_streams.push_back(up + ".DI$");
            }
        }
    }

    // 2. Index CFACTDIB.M12 |TTLBTREE (240 entries: "<Country>: <Section>") via M12Archive::walk_btree_leaves!
    std::vector<uint8_t> ttl;
    if (cfact_m12_.read_stream("|TTLBTREE", ttl) && ttl.size() >= 38) {
        std::unordered_map<std::string, size_t> cname_map;
        for (size_t i = 0; i < countries_.size(); ++i) {
            cname_map[to_lower(countries_[i].name)] = i;
            size_t cm = countries_[i].name.find(',');
            if (cm != std::string::npos) cname_map[to_lower(countries_[i].name.substr(0, cm))] = i;
        }
        // Handle exact CFACTDIB.M12 display aliases
        auto alias = [&](const char* from, const char* to_sub) {
            for (size_t i = 0; i < countries_.size(); ++i) {
                if (to_lower(countries_[i].name).find(to_sub) != std::string::npos) {
                    cname_map[from] = i;
                    break;
                }
            }
        };
        alias("usa", "united states");
        alias("united states", "united states");
        alias("south korea", "korea, south");
        alias("south africa", "south africa");
        alias("united kingdom", "great britain");
        alias("indonesia", "indonesia");
        alias("nigeria", "nigeria");

        const auto& sec_names = country_section_names();
        M12Archive::walk_btree_leaves(ttl.data(), ttl.size(), [&](const uint8_t* pay, size_t pay_len, uint16_t nent) -> bool {
            size_t off = 0;
            for (uint16_t e = 0; e < nent && off + 5 <= pay_len; ++e) {
                uint32_t addr = rd_u32(pay + off);
                off += 4;
                size_t s0 = off;
                while (off < pay_len && pay[off] != 0) ++off;
                std::string title(reinterpret_cast<const char*>(pay + s0), off - s0);
                ++off;
                size_t col = title.find(':');
                if (col == std::string::npos) continue;
                std::string cpart = to_lower(title.substr(0, col));
                std::string spart = title.substr(col + 1);
                while (!spart.empty() && spart.front() == ' ') spart.erase(spart.begin());
                int sidx = -1;
                for (int s = 0; s < 6; ++s) {
                    if (to_lower(spart) == to_lower(sec_names[s])) { sidx = s; break; }
                }
                if (sidx < 0) continue;
                auto mit = cname_map.find(cpart);
                if (mit == cname_map.end()) {
                    for (size_t ci = 0; ci < countries_.size(); ++ci) {
                        std::string cn = to_lower(countries_[ci].name);
                        if (cn.rfind(cpart, 0) == 0 || cpart.rfind(cn, 0) == 0) {
                            mit = cname_map.emplace(cpart, ci).first;
                            break;
                        }
                    }
                }
                if (mit != cname_map.end()) {
                    countries_[mit->second].section_topic_pos[sidx] = addr;
                    countries_[mit->second].has_section[sidx] = true;
                }
            }
            return true;
        });
    }

    cfact_loaded_ = !countries_.empty();
    return cfact_loaded_;
}

bool InterActivitiesEngine::load_country_section_text(size_t country_idx, int section_idx, std::vector<std::string>& out_paragraphs) const {
    out_paragraphs.clear();
    if (!cfact_loaded_ || country_idx >= countries_.size() || section_idx < 0 || section_idx >= 6) return false;
    const auto& cf = countries_[country_idx];
    if (!cf.has_section[section_idx]) return false;

    const M12StreamInfo* tinfo = cfact_m12_.find_stream("|TOPIC");
    if (!tinfo) return false;

    uint32_t cur_blk = 0xFFFFFFFFu;
    std::vector<uint8_t> blk_data;
    auto ensure_blk = [&](uint32_t blk) -> bool {
        if (blk == cur_blk) return true;
        uint32_t byte_off = blk * 4096;
        if (byte_off + 12 >= tinfo->used_size) return false;
        uint32_t read_len = std::min<uint32_t>(4096, tinfo->used_size - byte_off);
        std::vector<uint8_t> raw(read_len);
        if (!cfact_m12_.read_stream_range(*tinfo, byte_off, read_len, raw.data())) return false;
        blk_data.clear();
        M12Archive::lz77_decompress(raw.data() + 12, read_len - 12, blk_data);
        cur_blk = blk;
        return !blk_data.empty();
    };

    // Initial block from |TTLBTREE tpos (32KB-strided), then walk |TOPIC links via 16KB VA (blk = va >> 14)!
    uint32_t tpos = cf.section_topic_pos[section_idx];
    uint32_t init_blk = tpos >> 15;
    uint32_t init_off = tpos & 0x7FFFu;
    if (!ensure_blk(init_blk)) return false;

    // Locate the exact 0x02 topic header inside init_blk (matching country + section name!)
    uint32_t va = (init_blk << 14) | ((init_off + 12) & 0x3FFFu);
    if (init_off + 21 > blk_data.size() || blk_data[init_off + 20] != 0x02) {
        std::string want_sec = to_lower(country_section_names()[section_idx]);
        std::string want_c = to_lower(cf.name.substr(0, std::min<size_t>(5, cf.name.size())));
        if (cf.upper_key == "USA") want_c = "usa";
        bool found = false;
        for (uint32_t try_b = (init_blk > 0 ? init_blk - 1 : 0); try_b <= init_blk + 1 && !found; ++try_b) {
            if (!ensure_blk(try_b)) continue;
            size_t p = 0;
            while (p + 21 <= blk_data.size()) {
                uint32_t bsz = rd_u32(blk_data.data() + p);
                uint32_t d1  = rd_u32(blk_data.data() + p + 16);
                uint8_t  rt  = blk_data[p + 20];
                if (bsz == 0 || p + bsz > blk_data.size()) break;
                if (rt == 0x02 && d1 < bsz) {
                    std::string hdr = to_lower(std::string(reinterpret_cast<const char*>(blk_data.data() + p + d1), bsz - d1));
                    if (hdr.find(want_sec) != std::string::npos && (hdr.find(want_c) != std::string::npos || try_b == init_blk)) {
                        va = (try_b << 14) | static_cast<uint32_t>(p + 12);
                        found = true;
                        break;
                    }
                }
                p += bsz;
            }
        }
    }

    for (int step = 0; step < 96; ++step) {
        uint32_t blk = va >> 14;
        uint32_t raw_off = va & 0x3FFFu;
        uint32_t off = (raw_off >= 12) ? (raw_off - 12) : 0;
        if (!ensure_blk(blk) || off + 21 > blk_data.size()) break;

        uint32_t block_size = rd_u32(blk_data.data() + off + 0);
        uint32_t data_len2  = rd_u32(blk_data.data() + off + 4);
        uint32_t next_va    = rd_u32(blk_data.data() + off + 12);
        uint32_t data_len1  = rd_u32(blk_data.data() + off + 16);
        uint8_t  rec_type   = blk_data[off + 20];

        if (block_size == 0) break;
        if (rec_type == 0x02 && step > 0) break;

        if (rec_type == 0x20 && block_size > 21 && data_len1 >= 21 && data_len2 > 0) {
            std::vector<uint8_t> rec_bytes;
            rec_bytes.reserve(block_size);
            uint32_t b = blk, o = off;
            while (rec_bytes.size() < block_size) {
                if (!ensure_blk(b) || o >= blk_data.size()) break;
                size_t avail = blk_data.size() - o;
                size_t take = std::min<size_t>(avail, block_size - rec_bytes.size());
                rec_bytes.insert(rec_bytes.end(), blk_data.begin() + o, blk_data.begin() + o + take);
                ++b;
                o = 0;
            }
            if (rec_bytes.size() >= data_len1) {
                const uint8_t* txt = rec_bytes.data() + data_len1;
                size_t tlen = std::min<size_t>(data_len2, rec_bytes.size() - data_len1);
                std::string para;
                for (size_t k = 0; k < tlen; ++k) {
                    uint8_t ch = txt[k];
                    if (ch == 0) {
                        if (!para.empty()) {
                            out_paragraphs.push_back(para);
                            para.clear();
                        }
                    } else if (ch == '\t') {
                        para += ":  ";
                    } else if (ch >= 32 || ch == '\n') {
                        para.push_back(static_cast<char>(ch));
                    }
                }
                if (!para.empty()) out_paragraphs.push_back(para);
            }
        }

        if (next_va == 0 || next_va == 0xFFFFFFFFu || next_va == va) break;
        va = next_va;
    }

    return !out_paragraphs.empty();
}

bool InterActivitiesEngine::load_country_image(const std::string& stream, ImageBGRA& out, bool restore_2x) const {
    if (!cfact_m12_.is_open() || stream.empty()) return false;
    std::vector<uint8_t> raw;
    if (!cfact_m12_.read_stream(stream, raw)) return false;
    std::string up = to_upper(stream);
    if (up.ends_with(".FSM") || up.ends_with(".FIF")) {
        if (!poem_ || !poem_->is_ready()) return false;
        return poem_->decode(raw.data(), raw.size(), out, restore_2x ? 2 : 1);
    }
    ImageBGRA img;
    if (!MediaDecoders::decode_dib(raw, img) || !img.valid()) return false;
    out = restore_2x ? MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.25f) : std::move(img);
    return out.valid();
}

// ============================================================================
// 8. Exploring Fractals (WINTREE.EXE + TREEBAG.M12)
// ============================================================================

bool InterActivitiesEngine::ensure_fractals() {
    if (fractals_.loaded) return true;
    if (!fs_) return false;
    if (!tree_bag_.open(*fs_, "ENCYC95/MM/INTERACT/TREEBAG.M12")) return false;

    NeResourceReader wt_ne;
    if (wt_ne.open(*fs_, "ENCYC95/MM/INTERACT/WINTREE.EXE")) {
        read_ne_custom_text(wt_ne, "FRININST", fractals_.fern_inst);
        read_ne_custom_text(wt_ne, "FRINLERN", fractals_.fern_learn);
        read_ne_custom_text(wt_ne, "MANDINST", fractals_.mand_inst);
        read_ne_custom_text(wt_ne, "UNEND",    fractals_.unend_inst);
        read_ne_custom_text(wt_ne, "UNENDLE",  fractals_.unend_learn);
        read_ne_custom_text(wt_ne, "TREEINST", fractals_.tree_inst);
        read_ne_custom_text(wt_ne, "TREELERN", fractals_.tree_learn);
        read_ne_custom_text(wt_ne, "WTCREDIT", fractals_.credits);
    }

    // Authentic 3 fern magnifications (t042112a, t042091a, t042089a) + 10 progressive Mandelbrot zoom frames (t042092a..t042101a)!
    fractals_.fern_streams.clear();
    for (const char* fn : {"t042112a.di$", "t042091a.di$", "t042089a.di$"}) {
        if (tree_bag_.has_stream(fn)) fractals_.fern_streams.push_back(fn);
    }
    fractals_.mand_streams.clear();
    for (int id = 42092; id <= 42101; ++id) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "t0%da.di$", id);
        if (tree_bag_.has_stream(buf)) fractals_.mand_streams.push_back(buf);
    }

    fractals_.loaded = !fractals_.fern_streams.empty() && !fractals_.mand_streams.empty();
    return fractals_.loaded;
}

bool InterActivitiesEngine::load_fractal_plate(const std::string& stream, ImageBGRA& out, bool restore_2x) const {
    return decode_m12_dib_stream(tree_bag_, stream, out, restore_2x);
}

} // namespace encarta
