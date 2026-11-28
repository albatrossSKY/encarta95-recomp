#pragma once

#include "audio/audio_player.h"
#include "core/encarta_db.h"
#include "media/avi_indeo3.h"
#include "media/mmm_player.h"
#include "ui/theme.h"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace encarta::ui {

enum class ViewMode {
    Home,
    Article,
    Gallery,
    Atlas,
    Timeline,
    MindMaze,
    InterActivities,
    Dictionary,
    Anatomy,
    Highlights,
    Categories
};

enum class InteractApp {
    Hub,
    Orbit,
    Languages,
    EllisIsland,
    WorldMusic,
    PopClim,
    Diet,
    CountryFactBox,
    Fractals
};

struct LaunchOptions {
    std::filesystem::path iso_path;
    std::string initial_article;
    std::string initial_view; // "home", "article", "gallery", "atlas", "timeline", "mindmaze", "interact", "dictionary", "anatomy", "highlights", "categories"
    std::string initial_atlas_map;
    bool has_timeline_year = false;
    int32_t initial_timeline_year = 0;
    std::string initial_mindmaze_phase; // "title", "prologue", "atrium", "room", "question", "victory"
    std::string initial_dict_word;
    bool initial_dict_thesaurus = false;
    std::string initial_interact_app;   // "hub", "orbit", "lang", "ellis", "wmusic", "popclim", "diet", "cfactbox", "fractals"
    std::string play_motion;  // Optional R-ID or stem to open directly in Motion Video/Animation Player
    std::filesystem::path screenshot_path;
    bool open_first_lightbox = false;
    bool dark_reading = false;
};

class EncartaApp {
public:
    EncartaApp();
    ~EncartaApp();

    bool init(HINSTANCE hinst, const LaunchOptions& opts);
    int run();

private:
    static constexpr UINT WM_APP_MEDIA_READY = WM_APP + 10;
    static constexpr UINT_PTR kTimerAudio = 1;
    static constexpr UINT_PTR kTimerCaret = 2;
    static constexpr UINT_PTR kTimerMotion = 3;

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_msg(UINT msg, WPARAM wp, LPARAM lp);

    // Direct2D / DirectWrite initialization & lifecycle
    bool init_d2d_factories();
    bool create_device_resources();
    void discard_device_resources();
    Microsoft::WRL::ComPtr<ID2D1Bitmap> create_d2d_bitmap(ID2D1RenderTarget* rt, const ImageBGRA& img);

    // Database & Navigation
    bool open_database(const std::filesystem::path& path);
    void prompt_open_iso();
    void navigate_to_article(uint32_t topic_id, bool push_history = true);
    void navigate_back();
    void navigate_forward();
    void navigate_random();
    void refresh_pinpointer();
    void refresh_gallery();
    void refresh_highlights();
    void select_anatomy_system(size_t sys_idx);
    void play_ui_click();
    void play_hilite_audio(const std::string& wav_name, const std::string& title);

    // Milestone 3: World Atlas & Historical Timeline Navigation
    void atlas_select_map(int map_idx_1based, int highlight_feature_idx = -1);
    void atlas_refresh_search();
    void atlas_play_pronunciation(const std::string& wav_stream, const std::string& place_name);
    void timeline_select_hotspot(int hs_idx, bool center_on_mural = true);
    void timeline_jump_to_year(int32_t year);

    // Milestone 4: MindMaze Castle Trivia Game Controller
    void mm_start_new_game(bool enter_atrium = true);
    void mm_enter_floor(int level_1based);
    void mm_enter_room(int rx, int ry, bool play_footstep = true);
    void mm_try_move(int dx, int dy, bool is_tower_ascend = false);
    void mm_begin_question(int target_x, int target_y, bool is_tower_ascend);
    void mm_submit_answer(int display_choice_idx);
    void mm_finish_question_and_move();
    void mm_strike_match();
    void mm_lookup_clue();
    void mm_play_sfx(const std::string& wav_name);
    void mm_play_music(const std::string& mid_name);
    void mm_tick_timer();
    void mm_rebuild_current_room();

    // Milestone 5: American Heritage Dictionary/Thesaurus & All 8 InterActivities
    void dict_lookup(const std::string& word, DictBook book);
    void ia_open_app(InteractApp app);
    void ia_orbit_reset(int preset = 0);
    void ia_orbit_tick();
    void ia_diet_refresh_filter();
    void ia_mandelbrot_rebuild();
    void ia_fractals_preset(int preset);
    bool m5_on_mouse_move(float x, float y, bool& want_hand, bool& want_ibeam);
    bool m5_on_lbutton_down(float x, float y);
    bool m5_on_lbutton_up(float x, float y);
    bool m5_on_mouse_wheel(float x, float y, float step);
    bool m5_on_char(wchar_t ch);
    bool m5_on_keydown(WPARAM vk);

    // Article layout & persistent priority media decode queue
    void rebuild_article_layouts(float body_width);
    void start_decode_worker();
    void stop_decode_worker();
    void enqueue_media_decode(const std::string& key, const MediaRef& ref, bool prefer_thumb, int scale, bool restore, bool high_priority);
    void clear_pending_normal_decodes();
    void open_lightbox(const MediaRef& ref, uint32_t linked_article_id = 0xFFFFFFFFu);
    void close_lightbox();
    void play_media_audio(const MediaRef& ref);

    // Milestone 2: Native Video (.AVI Indeo 3.2) & Animation (.MMM RIFF RMMP) Modal Player
    void open_motion_player(const MediaRef& ref, uint32_t linked_article_id = 0xFFFFFFFFu);
    void close_motion_player();
    void toggle_motion_play();
    void seek_motion_to(size_t frame_idx);
    void tick_motion_player();
    void render_current_motion_frame();

    // Rendering
    void paint();
    void render_scene(ID2D1RenderTarget* rt, float w, float h, bool collect_hits);
    void render_top_ribbon(ID2D1RenderTarget* rt, float w, bool collect_hits);
    void render_sidebar(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_home_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_article_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_gallery_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_atlas_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_timeline_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_mindmaze_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_dictionary_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_interactivities_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_anatomy_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_highlights_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_categories_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits);
    void render_audio_bar(ID2D1RenderTarget* rt, float w, float h, bool collect_hits);
    void render_lightbox(ID2D1RenderTarget* rt, float w, float h, bool collect_hits);
    void render_motion_player(ID2D1RenderTarget* rt, float w, float h, bool collect_hits);

    bool capture_screenshot_png(const std::filesystem::path& path);

    // Drawing helpers
    ID2D1SolidColorBrush* brush(ID2D1RenderTarget* rt, D2D1_COLOR_F col);
    void draw_rounded_box(ID2D1RenderTarget* rt, D2D1_RECT_F r, float radius, D2D1_COLOR_F fill, D2D1_COLOR_F stroke = D2D1::ColorF(0, 0), float stroke_w = 1.0f);
    void draw_text(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r, D2D1_COLOR_F col);
    void draw_ply2_overlay(ID2D1RenderTarget* rt, const Ply2Object& geom, D2D1_RECT_F dst, int src_w, int src_h,
                           D2D1_COLOR_F fill, D2D1_COLOR_F stroke, float stroke_w);

    // Hit testing
    struct HitRegion {
        D2D1_RECT_F rect{};
        std::string id;
        std::function<void()> on_click;
    };
    void add_hit(bool collect, D2D1_RECT_F rect, const std::string& id, std::function<void()> cb);
    bool is_hovered(const std::string& id) const { return !id.empty() && hovered_id_ == id; }

    // Input handling
    void on_mouse_move(float x, float y);
    void on_lbutton_down(float x, float y);
    void on_lbutton_up(float x, float y);
    void on_mouse_wheel(float x, float y, int delta);
    void on_char(wchar_t ch);
    void on_keydown(WPARAM vk);

    // Window & DPI
    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;
    float dip_w_ = 1360.0f;
    float dip_h_ = 860.0f;
    LaunchOptions launch_opts_;

    // Direct2D / DirectWrite / WIC
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_factory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_factory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> hwnd_rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> cached_brush_;
    ID2D1RenderTarget* cached_brush_rt_ = nullptr;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_brand_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_ui_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_ui_bold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_ui_small_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_h1_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_h2_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_caption_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt_center_;

    // Core Encarta Engine & Audio
    EncartaDatabase db_;
    AudioPlayer audio_;
    std::vector<uint8_t> ui_click_wav_;
    std::vector<uint8_t> ui_intro_wav_;

    // UI State
    ThemePalette theme_{};
    bool dark_reading_ = false;
    bool remaster_2x_ = true;     // True = 2x Restored 24-bit Fractal + Lanczos-3; False = Crisp 1x Original
    bool sidebar_open_ = true;
    ViewMode view_mode_ = ViewMode::Home;

    // Pinpointer State
    std::wstring search_text_;
    bool search_focused_ = false;
    bool full_text_mode_ = false;
    bool caret_visible_ = true;
    std::string active_cat_grp_;
    std::string active_cat_label_ = "All Categories";
    MediaFilter active_media_filter_ = MediaFilter::All;
    std::vector<uint32_t> pinpointer_results_;
    float sidebar_scroll_ = 0.0f;

    // Navigation History
    std::vector<uint32_t> history_;
    int history_pos_ = -1;

    // Current Article State
    ArticleContent current_article_;
    bool has_article_ = false;
    float article_scroll_ = 0.0f;
    float article_total_h_ = 0.0f;
    float rail_scroll_ = 0.0f;
    float last_body_width_ = 0.0f;

    struct ParaLayout {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float y_offset = 0.0f;
        float height = 0.0f;
        // Character offset ranges for clickable links inside this paragraph
        struct LinkSpan {
            uint32_t start = 0;
            uint32_t length = 0;
            uint32_t target_topic_id = 0xFFFFFFFFu;
        };
        std::vector<LinkSpan> links;
    };
    std::vector<ParaLayout> para_layouts_;
    D2D1_RECT_F article_body_viewport_{};

    // Gallery State
    std::wstring gallery_query_;
    MediaKind gallery_filter_ = MediaKind::Unknown;
    std::vector<size_t> gallery_results_;
    float gallery_scroll_ = 0.0f;

    // Categories View State
    int selected_cat_num_ = 1;
    float categories_scroll_ = 0.0f;

    // Decoded image cache (CPU BGRA + GPU D2D bitmaps, keyed by string ID)
    struct DecodeJob {
        std::string key;
        MediaRef ref;
        bool prefer_thumb = false;
        int scale = 1;
        bool restore = false;
        bool high_priority = false;
    };
    std::mutex img_mutex_;
    std::unordered_map<std::string, ImageBGRA> decoded_images_;
    std::unordered_set<std::string> failed_images_;
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1Bitmap>> gpu_bitmaps_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<DecodeJob> decode_queue_;
    std::unordered_set<std::string> pending_keys_;
    std::thread decode_worker_;
    std::atomic<bool> worker_stop_{false};
    std::atomic<int> active_decodes_{0};

    // Home cover & active article watermark keys
    std::string cover_key_;
    std::string watermark_key_;

    // Lightbox State
    bool lightbox_open_ = false;
    MediaRef lightbox_ref_;
    uint32_t lightbox_article_id_ = 0xFFFFFFFFu;
    std::string lightbox_img_key_;
    bool lightbox_zoom_2x_ = false;

    // Milestone 2: Native Motion Video (.AVI Indeo 3.2) & Animation (.MMM RIFF RMMP) Modal State
    bool motion_open_ = false;
    bool motion_is_video_ = false; // true = AVI Indeo 3.2, false = MMM Director Animation
    MediaRef motion_ref_;
    uint32_t motion_article_id_ = 0xFFFFFFFFu;
    AviIndeo3Player avi_player_;
    MmmAnimationPlayer mmm_player_;
    bool motion_playing_ = false;
    size_t motion_frame_idx_ = 0;
    double motion_elapsed_sec_ = 0.0;
    std::chrono::steady_clock::time_point motion_last_tick_{};
    ImageBGRA motion_frame_bgra_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> motion_frame_bmp_;
    bool motion_bmp_dirty_ = false;
    D2D1_RECT_F motion_scrubber_rect_{};

    // Milestone 2: Interactive Human Anatomy Explorer State (ANATOMY.M12)
    size_t anatomy_sys_idx_ = 0;
    int anatomy_plate_idx_ = 0; // Active detail close-up plate index within system
    float anatomy_plate_scroll_ = 0.0f;

    // Milestone 2: 1995 Highlights / Tour State (HILITE.M12)
    std::string hilite_cat_filter_; // Empty = All
    std::vector<size_t> hilite_indices_;
    size_t hilite_selected_pos_ = 0;
    float hilite_strip_scroll_ = 0.0f;

    // Milestone 3: Interactive World Atlas State (ATLAS.M12)
    int atlas_map_idx_ = 0;
    std::vector<AtlasHotspot> atlas_hotspots_;
    int atlas_src_w_ = 418;
    int atlas_src_h_ = 328;
    int atlas_hover_hs_ = -1;
    int atlas_selected_hs_ = -1;
    std::wstring atlas_search_text_;
    bool atlas_search_focused_ = false;
    std::vector<size_t> atlas_search_results_;
    float atlas_search_scroll_ = 0.0f;
    float atlas_places_scroll_ = 0.0f;
    bool atlas_show_legend_ = false;
    D2D1_RECT_F atlas_map_dst_{};
    D2D1_RECT_F atlas_left_rect_{};
    D2D1_RECT_F atlas_right_rect_{};

    // Milestone 3: Interactive Historical Timeline State (TIMELINE.M12)
    float timeline_scroll_x_ = 0.0f;
    bool timeline_dragging_ = false;
    float timeline_drag_start_x_ = 0.0f;
    float timeline_drag_start_scroll_ = 0.0f;
    bool timeline_drag_moved_ = false;
    int timeline_hover_hs_ = -1;
    int timeline_selected_hs_ = -1;
    TimelineEssay timeline_essay_;
    bool has_timeline_essay_ = false;
    std::string timeline_active_tmap_;
    float timeline_events_scroll_ = 0.0f;
    float timeline_essay_scroll_ = 0.0f;
    D2D1_RECT_F timeline_mural_rect_{};
    D2D1_RECT_F timeline_scrubber_rect_{};
    D2D1_RECT_F timeline_events_rect_{};
    D2D1_RECT_F timeline_essay_rect_{};
    float timeline_essay_body_x_ = 0.0f;
    float timeline_essay_body_top_ = 0.0f;
    std::vector<ParaLayout> timeline_essay_layouts_;

    // Milestone 4: MindMaze Castle Trivia Adventure State
    MindMazePhase mm_phase_ = MindMazePhase::Title;
    bool mm_has_active_quest_ = false;
    bool mm_music_enabled_ = true;
    bool mm_sfx_enabled_ = true;
    int mm_cat_filter_ = -1;       // -1 = All Areas, 0..8 = specific Encarta category
    int mm_painting_cat_override_ = -1;
    int mm_difficulty_ = 0;        // 0..3 (Levels 1..4)
    int mm_floor_level_ = 1;       // 1..3
    int mm_score_ = 0;
    int mm_last_rank_idx_ = 0;
    int mm_matches_ = 10;
    int mm_answered_total_ = 0;
    int mm_answered_correct_ = 0;
    int mm_prologue_page_ = 0;     // 0..1 (OPEN1, OPEN2)
    int mm_victory_page_ = 0;      // 0..5 (END1..END6)
    uint32_t mm_rng_ = 0x19950927u;
    std::vector<bool> mm_used_questions_;

    std::array<MindMazeRoom, MindMazeEngine::kGridSize * MindMazeEngine::kGridSize> mm_grid_{};
    int mm_room_x_ = 2;
    int mm_room_y_ = 4;
    int mm_tower_x_ = 2;
    int mm_tower_y_ = 0;
    int mm_room_version_ = 0;
    std::string mm_room_bmp_key_;
    std::vector<MindMazeRoomHotspot> mm_room_hotspots_;
    int mm_hover_hotspot_ = -1;
    D2D1_RECT_F mm_stage_dst_{};

    // Active character dialogue / status toast
    bool mm_dialogue_open_ = false;
    std::string mm_dialogue_speaker_;
    std::string mm_dialogue_text_;
    std::string mm_award_banner_;

    // Active Trivia Question state
    const MindMazeQuestion* mm_active_q_ = nullptr;
    int mm_q_order_[4] = {0, 1, 2, 3}; // Display slot -> index in choices[0..3]
    bool mm_q_eliminated_[4]{};
    bool mm_q_solved_ = false;
    bool mm_q_failed_out_ = false;
    bool mm_q_clue_used_ = false;
    int mm_q_points_avail_ = 400;
    int mm_q_points_max_ = 400;
    int mm_q_awarded_pts_ = 0;
    int mm_q_target_x_ = 2;
    int mm_q_target_y_ = 4;
    bool mm_q_target_tower_ = false;
    std::string mm_q_feedback_;
    std::chrono::steady_clock::time_point mm_q_last_tick_{};
    bool mm_clue_return_active_ = false; // Shows "Return to MindMaze" banner when reading a Clue article!

    // Milestone 5: Dictionary & Thesaurus State
    DictBook dict_book_ = DictBook::Dictionary;
    std::wstring dict_query_ = L"encyclopedia";
    bool dict_search_focused_ = false;
    DictEntry dict_entry_;
    std::vector<DictHeadword> dict_nearby_;
    std::vector<std::string> dict_history_;
    float dict_body_scroll_ = 0.0f;
    D2D1_RECT_F dict_body_rect_{};

    // Milestone 5: InterActivities Studio State (all 8 authentic 1995 labs)
    InteractApp ia_app_ = InteractApp::Hub;

    // 5.1 Orbit Simulation (RK4 2-body Newtonian physics)
    double orb_mx_ = 0.0, orb_my_ = -145.0;
    double orb_vx_ = 2.65, orb_vy_ = 0.0;
    bool orb_running_ = true;
    int orb_status_ = 0; // 0=Orbiting, 1=Crashed into Earth, 2=Escaped Gravity
    int orb_info_tab_ = 0; // 0=Instructions, 1=Challenges, 2=Caveats
    int orb_drag_mode_ = 0; // 0=none, 1=dragging Moon, 2=dragging Velocity Arrow
    std::vector<std::pair<float, float>> orb_trail_;
    D2D1_RECT_F orb_stage_dst_{};

    // 5.2 World Languages (60 Languages × 18 Spoken Phrases)
    int lang_sel_ = 25;         // Default Japanese / or 0 Albanian
    int lang_compare_sel_ = -1; // -1 = single view, >=0 = side-by-side comparison
    float lang_list_scroll_ = 0.0f;
    D2D1_RECT_F lang_list_rect_{};

    // 5.3 Ellis Island (3 Sections: What Is / Points of Origin / Immigrant Experience)
    int ellis_tab_ = 0;         // 0=WhatIs, 1=Origins, 2=Experience
    int ellis_what_sel_ = 1;    // Default Statue of Liberty
    int ellis_origin_sel_ = 1;  // Default Italy
    int ellis_stage_sel_ = 0;   // Default Leaving Home
    int ellis_hover_ply_ = -1;
    float ellis_list_scroll_ = 0.0f;
    float ellis_text_scroll_ = 0.0f;
    D2D1_RECT_F ellis_stage_dst_{};
    D2D1_RECT_F ellis_list_rect_{};
    D2D1_RECT_F ellis_text_rect_{};

    // 5.4 World Music (Explore Mode + Guess-the-Region Game)
    bool wmusic_game_mode_ = false;
    int wmusic_sel_ = 0;          // Active instrument (0..19)
    bool wmusic_ensemble_ = false;
    int wmusic_hover_ply_ = -1;
    int wmusic_game_target_ = 0;
    int wmusic_game_score_ = 0;
    int wmusic_game_rounds_ = 0;
    std::string wmusic_game_msg_;
    float wmusic_list_scroll_ = 0.0f;
    D2D1_RECT_F wmusic_stage_dst_{};
    D2D1_RECT_F wmusic_list_rect_{};

    // 5.5 Climate & Population (63 US States & Canadian Provinces)
    bool popclim_is_clim_ = false; // false=Population, true=Climate
    int popclim_sel_a_ = 4;        // California
    int popclim_sel_b_ = 32;       // New York (-1 = none)
    int popclim_chart_mode_ = 0;   // 0=Line, 1=Bar, 2=Urban/Rural Stacked
    bool popclim_metric_ = false;  // false=°F/in, true=°C/mm
    float popclim_list_scroll_ = 0.0f;
    D2D1_RECT_F popclim_list_rect_{};

    // 5.6 Diet & Nutrition Analyzer (3,237 USDA Foods + 1989 NRC RDA)
    int diet_cat_sel_ = 0;
    std::wstring diet_search_;
    bool diet_search_focused_ = false;
    std::vector<uint32_t> diet_filtered_;
    float diet_food_scroll_ = 0.0f;
    float diet_meal_scroll_ = 0.0f;
    int diet_age_group_ = 5;    // 25-50
    bool diet_female_ = false;
    int diet_activity_ = 1;     // Moderate
    int diet_essay_sel_ = -1;
    struct DietMealItem { uint32_t food_idx = 0; float servings = 1.0f; };
    std::vector<DietMealItem> diet_meals_;
    D2D1_RECT_F diet_food_rect_{};
    D2D1_RECT_F diet_meal_rect_{};

    // 5.7 Country Fact Boxes (40 Nations × 6 Sections + Fractal .FSM + .DI$ Plates)
    int cfact_sel_ = 36;        // United States of America (or 0 Argentina)
    int cfact_compare_ = -1;
    int cfact_sec_ = 0;         // 0..5
    int cfact_plate_idx_ = 0;   // Active .DI$ plate index
    std::vector<std::string> cfact_paras_a_;
    std::vector<std::string> cfact_paras_b_;
    int cfact_cached_a_ = -1, cfact_cached_sec_ = -1, cfact_cached_b_ = -1;
    float cfact_list_scroll_ = 0.0f;
    float cfact_text_scroll_ = 0.0f;
    D2D1_RECT_F cfact_list_rect_{};
    D2D1_RECT_F cfact_text_rect_{};

    // 5.8 Exploring Fractals (Nature / Mandelbrot Live+Plates / Complexity Grid / Draw Trees)
    int frac_tab_ = 1;          // 0=Nature Ferns, 1=Mandelbrot Lab, 2=Complexity 10-Grid, 3=Draw Trees
    int frac_fern_lvl_ = 0;     // 0..2
    int frac_mand_plate_ = 0;   // 0..9 (authentic TREEBAG plates)
    bool frac_mand_live_ = true;// true=Real-time interactive deep zoom, false=1995 Art Matrix Plates
    double frac_cx_ = -0.55, frac_cy_ = 0.0, frac_scale_ = 1.45;
    int frac_palette_ = 0;      // 0=Cobalt Gold, 1=Emerald Fire, 2=Obsidian Brass, 3=Art Matrix Neon
    ImageBGRA frac_mand_img_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> frac_mand_bmp_;
    bool frac_mand_dirty_ = true;
    D2D1_RECT_F frac_canvas_rect_{};
    // Fractal Tree Studio state
    struct FracTreeSpec { float x_norm = 0.5f, y_norm = 0.90f, len = 88.0f, angle_deg = 26.0f, ratio = 0.72f, asym = 0.0f; int depth = 8; int hue = 0; };
    std::vector<FracTreeSpec> frac_trees_;
    float frac_tree_angle_ = 26.0f;
    float frac_tree_ratio_ = 0.72f;
    float frac_tree_asym_ = 0.0f;
    int frac_tree_depth_ = 8;
    bool frac_tree_dragging_ = false;
    float frac_tree_drag_x_ = 0.0f, frac_tree_drag_y_ = 0.0f;

    // Hit testing & Hover
    std::vector<HitRegion> hit_regions_;
    std::string hovered_id_;
    float mouse_x_ = -1.0f;
    float mouse_y_ = -1.0f;
    bool hover_is_link_ = false;
};

} // namespace encarta::ui
