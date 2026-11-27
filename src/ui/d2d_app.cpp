#include "ui/d2d_app.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace encarta::ui {

namespace {

constexpr float kRibbonH = 56.0f;
constexpr float kSidebarW = 308.0f;
constexpr float kRailW = 324.0f;
constexpr float kAudioBarH = 56.0f;

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::wstring format_mmss(double sec) {
    if (sec < 0) sec = 0;
    int s = static_cast<int>(sec);
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%d:%02d", s / 60, s % 60);
    return buf;
}

bool pt_in_rect(float x, float y, D2D1_RECT_F r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

const wchar_t* media_kind_badge(MediaKind k, bool is_fractal) {
    switch (k) {
        case MediaKind::Image:         return is_fractal ? L"FRACTAL 24-BIT" : L"ILLUSTRATION";
        case MediaKind::Audio:         return L"AUDIO WAV";
        case MediaKind::Midi:          return L"MIDI MUSIC";
        case MediaKind::Video:         return L"VIDEO AVI";
        case MediaKind::Animation:     return L"ANIMATION";
        case MediaKind::Chart:         return L"CHART / TIMELINE";
        case MediaKind::InterActivity: return L"INTERACTIVITY";
        default:                       return L"MEDIA";
    }
}

} // namespace

EncartaApp::EncartaApp() {
    theme_ = make_theme(false);
}

EncartaApp::~EncartaApp() {
    stop_decode_worker();
    audio_.stop();
    discard_device_resources();
}

bool EncartaApp::init(HINSTANCE hinst, const LaunchOptions& opts) {
    hinst_ = hinst;
    launch_opts_ = opts;
    dark_reading_ = opts.dark_reading;
    theme_ = make_theme(dark_reading_);

    if (!init_d2d_factories()) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = EncartaApp::wnd_proc;
    wc.hInstance = hinst_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Encarta95RemasterWnd";
    RegisterClassExW(&wc);

    // Compute DPI-scaled initial window size (1420x900 DIP)
    HDC hdc = GetDC(nullptr);
    dpi_ = static_cast<float>(GetDeviceCaps(hdc, LOGPIXELSX));
    ReleaseDC(nullptr, hdc);
    if (dpi_ < 72.0f) dpi_ = 96.0f;

    int win_w = static_cast<int>(std::lround(1420.0f * dpi_ / 96.0f));
    int win_h = static_cast<int>(std::lround(900.0f * dpi_ / 96.0f));

    // Clamp to work area
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int max_w = (wa.right - wa.left) - 40;
    int max_h = (wa.bottom - wa.top) - 40;
    if (max_w > 800 && win_w > max_w) win_w = max_w;
    if (max_h > 600 && win_h > max_h) win_h = max_h;

    int pos_x = wa.left + ((wa.right - wa.left) - win_w) / 2;
    int pos_y = wa.top + ((wa.bottom - wa.top) - win_h) / 2;

    hwnd_ = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"Microsoft Encarta '95 — Windows 11 Remaster",
        WS_OVERLAPPEDWINDOW,
        pos_x, pos_y, win_w, win_h,
        nullptr, nullptr, hinst_, this);
    if (!hwnd_) return false;

    // Enable Windows 11 Dark Title Bar
    BOOL dark_bar = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark_bar, sizeof(dark_bar));

    // Open Encarta 95 ISO
    start_decode_worker();
    if (!opts.iso_path.empty() && std::filesystem::exists(opts.iso_path)) {
        open_database(opts.iso_path);
    }

    // Apply requested initial view / article
    if (db_.is_open()) {
        if (!opts.initial_article.empty()) {
            uint32_t tid = db_.find_article_by_title(opts.initial_article);
            if (tid == 0xFFFFFFFFu) {
                auto hits = db_.search_pinpointer(opts.initial_article, "", MediaFilter::All, 1);
                if (!hits.empty()) tid = hits[0];
            }
            if (tid != 0xFFFFFFFFu) {
                navigate_to_article(tid, true);
            }
        } else if (opts.initial_view == "gallery") {
            view_mode_ = ViewMode::Gallery;
            refresh_gallery();
        } else if (opts.initial_view == "atlas") {
            view_mode_ = ViewMode::Atlas;
            if (!opts.initial_atlas_map.empty()) {
                int midx = db_.atlas().find_map_by_name(opts.initial_atlas_map);
                if (midx > 0) {
                    atlas_select_map(midx);
                    // Pre-select a representative spoken city/place if available so inspector is rich!
                    for (int i = 0; i < static_cast<int>(atlas_hotspots_.size()); ++i) {
                        if (!atlas_hotspots_[i].wav_stream.empty() && atlas_hotspots_[i].context_id != 0) {
                            atlas_selected_hs_ = i;
                            break;
                        }
                    }
                }
            }
        } else if (opts.initial_view == "timeline") {
            view_mode_ = ViewMode::Timeline;
            if (opts.has_timeline_year) {
                timeline_jump_to_year(opts.initial_timeline_year);
            } else {
                timeline_jump_to_year(1776);
            }
        } else if (opts.initial_view == "mindmaze") {
            view_mode_ = ViewMode::MindMaze;
            if (opts.initial_mindmaze_phase == "prologue") {
                mm_phase_ = MindMazePhase::Prologue;
                mm_prologue_page_ = 0;
            } else if (opts.initial_mindmaze_phase == "atrium") {
                mm_start_new_game(true);
            } else if (opts.initial_mindmaze_phase == "room") {
                mm_start_new_game(false);
                // Show Sorceress's opening greeting speech bubble for an authentic castle room screenshot!
                const auto& r = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];
                if (r.character_idx >= 0 && r.character_idx < static_cast<int>(db_.mindmaze().characters().size())) {
                    const auto& ch = db_.mindmaze().characters()[r.character_idx];
                    if (!ch.dialogues.empty()) {
                        mm_dialogue_open_ = true;
                        mm_dialogue_speaker_ = ch.name;
                        mm_dialogue_text_ = ch.dialogues[r.dialogue_idx % ch.dialogues.size()];
                    }
                }
            } else if (opts.initial_mindmaze_phase == "question") {
                mm_start_new_game(false);
                mm_begin_question(mm_room_x_, std::max(0, mm_room_y_ - 1), false);
            } else if (opts.initial_mindmaze_phase == "victory") {
                mm_start_new_game(false);
                mm_score_ = 16450;
                mm_answered_total_ = 36;
                mm_answered_correct_ = 33;
                mm_phase_ = MindMazePhase::Victory;
                mm_victory_page_ = 0;
            } else {
                mm_phase_ = MindMazePhase::Title;
            }
        } else if (opts.initial_view == "dictionary") {
            view_mode_ = ViewMode::Dictionary;
            dict_book_ = opts.initial_dict_thesaurus ? DictBook::Thesaurus : DictBook::Dictionary;
            std::string w = opts.initial_dict_word.empty() ? (dict_book_ == DictBook::Thesaurus ? "knowledge" : "encyclopedia") : opts.initial_dict_word;
            dict_lookup(w, dict_book_);
        } else if (opts.initial_view == "interact") {
            view_mode_ = ViewMode::InterActivities;
            InteractApp ia = InteractApp::Hub;
            if (opts.initial_interact_app == "orbit")         ia = InteractApp::Orbit;
            else if (opts.initial_interact_app == "lang")     ia = InteractApp::Languages;
            else if (opts.initial_interact_app == "ellis")    ia = InteractApp::EllisIsland;
            else if (opts.initial_interact_app == "wmusic")   ia = InteractApp::WorldMusic;
            else if (opts.initial_interact_app == "popclim")  ia = InteractApp::PopClim;
            else if (opts.initial_interact_app == "diet")     ia = InteractApp::Diet;
            else if (opts.initial_interact_app == "cfactbox") ia = InteractApp::CountryFactBox;
            else if (opts.initial_interact_app == "fractals") ia = InteractApp::Fractals;
            ia_open_app(ia);
        } else if (opts.initial_view == "anatomy") {
            view_mode_ = ViewMode::Anatomy;
            select_anatomy_system(0);
        } else if (opts.initial_view == "highlights") {
            view_mode_ = ViewMode::Highlights;
            refresh_highlights();
        } else if (opts.initial_view == "categories") {
            view_mode_ = ViewMode::Categories;
        }

        if (!opts.play_motion.empty()) {
            MediaRef mr;
            uint32_t linked_tid = 0xFFFFFFFFu;
            std::string target = opts.play_motion;
            for (const auto& ge : db_.gallery_entries()) {
                if (_stricmp(ge.r_id.c_str(), target.c_str()) == 0 ||
                    _stricmp(ge.asset_stem.c_str(), target.c_str()) == 0) {
                    db_.resolve_media_ref(ge.r_id, ge.title, 0, mr);
                    linked_tid = ge.article_topic_id;
                    break;
                }
            }
            if (mr.audio_stream.empty()) {
                db_.resolve_media_ref(target, target, 'M', mr);
            }
            if (mr.kind == MediaKind::Video || mr.kind == MediaKind::Animation) {
                open_motion_player(mr, linked_tid);
            }
        }
    }

    // Headless / unattended screenshot verification mode
    if (!opts.screenshot_path.empty()) {
        RECT cr{};
        GetClientRect(hwnd_, &cr);
        dip_w_ = (cr.right - cr.left) * 96.0f / dpi_;
        dip_h_ = (cr.bottom - cr.top) * 96.0f / dpi_;

        // Do one dry render pass to enqueue all visible media items, then wait for worker completion
        if (view_mode_ == ViewMode::Gallery) {
            for (size_t i = 0; i < gallery_results_.size() && i < 20; ++i) {
                const auto& ge = db_.gallery_entries()[gallery_results_[i]];
                MediaRef mr;
                if (db_.resolve_media_ref(ge.r_id, ge.title, 0, mr) &&
                    (!mr.stream_name.empty() || mr.kind == MediaKind::Video || mr.kind == MediaKind::Animation)) {
                    enqueue_media_decode("gthumb:" + ge.r_id, mr, true, 1, false, true);
                }
            }
        }

        if (view_mode_ == ViewMode::Timeline && timeline_active_tmap_.empty() &&
            has_timeline_essay_ && !timeline_essay_.media_rids.empty()) {
            const std::string& rid = timeline_essay_.media_rids[0];
            MediaRef mr;
            if (db_.resolve_media_ref(rid, timeline_essay_.title, 'I', mr) && !mr.stream_name.empty()) {
                enqueue_media_decode("tl_media:" + rid, mr, true, 1, false, true);
            }
        }

        if (motion_open_) {
            audio_.stop();
            motion_playing_ = false;
            size_t total = motion_is_video_ ? avi_player_.frame_count() : mmm_player_.frame_count();
            if (total > 12) {
                seek_motion_to(motion_is_video_ ? 10 : std::min<size_t>(total / 3, total - 1));
            }
        }

        // Wait up to 6 seconds for background POEMWINC fractal decodes to finish so screenshot is complete!
        for (int i = 0; i < 120; ++i) {
            bool busy = active_decodes_.load() > 0;
            if (!busy) {
                std::lock_guard<std::mutex> ql(queue_mutex_);
                busy = !decode_queue_.empty();
            }
            if (!busy) break;
            Sleep(50);
        }
        if (opts.open_first_lightbox && has_article_ && !current_article_.media.empty()) {
            for (const auto& m : current_article_.media) {
                if (!m.stream_name.empty()) {
                    open_lightbox(m, current_article_.topic_id);
                    break;
                }
            }
            for (int i = 0; i < 80; ++i) {
                bool busy = active_decodes_.load() > 0;
                if (!busy) {
                    std::lock_guard<std::mutex> ql(queue_mutex_);
                    busy = !decode_queue_.empty();
                }
                if (!busy) break;
                Sleep(50);
            }
        }
        capture_screenshot_png(opts.screenshot_path);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return true;
    }

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    SetTimer(hwnd_, kTimerAudio, 120, nullptr);
    SetTimer(hwnd_, kTimerCaret, 520, nullptr);
    SetTimer(hwnd_, kTimerMotion, 33, nullptr);

    // Subtle authentic Encarta 95 startup chime if available
    if (!ui_intro_wav_.empty()) {
        audio_.play_sfx_wav(ui_intro_wav_.data(), ui_intro_wav_.size());
    }
    return true;
}

int EncartaApp::run() {
    if (!hwnd_) return 0; // Screenshot mode already finished cleanly
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool EncartaApp::init_d2d_factories() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf())))) return false;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic_factory_.GetAddressOf())))) return false;

    auto mk_fmt = [&](ComPtr<IDWriteTextFormat>& out, const wchar_t* face, float sz,
                      DWRITE_FONT_WEIGHT wt = DWRITE_FONT_WEIGHT_NORMAL,
                      DWRITE_FONT_STYLE st = DWRITE_FONT_STYLE_NORMAL,
                      DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING,
                      DWRITE_PARAGRAPH_ALIGNMENT pa = DWRITE_PARAGRAPH_ALIGNMENT_NEAR) {
        dwrite_factory_->CreateTextFormat(face, nullptr, wt, st, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out.GetAddressOf());
        if (out) {
            out->SetTextAlignment(ta);
            out->SetParagraphAlignment(pa);
        }
    };

    mk_fmt(fmt_brand_,    L"Georgia",  17.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    mk_fmt(fmt_ui_,       L"Segoe UI", 13.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    mk_fmt(fmt_ui_bold_,  L"Segoe UI", 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    mk_fmt(fmt_ui_small_, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    mk_fmt(fmt_center_,   L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    mk_fmt(fmt_title_,    L"Georgia",  31.0f, DWRITE_FONT_WEIGHT_BOLD);
    mk_fmt(fmt_h1_,       L"Georgia",  20.5f, DWRITE_FONT_WEIGHT_BOLD);
    mk_fmt(fmt_h2_,       L"Segoe UI", 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    mk_fmt(fmt_body_,     L"Segoe UI", 15.0f, DWRITE_FONT_WEIGHT_NORMAL);
    mk_fmt(fmt_caption_,  L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL);

    if (fmt_ui_) {
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ell;
        dwrite_factory_->CreateEllipsisTrimmingSign(fmt_ui_.Get(), ell.GetAddressOf());
        fmt_ui_->SetTrimming(&tr, ell.Get());
        fmt_ui_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (fmt_ui_bold_) {
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ell;
        dwrite_factory_->CreateEllipsisTrimmingSign(fmt_ui_bold_.Get(), ell.GetAddressOf());
        fmt_ui_bold_->SetTrimming(&tr, ell.Get());
        fmt_ui_bold_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (fmt_ui_small_) {
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ell;
        dwrite_factory_->CreateEllipsisTrimmingSign(fmt_ui_small_.Get(), ell.GetAddressOf());
        fmt_ui_small_->SetTrimming(&tr, ell.Get());
        fmt_ui_small_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    return true;
}

bool EncartaApp::create_device_resources() {
    if (hwnd_rt_) return true;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        std::max<UINT32>(1, rc.right - rc.left),
        std::max<UINT32>(1, rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties();
    rt_props.dpiX = dpi_;
    rt_props.dpiY = dpi_;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwnd_props = D2D1::HwndRenderTargetProperties(hwnd_, sz);

    if (FAILED(d2d_factory_->CreateHwndRenderTarget(rt_props, hwnd_props, hwnd_rt_.GetAddressOf()))) {
        return false;
    }
    hwnd_rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    gpu_bitmaps_.clear();
    motion_frame_bmp_.Reset();
    motion_bmp_dirty_ = true;
    frac_mand_bmp_.Reset();
    frac_mand_dirty_ = true;
    cached_brush_.Reset();
    cached_brush_rt_ = nullptr;
    return true;
}

void EncartaApp::discard_device_resources() {
    gpu_bitmaps_.clear();
    motion_frame_bmp_.Reset();
    motion_bmp_dirty_ = true;
    frac_mand_bmp_.Reset();
    frac_mand_dirty_ = true;
    cached_brush_.Reset();
    cached_brush_rt_ = nullptr;
    hwnd_rt_.Reset();
}

ComPtr<ID2D1Bitmap> EncartaApp::create_d2d_bitmap(ID2D1RenderTarget* rt, const ImageBGRA& img) {
    if (!rt || !img.valid()) return nullptr;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(img.width), static_cast<UINT32>(img.height)),
            img.pixels.data(),
            static_cast<UINT32>(img.width * 4),
            props,
            bmp.GetAddressOf()))) {
        return nullptr;
    }
    return bmp;
}

bool EncartaApp::open_database(const std::filesystem::path& path) {
    audio_.stop();
    {
        std::lock_guard<std::mutex> ql(queue_mutex_);
        decode_queue_.clear();
        pending_keys_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(img_mutex_);
        decoded_images_.clear();
        failed_images_.clear();
    }
    gpu_bitmaps_.clear();
    motion_frame_bmp_.Reset();
    motion_open_ = false;
    motion_playing_ = false;
    avi_player_.close();
    mmm_player_.close();
    history_.clear();
    history_pos_ = -1;
    has_article_ = false;
    para_layouts_.clear();
    lightbox_open_ = false;

    if (!db_.open(path)) return false;

    // Load authentic UI WAV sound effects from ENCART95.EXE
    db_.load_ui_wave(32762, ui_click_wav_);
    db_.load_ui_wave(32767, ui_intro_wav_);

    // Load authentic 1995 cover graphic for Home Showcase
    ImageBGRA cov;
    if (db_.load_hilite_image("cnewcove.dib", cov)) {
        cover_key_ = "hilite:cnewcove";
        std::lock_guard<std::mutex> lock(img_mutex_);
        decoded_images_[cover_key_] = std::move(cov);
    }

    refresh_pinpointer();
    refresh_gallery();
    refresh_highlights();
    select_anatomy_system(0);

    // Initialize World Atlas & Historical Timeline defaults
    if (db_.atlas().is_open()) {
        atlas_search_text_.clear();
        atlas_refresh_search();
        atlas_select_map(db_.atlas().default_globe_map_idx());
    }
    if (db_.timeline().is_open()) {
        timeline_scroll_x_ = 0.0f;
        timeline_selected_hs_ = -1;
        has_timeline_essay_ = false;
        timeline_active_tmap_.clear();
        timeline_jump_to_year(-450); // Classical Greece / Rome era with rich artwork & historical maps
    }
    if (db_.mindmaze().is_open()) {
        mm_phase_ = MindMazePhase::Title;
        mm_has_active_quest_ = false;
        mm_used_questions_.assign(db_.mindmaze().question_count(), false);
        mm_clue_return_active_ = false;
    }

    if (hwnd_) {
        std::wstring title = L"Microsoft Encarta '95 Remaster  —  " + path.filename().wstring();
        SetWindowTextW(hwnd_, title.c_str());
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return true;
}

void EncartaApp::prompt_open_iso() {
    wchar_t file_buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Encarta 95 Disc Image (*.iso)\0*.iso\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"Select Microsoft Encarta 95 disk01.iso";
    if (GetOpenFileNameW(&ofn)) {
        open_database(file_buf);
    }
}

void EncartaApp::play_ui_click() {
    if (!ui_click_wav_.empty() && launch_opts_.screenshot_path.empty()) {
        audio_.play_sfx_wav(ui_click_wav_.data(), ui_click_wav_.size());
    }
}

void EncartaApp::refresh_pinpointer() {
    if (!db_.is_open()) {
        pinpointer_results_.clear();
        return;
    }
    std::string q = wide_to_utf8(search_text_);
    if (full_text_mode_ && q.size() >= 2) {
        pinpointer_results_ = db_.search_full_text(q, active_cat_grp_, 120);
    } else {
        pinpointer_results_ = db_.search_pinpointer(q, active_cat_grp_, active_media_filter_, 500);
    }
    sidebar_scroll_ = 0.0f;
}

void EncartaApp::refresh_gallery() {
    if (!db_.is_open()) {
        gallery_results_.clear();
        return;
    }
    clear_pending_normal_decodes();
    gallery_results_ = db_.search_gallery(wide_to_utf8(gallery_query_), gallery_filter_, 8000);
    gallery_scroll_ = 0.0f;
}

void EncartaApp::navigate_to_article(uint32_t topic_id, bool push_history) {
    if (!db_.is_open() || topic_id >= db_.article_count()) return;

    ArticleContent loaded;
    if (!db_.load_article(topic_id, loaded)) return;

    // Load MEDIA.M12 captions for the first 12 embedded media items immediately
    for (size_t i = 0; i < loaded.media.size() && i < 12; ++i) {
        db_.load_media_caption(loaded.media[i]);
    }

    current_article_ = std::move(loaded);
    has_article_ = true;
    view_mode_ = ViewMode::Article;
    article_scroll_ = 0.0f;
    rail_scroll_ = 0.0f;
    last_body_width_ = 0.0f;
    para_layouts_.clear();
    lightbox_open_ = false;

    if (push_history) {
        if (history_pos_ + 1 < static_cast<int>(history_.size())) {
            history_.resize(history_pos_ + 1);
        }
        if (history_.empty() || history_.back() != topic_id) {
            history_.push_back(topic_id);
            history_pos_ = static_cast<int>(history_.size()) - 1;
        }
    }

    // Load category watermark from WTRMARK.DLL
    watermark_key_ = "wm:" + std::to_string(current_article_.primary_cat) + "_" + std::to_string(current_article_.primary_subcat);
    bool have_wm = false;
    {
        std::lock_guard<std::mutex> lock(img_mutex_);
        have_wm = decoded_images_.count(watermark_key_) > 0;
    }
    if (!have_wm) {
        ImageBGRA wm;
        if (db_.load_category_watermark(current_article_.primary_cat, current_article_.primary_subcat, wm)) {
            // Make white background transparent so watermark blends seamlessly onto both Parchment & Dark surfaces!
            for (size_t i = 0; i + 3 < wm.pixels.size(); i += 4) {
                int lum = (wm.pixels[i] + wm.pixels[i + 1] + wm.pixels[i + 2]) / 3;
                int inv = 255 - lum;
                if (inv < 8) {
                    wm.pixels[i] = wm.pixels[i + 1] = wm.pixels[i + 2] = wm.pixels[i + 3] = 0;
                } else {
                    uint8_t alpha = static_cast<uint8_t>(std::min(255, inv * 3));
                    // Premultiply monochrome teal-gold tint!
                    uint8_t b = static_cast<uint8_t>((130 * alpha) / 255);
                    uint8_t g = static_cast<uint8_t>((145 * alpha) / 255);
                    uint8_t r = static_cast<uint8_t>((115 * alpha) / 255);
                    wm.pixels[i + 0] = b;
                    wm.pixels[i + 1] = g;
                    wm.pixels[i + 2] = r;
                    wm.pixels[i + 3] = alpha;
                }
            }
            std::lock_guard<std::mutex> lock(img_mutex_);
            decoded_images_[watermark_key_] = std::move(wm);
        }
    }

    // Eagerly queue all media cards for this article with high priority (including live AVI/MMM previews!)
    clear_pending_normal_decodes();
    int scale = remaster_2x_ ? 2 : 1;
    for (const auto& m : current_article_.media) {
        bool has_visual = !m.stream_name.empty() ||
                          ((m.kind == MediaKind::Video || m.kind == MediaKind::Animation) && !m.audio_stream.empty());
        if (has_visual) {
            std::string key = "card:" + m.r_id + ":" + (m.stream_name.empty() ? m.audio_stream : m.stream_name) + ":" + std::to_string(scale);
            enqueue_media_decode(key, m, false, scale, remaster_2x_, true);
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::navigate_back() {
    if (history_pos_ > 0) {
        --history_pos_;
        navigate_to_article(history_[history_pos_], false);
    }
}

void EncartaApp::navigate_forward() {
    if (history_pos_ + 1 < static_cast<int>(history_.size())) {
        ++history_pos_;
        navigate_to_article(history_[history_pos_], false);
    }
}

void EncartaApp::navigate_random() {
    if (!db_.is_open() || db_.article_count() == 0) return;
    static std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<uint32_t> dist(0, static_cast<uint32_t>(db_.article_count() - 1));
    for (int tries = 0; tries < 20; ++tries) {
        uint32_t id = dist(rng);
        auto* s = db_.get_summary(id);
        if (s && !s->title.empty()) {
            navigate_to_article(id, true);
            return;
        }
    }
}

void EncartaApp::start_decode_worker() {
    if (decode_worker_.joinable()) return;
    worker_stop_.store(false);
    decode_worker_ = std::thread([this]() {
        while (!worker_stop_.load()) {
            DecodeJob job;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                queue_cv_.wait(lock, [this]() { return worker_stop_.load() || !decode_queue_.empty(); });
                if (worker_stop_.load()) break;
                job = std::move(decode_queue_.front());
                decode_queue_.pop_front();
            }

            active_decodes_.fetch_add(1);
            ImageBGRA img;
            bool ok = db_.is_open() && db_.load_media_image(job.ref, img, job.prefer_thumb, job.scale, job.restore) && img.valid();

            {
                std::lock_guard<std::mutex> il(img_mutex_);
                if (ok) {
                    // Gently bound cache size for gallery thumbnails so browsing all 7,953 items stays lean
                    if (decoded_images_.size() > 640) {
                        size_t removed = 0;
                        for (auto it = decoded_images_.begin(); it != decoded_images_.end() && removed < 160; ) {
                            if (it->first.rfind("gthumb:", 0) == 0 && it->first != job.key) {
                                it = decoded_images_.erase(it);
                                ++removed;
                            } else {
                                ++it;
                            }
                        }
                    }
                    decoded_images_[job.key] = std::move(img);
                } else {
                    failed_images_.insert(job.key);
                }
            }

            {
                std::lock_guard<std::mutex> ql(queue_mutex_);
                pending_keys_.erase(job.key);
            }
            active_decodes_.fetch_sub(1);

            if (hwnd_) PostMessageW(hwnd_, WM_APP_MEDIA_READY, 0, 0);
        }
    });
}

void EncartaApp::stop_decode_worker() {
    worker_stop_.store(true);
    queue_cv_.notify_all();
    if (decode_worker_.joinable()) {
        decode_worker_.join();
    }
}

void EncartaApp::clear_pending_normal_decodes() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    std::deque<DecodeJob> kept;
    for (auto& j : decode_queue_) {
        if (j.high_priority) {
            kept.push_back(std::move(j));
        } else {
            pending_keys_.erase(j.key);
        }
    }
    decode_queue_ = std::move(kept);
}

void EncartaApp::enqueue_media_decode(const std::string& key, const MediaRef& ref, bool prefer_thumb, int scale, bool restore, bool high_priority) {
    bool has_visual = !ref.stream_name.empty() ||
                      ((ref.kind == MediaKind::Video || ref.kind == MediaKind::Animation) && !ref.audio_stream.empty());
    if (key.empty() || !has_visual) return;
    {
        std::lock_guard<std::mutex> il(img_mutex_);
        if (decoded_images_.count(key) > 0 || failed_images_.count(key) > 0) return;
    }
    {
        std::lock_guard<std::mutex> ql(queue_mutex_);
        if (pending_keys_.count(key) > 0) return;

        // If user scrolls quickly through Gallery, drop OLDEST stale off-screen normal jobs so current viewport decodes instantly
        if (!high_priority && decode_queue_.size() > 36) {
            for (auto it = decode_queue_.begin(); it != decode_queue_.end() && decode_queue_.size() > 24; ) {
                if (!it->high_priority) {
                    pending_keys_.erase(it->key);
                    it = decode_queue_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        pending_keys_.insert(key);
        DecodeJob job{key, ref, prefer_thumb, scale, restore, high_priority};
        if (high_priority) decode_queue_.push_front(std::move(job));
        else decode_queue_.push_back(std::move(job));
    }
    queue_cv_.notify_one();
}

void EncartaApp::open_lightbox(const MediaRef& ref, uint32_t linked_article_id) {
    lightbox_ref_ = ref;
    if (lightbox_ref_.caption.empty()) {
        db_.load_media_caption(lightbox_ref_);
    }
    lightbox_article_id_ = linked_article_id;
    lightbox_zoom_2x_ = false;
    lightbox_open_ = true;

    int scale = remaster_2x_ ? 2 : 1;
    lightbox_img_key_ = "card:" + ref.r_id + ":" + ref.stream_name + ":" + std::to_string(scale);

    if (!ref.stream_name.empty()) {
        enqueue_media_decode(lightbox_img_key_, ref, false, scale, remaster_2x_, true);
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::close_lightbox() {
    lightbox_open_ = false;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::play_media_audio(const MediaRef& ref) {
    std::vector<uint8_t> bytes;
    bool is_midi = false;
    if (!db_.load_media_audio(ref, bytes, is_midi)) return;
    if (is_midi) {
        audio_.play_midi(bytes.data(), bytes.size(), ref.title);
    } else {
        audio_.play_wav(bytes.data(), bytes.size(), ref.title);
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::play_hilite_audio(const std::string& wav_name, const std::string& title) {
    if (!db_.is_open() || wav_name.empty()) return;
    std::vector<uint8_t> wav;
    if (db_.load_hilite_audio(wav_name, wav)) {
        audio_.play_wav(wav.data(), wav.size(), title);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void EncartaApp::refresh_highlights() {
    hilite_indices_.clear();
    const auto& slides = db_.highlight_slides();
    for (size_t i = 0; i < slides.size(); ++i) {
        if (hilite_cat_filter_.empty() || slides[i].category == hilite_cat_filter_) {
            hilite_indices_.push_back(i);
        }
    }
    if (hilite_selected_pos_ >= hilite_indices_.size()) {
        hilite_selected_pos_ = 0;
    }
    hilite_strip_scroll_ = 0.0f;
}

void EncartaApp::select_anatomy_system(size_t sys_idx) {
    if (db_.anatomy_systems().empty()) return;
    anatomy_sys_idx_ = std::min(sys_idx, db_.anatomy_systems().size() - 1);
    anatomy_plate_idx_ = 0;
    anatomy_plate_scroll_ = 0.0f;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::open_motion_player(const MediaRef& ref, uint32_t linked_article_id) {
    close_motion_player();
    lightbox_open_ = false;

    motion_ref_ = ref;
    if (motion_ref_.caption.empty()) {
        db_.load_media_caption(motion_ref_);
    }
    motion_article_id_ = linked_article_id;

    bool ok = false;
    if (ref.kind == MediaKind::Video) {
        std::vector<uint8_t> avi;
        if (db_.load_video_bytes(ref, avi) && avi_player_.open(std::move(avi), db_.indeo3_tables())) {
            motion_is_video_ = true;
            ok = true;
        }
    } else if (ref.kind == MediaKind::Animation) {
        std::vector<uint8_t> mmm, wav;
        if (db_.load_animation_bytes(ref, mmm, wav) && mmm_player_.open(mmm, wav)) {
            motion_is_video_ = false;
            ok = true;
        }
    }
    if (!ok) return;

    motion_open_ = true;
    motion_frame_idx_ = 0;
    motion_elapsed_sec_ = 0.0;
    motion_last_tick_ = std::chrono::steady_clock::now();
    motion_playing_ = true;

    render_current_motion_frame();

    // Start synchronized PCM soundtrack (AVI 01wb or paired MMM WAV) unless capturing unattended screenshot
    if (launch_opts_.screenshot_path.empty()) {
        if (motion_is_video_ && avi_player_.has_audio()) {
            audio_.play_pcm(avi_player_.audio(), motion_ref_.title, 0.0);
        } else if (!motion_is_video_ && mmm_player_.has_audio()) {
            audio_.play_pcm(mmm_player_.audio(), motion_ref_.title, 0.0);
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::close_motion_player() {
    if (motion_open_) {
        audio_.stop();
        avi_player_.close();
        mmm_player_.close();
        motion_frame_bmp_.Reset();
        motion_frame_bgra_ = {};
        motion_open_ = false;
        motion_playing_ = false;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void EncartaApp::render_current_motion_frame() {
    if (!motion_open_) return;
    ImageBGRA frame;
    bool ok = motion_is_video_
        ? avi_player_.decode_frame(motion_frame_idx_, frame, remaster_2x_)
        : mmm_player_.render_frame(motion_frame_idx_, frame, remaster_2x_);
    if (ok && frame.valid()) {
        motion_frame_bgra_ = std::move(frame);
        motion_bmp_dirty_ = true;
    }
}

void EncartaApp::toggle_motion_play() {
    if (!motion_open_) return;
    size_t total = motion_is_video_ ? avi_player_.frame_count() : mmm_player_.frame_count();
    if (!motion_playing_ && motion_frame_idx_ + 1 >= total) {
        seek_motion_to(0);
    }
    motion_playing_ = !motion_playing_;
    motion_last_tick_ = std::chrono::steady_clock::now();

    bool has_aud = motion_is_video_ ? avi_player_.has_audio() : mmm_player_.has_audio();
    if (has_aud) {
        if (motion_playing_) {
            if (audio_.is_playing() && audio_.is_paused()) {
                audio_.toggle_pause();
            } else {
                const auto& pcm = motion_is_video_ ? avi_player_.audio() : mmm_player_.audio();
                audio_.play_pcm(pcm, motion_ref_.title, motion_elapsed_sec_);
            }
        } else {
            if (audio_.is_playing() && !audio_.is_paused()) {
                audio_.toggle_pause();
            }
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::seek_motion_to(size_t frame_idx) {
    if (!motion_open_) return;
    size_t total = motion_is_video_ ? avi_player_.frame_count() : mmm_player_.frame_count();
    double fps = motion_is_video_ ? avi_player_.fps() : mmm_player_.fps();
    if (total == 0) return;
    motion_frame_idx_ = std::min(frame_idx, total - 1);
    motion_elapsed_sec_ = (fps > 0.0) ? static_cast<double>(motion_frame_idx_) / fps : 0.0;
    motion_last_tick_ = std::chrono::steady_clock::now();
    render_current_motion_frame();

    if (motion_playing_ && launch_opts_.screenshot_path.empty()) {
        bool has_aud = motion_is_video_ ? avi_player_.has_audio() : mmm_player_.has_audio();
        if (has_aud) {
            const auto& pcm = motion_is_video_ ? avi_player_.audio() : mmm_player_.audio();
            audio_.play_pcm(pcm, motion_ref_.title, motion_elapsed_sec_);
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::tick_motion_player() {
    if (!motion_open_ || !motion_playing_) return;
    size_t total = motion_is_video_ ? avi_player_.frame_count() : mmm_player_.frame_count();
    double fps = motion_is_video_ ? avi_player_.fps() : mmm_player_.fps();
    if (total == 0 || fps <= 0.0) return;

    auto now = std::chrono::steady_clock::now();
    double dt = std::chrono::duration<double>(now - motion_last_tick_).count();
    motion_last_tick_ = now;
    dt = std::clamp(dt, 0.0, 0.2);

    bool has_aud = motion_is_video_ ? avi_player_.has_audio() : mmm_player_.has_audio();
    if (has_aud && audio_.is_playing() && !audio_.is_paused()) {
        motion_elapsed_sec_ = audio_.position_seconds();
    } else {
        motion_elapsed_sec_ += dt;
    }

    size_t target = static_cast<size_t>(std::floor(motion_elapsed_sec_ * fps));
    if (target >= total) {
        motion_frame_idx_ = total - 1;
        motion_playing_ = false;
        render_current_motion_frame();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (target != motion_frame_idx_) {
        motion_frame_idx_ = target;
        render_current_motion_frame();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void EncartaApp::rebuild_article_layouts(float body_width) {
    if (!has_article_ || body_width < 120.0f) return;
    if (std::fabs(body_width - last_body_width_) < 1.0f && !para_layouts_.empty()) return;

    last_body_width_ = body_width;
    para_layouts_.clear();
    para_layouts_.reserve(current_article_.paragraphs.size());

    const auto& fonts = db_.fonts();
    float cur_y = 0.0f;

    for (const auto& para : current_article_.paragraphs) {
        ParaLayout pl;
        if (para.plain_text.empty()) {
            pl.y_offset = cur_y;
            pl.height = 0.0f;
            para_layouts_.push_back(std::move(pl));
            continue;
        }

        // Assemble full paragraph text + exact character ranges
        std::wstring full_text;
        struct RangeStyle {
            uint32_t start, len;
            int font_id;
            bool is_link;
            uint32_t target_tid;
        };
        std::vector<RangeStyle> ranges;
        for (const auto& r : para.runs) {
            uint32_t st = static_cast<uint32_t>(full_text.size());
            full_text += r.text;
            uint32_t ln = static_cast<uint32_t>(full_text.size()) - st;
            if (ln > 0) {
                ranges.push_back({st, ln, r.font_id, r.is_link, r.link_topic_id});
                if (r.is_link && r.link_topic_id != 0xFFFFFFFFu) {
                    pl.links.push_back({st, ln, r.link_topic_id});
                }
            }
        }
        if (full_text.empty()) {
            pl.y_offset = cur_y;
            pl.height = 0.0f;
            para_layouts_.push_back(std::move(pl));
            continue;
        }

        IDWriteTextFormat* base_fmt = para.is_heading
            ? (para.heading_level == 1 ? fmt_h1_.Get() : fmt_h2_.Get())
            : fmt_body_.Get();

        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(dwrite_factory_->CreateTextLayout(
                full_text.c_str(), static_cast<UINT32>(full_text.size()),
                base_fmt, body_width, 10000.0f, layout.GetAddressOf()))) {
            // Set comfortable modern editorial line spacing
            if (!para.is_heading) {
                layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.42f, 1.1f);
            }

            // Apply authentic Encarta 95 per-run formatting (bold headwords, italics, MS Reference 1/2, links)
            for (const auto& rs : ranges) {
                DWRITE_TEXT_RANGE tr{rs.start, rs.len};
                if (!para.is_heading && rs.font_id >= 0 && rs.font_id < static_cast<int>(fonts.size())) {
                    const auto& fd = fonts[rs.font_id];
                    if (fd.is_symbol_font) {
                        layout->SetFontFamilyName(fd.face_name.c_str(), tr);
                    }
                    if (fd.weight >= 600) {
                        layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, tr);
                    }
                    if (fd.italic) {
                        layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, tr);
                    }
                }
                if (rs.is_link && rs.target_tid != 0xFFFFFFFFu) {
                    layout->SetUnderline(TRUE, tr);
                    layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, tr);
                }
            }

            DWRITE_TEXT_METRICS tm{};
            layout->GetMetrics(&tm);
            if (para.is_heading && cur_y > 0.0f) {
                cur_y += (para.heading_level == 1) ? 20.0f : 12.0f;
            }
            pl.layout = std::move(layout);
            pl.y_offset = cur_y;
            pl.height = tm.height;
            cur_y += tm.height + (para.is_heading ? 8.0f : 14.0f);
        }
        para_layouts_.push_back(std::move(pl));
    }
    article_total_h_ = cur_y + 80.0f;
}

// ============================================================================
// Drawing Helpers & Main Render Pipeline
// ============================================================================

ID2D1SolidColorBrush* EncartaApp::brush(ID2D1RenderTarget* rt, D2D1_COLOR_F col) {
    if (!cached_brush_ || cached_brush_rt_ != rt) {
        cached_brush_.Reset();
        rt->CreateSolidColorBrush(col, cached_brush_.GetAddressOf());
        cached_brush_rt_ = rt;
    } else {
        cached_brush_->SetColor(col);
    }
    return cached_brush_.Get();
}

void EncartaApp::draw_rounded_box(ID2D1RenderTarget* rt, D2D1_RECT_F r, float radius, D2D1_COLOR_F fill, D2D1_COLOR_F stroke, float stroke_w) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    if (fill.a > 0.001f) rt->FillRoundedRectangle(rr, brush(rt, fill));
    if (stroke.a > 0.001f && stroke_w > 0.0f) rt->DrawRoundedRectangle(rr, brush(rt, stroke), stroke_w);
}

void EncartaApp::draw_text(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r, D2D1_COLOR_F col) {
    if (!fmt || s.empty()) return;
    rt->DrawTextW(s.c_str(), static_cast<UINT32>(s.size()), fmt, r, brush(rt, col), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void EncartaApp::draw_ply2_overlay(ID2D1RenderTarget* rt, const Ply2Object& geom, D2D1_RECT_F dst, int src_w, int src_h,
                                   D2D1_COLOR_F fill, D2D1_COLOR_F stroke, float stroke_w) {
    if (!rt || src_w <= 0 || src_h <= 0) return;
    float sx = (dst.right - dst.left) / static_cast<float>(src_w);
    float sy = (dst.bottom - dst.top) / static_cast<float>(src_h);
    auto map_pt = [&](float px, float py) -> D2D1_POINT_2F {
        return D2D1::Point2F(dst.left + px * sx, dst.top + py * sy);
    };

    if (geom.shape_type == 0) {
        D2D1_RECT_F r = D2D1::RectF(
            dst.left + geom.x1 * sx, dst.top + geom.y1 * sy,
            dst.left + geom.x2 * sx, dst.top + geom.y2 * sy);
        if (fill.a > 0.001f) rt->FillRectangle(r, brush(rt, fill));
        if (stroke.a > 0.001f && stroke_w > 0.0f) rt->DrawRectangle(r, brush(rt, stroke), stroke_w);
    } else if (geom.shape_type == 1) {
        float rx = std::max(5.0f, geom.radius * sx);
        float ry = std::max(5.0f, geom.radius * sy);
        D2D1_ELLIPSE e = D2D1::Ellipse(map_pt(static_cast<float>(geom.cx), static_cast<float>(geom.cy)), rx, ry);
        if (fill.a > 0.001f) rt->FillEllipse(e, brush(rt, fill));
        if (stroke.a > 0.001f && stroke_w > 0.0f) rt->DrawEllipse(e, brush(rt, stroke), stroke_w);
    } else if (geom.shape_type == 2 && geom.points.size() >= 3 && d2d_factory_) {
        ComPtr<ID2D1PathGeometry> path;
        if (SUCCEEDED(d2d_factory_->CreatePathGeometry(path.GetAddressOf()))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(path->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(map_pt(static_cast<float>(geom.points[0].x), static_cast<float>(geom.points[0].y)),
                                  D2D1_FIGURE_BEGIN_FILLED);
                for (size_t i = 1; i < geom.points.size(); ++i) {
                    sink->AddLine(map_pt(static_cast<float>(geom.points[i].x), static_cast<float>(geom.points[i].y)));
                }
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                if (fill.a > 0.001f) rt->FillGeometry(path.Get(), brush(rt, fill));
                if (stroke.a > 0.001f && stroke_w > 0.0f) rt->DrawGeometry(path.Get(), brush(rt, stroke), stroke_w);
            }
        }
    }
}

void EncartaApp::atlas_select_map(int map_idx_1based, int highlight_feature_idx) {
    if (!db_.atlas().is_open()) return;
    if (!db_.atlas().get_map(map_idx_1based)) return;

    atlas_map_idx_ = map_idx_1based;
    atlas_hover_hs_ = -1;
    atlas_selected_hs_ = -1;
    atlas_places_scroll_ = 0.0f;
    db_.atlas().load_map_hotspots(map_idx_1based, atlas_hotspots_, atlas_src_w_, atlas_src_h_);

    if (highlight_feature_idx >= 0) {
        for (int i = 0; i < static_cast<int>(atlas_hotspots_.size()); ++i) {
            if (atlas_hotspots_[i].feature_idx == highlight_feature_idx) {
                atlas_selected_hs_ = i;
                break;
            }
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::atlas_refresh_search() {
    if (!db_.atlas().is_open()) {
        atlas_search_results_.clear();
        return;
    }
    atlas_search_results_ = db_.atlas().search_features(wide_to_utf8(atlas_search_text_), 300);
    atlas_search_scroll_ = 0.0f;
}

void EncartaApp::atlas_play_pronunciation(const std::string& wav_stream, const std::string& place_name) {
    if (wav_stream.empty() || !db_.atlas().is_open()) return;
    std::vector<uint8_t> wbytes;
    if (db_.atlas().load_pronunciation_wav(wav_stream, wbytes)) {
        audio_.play_wav(wbytes.data(), wbytes.size(), "Pronunciation: " + place_name);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void EncartaApp::timeline_select_hotspot(int hs_idx, bool center_on_mural) {
    const auto& tl = db_.timeline();
    if (!tl.is_open() || hs_idx < 0 || hs_idx >= static_cast<int>(tl.hotspots().size())) return;

    timeline_selected_hs_ = hs_idx;
    timeline_essay_scroll_ = 0.0f;
    const auto& hs = tl.hotspots()[static_cast<size_t>(hs_idx)];
    timeline_active_tmap_ = hs.tmap_stream;

    TimelineEssay loaded;
    if (hs.timeline_ctx_id != 0 && tl.load_essay(hs.timeline_ctx_id, loaded)) {
        timeline_essay_ = std::move(loaded);
        has_timeline_essay_ = true;
    } else {
        timeline_essay_ = {};
        timeline_essay_.title = hs.title;
        has_timeline_essay_ = false;
    }

    if (center_on_mural) {
        float view_w = (timeline_mural_rect_.right > timeline_mural_rect_.left + 100.0f)
            ? (timeline_mural_rect_.right - timeline_mural_rect_.left)
            : std::max(720.0f, dip_w_ - (sidebar_open_ ? kSidebarW : 0.0f) - 44.0f);
        float max_sx = std::max(0.0f, static_cast<float>(TimelineEngine::kPanoramaWidth) - view_w);
        timeline_scroll_x_ = std::clamp(hs.center_x - view_w * 0.5f, 0.0f, max_sx);
    }

    // Smoothly bring the matching Chronology entry into view in the left event list!
    const auto& evs = tl.events();
    for (size_t i = 0; i < evs.size(); ++i) {
        if (evs[i].hotspot_idx == hs_idx ||
            (hs.timeline_ctx_id != 0 && evs[i].timeline_ctx_id == hs.timeline_ctx_id)) {
            float row_y = static_cast<float>(i) * 28.0f;
            float vis_h = (timeline_events_rect_.bottom > timeline_events_rect_.top + 60.0f)
                ? (timeline_events_rect_.bottom - timeline_events_rect_.top - 42.0f)
                : 260.0f;
            timeline_events_scroll_ = std::max(0.0f, row_y - vis_h * 0.35f);
            break;
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::timeline_jump_to_year(int32_t year) {
    const auto& tl = db_.timeline();
    if (!tl.is_open()) return;

    float target_x = tl.year_to_x(year);
    float view_w = (timeline_mural_rect_.right > timeline_mural_rect_.left + 100.0f)
        ? (timeline_mural_rect_.right - timeline_mural_rect_.left)
        : std::max(720.0f, dip_w_ - (sidebar_open_ ? kSidebarW : 0.0f) - 44.0f);
    float max_sx = std::max(0.0f, static_cast<float>(TimelineEngine::kPanoramaWidth) - view_w);
    timeline_scroll_x_ = std::clamp(target_x - view_w * 0.50f, 0.0f, max_sx);

    // Select the closest essay hotspot near `target_x` (prefer one with a TMAP or essay!)
    int best_idx = -1;
    float best_score = 1e18f;
    for (int i = 0; i < static_cast<int>(tl.hotspots().size()); ++i) {
        const auto& hs = tl.hotspots()[static_cast<size_t>(i)];
        if (hs.timeline_ctx_id == 0) continue;
        float dist = std::fabs(hs.center_x - target_x);
        float score = dist - (!hs.tmap_stream.empty() ? 80.0f : 0.0f);
        if (score < best_score) {
            best_score = score;
            best_idx = i;
        }
    }
    if (best_idx >= 0) {
        timeline_select_hotspot(best_idx, false);
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ============================================================================
// Milestone 4: MindMaze Castle Trivia Game Controller
// ============================================================================

void EncartaApp::mm_play_sfx(const std::string& wav_name) {
    if (!mm_sfx_enabled_ || !launch_opts_.screenshot_path.empty() || !db_.mindmaze().is_open()) return;
    std::vector<uint8_t> raw;
    if (db_.mindmaze().load_sfx_wav(wav_name, raw)) {
        audio_.play_sfx_wav(raw.data(), raw.size());
    }
}

void EncartaApp::mm_play_music(const std::string& mid_name) {
    if (!mm_music_enabled_ || !launch_opts_.screenshot_path.empty() || !db_.mindmaze().is_open()) return;
    std::vector<uint8_t> mid;
    if (db_.mindmaze().load_midi_track(mid_name, mid)) {
        audio_.play_midi(mid.data(), mid.size(), "MindMaze — " + mid_name);
    }
}

void EncartaApp::mm_start_new_game(bool enter_atrium) {
    if (!db_.mindmaze().is_open()) return;
    mm_has_active_quest_ = true;
    mm_score_ = 0;
    mm_last_rank_idx_ = 0;
    mm_matches_ = 10;
    mm_answered_total_ = 0;
    mm_answered_correct_ = 0;
    mm_floor_level_ = 1;
    mm_painting_cat_override_ = -1;
    mm_dialogue_open_ = false;
    mm_award_banner_.clear();
    mm_clue_return_active_ = false;
    mm_active_q_ = nullptr;
    mm_used_questions_.assign(db_.mindmaze().question_count(), false);

    // Seed RNG freshly in interactive runs, deterministic in headless screenshot mode!
    if (launch_opts_.screenshot_path.empty()) {
        mm_rng_ = static_cast<uint32_t>(GetTickCount64() ^ 0x1995CAFEu);
    } else {
        mm_rng_ = 0x1995BEEFu;
    }

    if (enter_atrium) {
        mm_phase_ = MindMazePhase::Atrium;
        mm_play_music("ATRIUM.MID");
    } else {
        mm_enter_floor(1);
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_enter_floor(int level_1based) {
    if (!db_.mindmaze().is_open()) return;
    mm_floor_level_ = std::clamp(level_1based, 1, 3);
    mm_matches_ = 10;
    mm_painting_cat_override_ = -1;
    mm_dialogue_open_ = false;
    mm_active_q_ = nullptr;
    mm_hover_hotspot_ = -1;

    db_.mindmaze().generate_floor(mm_floor_level_, mm_rng_, mm_grid_, mm_room_x_, mm_room_y_, mm_tower_x_, mm_tower_y_);
    mm_phase_ = MindMazePhase::Exploring;
    mm_rebuild_current_room();

    if (mm_floor_level_ == 1) mm_play_music("BGLOOP1.MID");
    else if (mm_floor_level_ == 2) mm_play_music("BGLOOP2.MID");
    else mm_play_music("BGLOOP3.MID");
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_rebuild_current_room() {
    if (!db_.mindmaze().is_open()) return;
    const auto& room = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];
    int scale = remaster_2x_ ? 2 : 1;
    ++mm_room_version_;
    mm_room_bmp_key_ = "mm_room:" + std::to_string(mm_room_version_) + ":" + std::to_string(scale);

    ImageBGRA composed;
    if (db_.mindmaze().compose_room_image(room, composed, mm_room_hotspots_, remaster_2x_)) {
        std::lock_guard<std::mutex> lock(img_mutex_);
        // Evict previous room buffers so memory stays razor-lean
        for (auto it = decoded_images_.begin(); it != decoded_images_.end(); ) {
            if (it->first.rfind("mm_room:", 0) == 0) it = decoded_images_.erase(it);
            else ++it;
        }
        decoded_images_[mm_room_bmp_key_] = std::move(composed);
    }
    for (auto it = gpu_bitmaps_.begin(); it != gpu_bitmaps_.end(); ) {
        if (it->first.rfind("mm_room:", 0) == 0) it = gpu_bitmaps_.erase(it);
        else ++it;
    }
}

void EncartaApp::mm_enter_room(int rx, int ry, bool play_footstep) {
    if (rx < 0 || rx >= MindMazeEngine::kGridSize || ry < 0 || ry >= MindMazeEngine::kGridSize) return;
    auto& room = mm_grid_[ry * MindMazeEngine::kGridSize + rx];
    if (!room.exists) return;

    mm_room_x_ = rx;
    mm_room_y_ = ry;
    room.visited = true;
    room.revealed = true;
    mm_dialogue_open_ = false;
    mm_hover_hotspot_ = -1;
    mm_painting_cat_override_ = -1;

    if (play_footstep) {
        int step_num = 1 + (static_cast<int>(mm_rng_ = mm_rng_ * 1664525u + 1013904223u) & 3);
        mm_play_sfx("FOOT" + std::to_string(step_num) + ".WAV");
    }
    mm_rebuild_current_room();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_try_move(int dx, int dy, bool is_tower_ascend) {
    if (mm_phase_ != MindMazePhase::Exploring) return;
    const auto& cur = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];

    if (is_tower_ascend) {
        if (!cur.is_tower) return;
        mm_play_sfx("KNOCK.WAV");
        mm_begin_question(mm_room_x_, mm_room_y_, true);
        return;
    }

    if (dx == 0 && dy == -1 && !cur.door_n) return;
    if (dx == 0 && dy ==  1 && !cur.door_s) return;
    if (dx == 1 && dy ==  0 && !cur.door_e) return;
    if (dx == -1 && dy == 0 && !cur.door_w) return;

    int nx = mm_room_x_ + dx;
    int ny = mm_room_y_ + dy;
    if (nx < 0 || nx >= MindMazeEngine::kGridSize || ny < 0 || ny >= MindMazeEngine::kGridSize) return;
    const auto& target = mm_grid_[ny * MindMazeEngine::kGridSize + nx];
    if (!target.exists) return;

    if (target.visited) {
        // Already unlocked room — stroll freely!
        mm_enter_room(nx, ny, true);
    } else {
        // Locked door — challenge the player with a MindMaze trivia question!
        mm_play_sfx("KNOCK.WAV");
        mm_begin_question(nx, ny, false);
    }
}

void EncartaApp::mm_begin_question(int target_x, int target_y, bool is_tower_ascend) {
    int cat_to_use = (mm_painting_cat_override_ >= 0) ? mm_painting_cat_override_ : mm_cat_filter_;
    const MindMazeQuestion* q = db_.mindmaze().pick_question(cat_to_use, mm_difficulty_, mm_used_questions_, mm_rng_);
    if (!q) return;

    if (q->record_index < mm_used_questions_.size()) {
        mm_used_questions_[q->record_index] = true;
    }

    mm_active_q_ = q;
    mm_q_target_x_ = target_x;
    mm_q_target_y_ = target_y;
    mm_q_target_tower_ = is_tower_ascend;
    mm_q_solved_ = false;
    mm_q_failed_out_ = false;
    mm_q_clue_used_ = false;
    mm_q_points_max_ = 400 + mm_difficulty_ * 150 + (is_tower_ascend ? 150 : 0);
    mm_q_points_avail_ = mm_q_points_max_;
    mm_q_awarded_pts_ = 0;
    mm_q_feedback_.clear();
    mm_q_last_tick_ = std::chrono::steady_clock::now();
    for (int i = 0; i < 4; ++i) {
        mm_q_order_[i] = i;
        mm_q_eliminated_[i] = false;
    }
    // Fisher-Yates shuffle display positions so correct choice[0] lands randomly in A/B/C/D!
    for (int i = 3; i > 0; --i) {
        mm_rng_ = mm_rng_ * 1664525u + 1013904223u;
        int j = static_cast<int>((mm_rng_ >> 16) % static_cast<uint32_t>(i + 1));
        std::swap(mm_q_order_[i], mm_q_order_[j]);
    }

    mm_phase_ = MindMazePhase::Question;
    mm_play_music("QUESTION.MID");
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_submit_answer(int display_choice_idx) {
    if (mm_phase_ != MindMazePhase::Question || !mm_active_q_ || mm_q_solved_ || mm_q_failed_out_) return;
    if (display_choice_idx < 0 || display_choice_idx >= 4 || mm_q_eliminated_[display_choice_idx]) return;

    int raw_idx = mm_q_order_[display_choice_idx];
    if (raw_idx == 0) {
        // CORRECT ANSWER!
        mm_q_solved_ = true;
        mm_answered_total_++;
        mm_answered_correct_++;
        mm_q_awarded_pts_ = std::max(100, mm_q_points_avail_);
        mm_score_ += mm_q_awarded_pts_;
        mm_q_feedback_ = "Correct!  " + std::to_string(mm_q_awarded_pts_) + " points added to your score.";
        mm_play_sfx("RIGHT.WAV");

        MindMazeAward aw = MindMazeEngine::award_for_score(mm_score_);
        if (aw.rank_index > mm_last_rank_idx_) {
            mm_last_rank_idx_ = aw.rank_index;
            mm_award_banner_ = "Congratulations! You earned a new award: " + aw.rank_title + "!";
        }
    } else {
        // WRONG ANSWER — burn a match and eliminate the wrong option!
        mm_q_eliminated_[display_choice_idx] = true;
        mm_matches_ = std::max(0, mm_matches_ - 1);
        mm_q_points_avail_ = std::max(100, mm_q_points_avail_ - 100);
        mm_play_sfx("WRONG.WAV");
        if (mm_matches_ <= 0) {
            mm_answered_total_++;
            mm_q_failed_out_ = true;
            mm_q_feedback_ = "Out of matches! The correct answer was: " + mm_active_q_->choices[0].text;
        } else {
            mm_q_feedback_ = "Sorry, that answer is incorrect. Please try again! (-1 Match)";
        }
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_finish_question_and_move() {
    if (mm_phase_ != MindMazePhase::Question) return;
    mm_clue_return_active_ = false;
    mm_active_q_ = nullptr;

    if (mm_q_solved_) {
        mm_play_sfx("DOOROPEN.WAV");
        if (mm_q_target_tower_) {
            if (mm_floor_level_ < 3 && mm_score_ < 20000) {
                mm_enter_floor(mm_floor_level_ + 1);
            } else {
                mm_phase_ = MindMazePhase::Victory;
                mm_victory_page_ = 0;
                mm_play_music("FINALET.MID");
            }
        } else {
            mm_phase_ = MindMazePhase::Exploring;
            mm_enter_room(mm_q_target_x_, mm_q_target_y_, false);
            if (mm_floor_level_ == 1) mm_play_music("BGLOOP1.MID");
            else if (mm_floor_level_ == 2) mm_play_music("BGLOOP2.MID");
            else mm_play_music("BGLOOP3.MID");
        }
    } else if (mm_q_failed_out_) {
        // Whisked back to Atrium with accumulated score preserved!
        mm_phase_ = MindMazePhase::Atrium;
        mm_play_music("ATRIUM.MID");
    } else {
        mm_phase_ = MindMazePhase::Exploring;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_strike_match() {
    if (mm_phase_ != MindMazePhase::Exploring || mm_matches_ <= 1) return;
    --mm_matches_;
    mm_play_sfx((mm_matches_ & 1) ? "MATCH1.WAV" : "MATCH2.WAV");

    // Illuminate all adjacent rooms AND reveal the Tower Stairs chamber on the Mini-Map!
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            int nx = mm_room_x_ + dx, ny = mm_room_y_ + dy;
            if (nx >= 0 && nx < MindMazeEngine::kGridSize && ny >= 0 && ny < MindMazeEngine::kGridSize) {
                mm_grid_[ny * MindMazeEngine::kGridSize + nx].revealed = true;
            }
        }
    }
    mm_grid_[mm_tower_y_ * MindMazeEngine::kGridSize + mm_tower_x_].revealed = true;
    mm_dialogue_open_ = true;
    mm_dialogue_speaker_ = "Torchlight Vision";
    mm_dialogue_text_ = "Your struck match illuminates the surrounding chambers and reveals the golden Tower Stairs on your castle map!";
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::mm_lookup_clue() {
    if (!mm_active_q_) return;
    uint32_t tid = db_.resolve_context_id(mm_active_q_->choices[0].encarta_ctx_id);
    if (tid == 0xFFFFFFFFu) {
        tid = db_.find_article_by_title(mm_active_q_->choices[0].text);
    }
    if (tid == 0xFFFFFFFFu) return;

    if (!mm_q_clue_used_) {
        mm_q_clue_used_ = true;
        mm_q_points_avail_ = std::max(100, mm_q_points_avail_ - 100);
    }
    mm_clue_return_active_ = true;
    play_ui_click();
    navigate_to_article(tid, true);
}

void EncartaApp::mm_tick_timer() {
    if (view_mode_ != ViewMode::MindMaze || mm_phase_ != MindMazePhase::Question ||
        !mm_active_q_ || mm_q_solved_ || mm_q_failed_out_) {
        return;
    }
    auto now = std::chrono::steady_clock::now();
    double dt = std::chrono::duration<double>(now - mm_q_last_tick_).count();
    if (dt >= 1.0) {
        mm_q_last_tick_ = now;
        int min_floor = 150;
        if (mm_q_points_avail_ > min_floor) {
            mm_q_points_avail_ = std::max(min_floor, mm_q_points_avail_ - 10);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void EncartaApp::add_hit(bool collect, D2D1_RECT_F rect, const std::string& id, std::function<void()> cb) {
    if (collect) {
        hit_regions_.push_back({rect, id, std::move(cb)});
    }
}

void EncartaApp::paint() {
    if (!hwnd_ || !create_device_resources()) return;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    dip_w_ = (rc.right - rc.left) * 96.0f / dpi_;
    dip_h_ = (rc.bottom - rc.top) * 96.0f / dpi_;

    hwnd_rt_->BeginDraw();
    render_scene(hwnd_rt_.Get(), dip_w_, dip_h_, true);
    HRESULT hr = hwnd_rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        discard_device_resources();
    }
}

bool EncartaApp::capture_screenshot_png(const std::filesystem::path& path) {
    UINT px_w = std::max<UINT>(1280, static_cast<UINT>(std::lround(dip_w_ * dpi_ / 96.0f)));
    UINT px_h = std::max<UINT>(800, static_cast<UINT>(std::lround(dip_h_ * dpi_ / 96.0f)));

    ComPtr<IWICBitmap> wic_bmp;
    if (FAILED(wic_factory_->CreateBitmap(px_w, px_h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, wic_bmp.GetAddressOf()))) {
        return false;
    }

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_, dpi_);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(d2d_factory_->CreateWicBitmapRenderTarget(wic_bmp.Get(), props, rt.GetAddressOf()))) {
        return false;
    }
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    // Clear GPU bitmap cache temporarily since WIC RT is a distinct render target
    auto saved_gpu = std::move(gpu_bitmaps_);
    auto saved_motion_bmp = std::move(motion_frame_bmp_);
    bool saved_dirty = motion_bmp_dirty_;
    gpu_bitmaps_.clear();
    motion_frame_bmp_.Reset();
    motion_bmp_dirty_ = true;
    cached_brush_.Reset();
    cached_brush_rt_ = nullptr;

    rt->BeginDraw();
    render_scene(rt.Get(), px_w * 96.0f / dpi_, px_h * 96.0f / dpi_, false);
    rt->EndDraw();

    gpu_bitmaps_ = std::move(saved_gpu);
    motion_frame_bmp_ = std::move(saved_motion_bmp);
    motion_bmp_dirty_ = saved_dirty;
    cached_brush_.Reset();
    cached_brush_rt_ = nullptr;

    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(wic_factory_->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromFilename(path.wstring().c_str(), GENERIC_WRITE)) ||
        FAILED(wic_factory_->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.GetAddressOf())) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(frame.GetAddressOf(), nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(px_w, px_h))) {
        return false;
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppPBGRA;
    frame->SetPixelFormat(&pf);
    frame->WriteSource(wic_bmp.Get(), nullptr);
    frame->Commit();
    enc->Commit();
    return true;
}

void EncartaApp::render_scene(ID2D1RenderTarget* rt, float w, float h, bool collect_hits) {
    if (collect_hits) hit_regions_.clear();

    rt->Clear(theme_.chrome_bg);

    render_top_ribbon(rt, w, collect_hits);

    float content_y = kRibbonH;
    float bottom_pad = audio_.is_playing() ? kAudioBarH : 0.0f;
    float content_h = std::max(100.0f, h - content_y - bottom_pad);

    float main_x = 0.0f;
    if (sidebar_open_ && w >= 860.0f) {
        render_sidebar(rt, 0.0f, content_y, kSidebarW, content_h, collect_hits);
        main_x = kSidebarW;
    }
    float main_w = std::max(200.0f, w - main_x);

    if (!db_.is_open()) {
        // Prompt user to select disk01.iso
        rt->FillRectangle(D2D1::RectF(main_x, content_y, w, content_y + content_h), brush(rt, theme_.page_bg));
        float cx = main_x + main_w * 0.5f;
        float cy = content_y + content_h * 0.45f;
        draw_text(rt, L"Welcome to Microsoft Encarta '95 Remaster", fmt_title_.Get(),
                  D2D1::RectF(cx - 320, cy - 60, cx + 320, cy), theme_.text_heading);
        draw_text(rt, L"Select your Microsoft Encarta 95 disk01.iso image to launch all 26,249 articles & multimedia.",
                  fmt_body_.Get(), D2D1::RectF(cx - 320, cy + 4, cx + 320, cy + 54), theme_.text_secondary);
        D2D1_RECT_F btn = D2D1::RectF(cx - 110, cy + 68, cx + 110, cy + 108);
        draw_rounded_box(rt, btn, 8.0f, is_hovered("open_iso_big") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"Open disk01.iso...", fmt_center_.Get(), btn, rgba(0xFFFFFF));
        add_hit(collect_hits, btn, "open_iso_big", [this]() { prompt_open_iso(); });
    } else {
        switch (view_mode_) {
            case ViewMode::Home:
                render_home_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Article:
                render_article_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Gallery:
                render_gallery_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Atlas:
                render_atlas_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Timeline:
                render_timeline_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::MindMaze:
                render_mindmaze_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::InterActivities:
                render_interactivities_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Dictionary:
                render_dictionary_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Anatomy:
                render_anatomy_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Highlights:
                render_highlights_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
            case ViewMode::Categories:
                render_categories_view(rt, main_x, content_y, main_w, content_h, collect_hits);
                break;
        }
    }

    if (audio_.is_playing() && !motion_open_) {
        render_audio_bar(rt, w, h, collect_hits);
    }
    if (lightbox_open_) {
        render_lightbox(rt, w, h, collect_hits);
    }
    if (motion_open_) {
        render_motion_player(rt, w, h, collect_hits);
    }
}

void EncartaApp::render_top_ribbon(ID2D1RenderTarget* rt, float w, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(0, 0, w, kRibbonH), brush(rt, theme_.chrome_bg));
    // Signature Encarta antique gold accent hairline along bottom of ribbon
    rt->DrawLine(D2D1::Point2F(0, kRibbonH - 1.0f), D2D1::Point2F(w, kRibbonH - 1.0f), brush(rt, theme_.border), 1.0f);

    float x = 14.0f;

    // Sidebar toggle button
    D2D1_RECT_F sb_btn = D2D1::RectF(x, 12, x + 32, 44);
    draw_rounded_box(rt, sb_btn, 6.0f, is_hovered("btn_sb") ? theme_.chrome_elevated : rgba(0, 0));
    draw_text(rt, L"\u2630", fmt_center_.Get(), sb_btn, theme_.chrome_text);
    add_hit(collect_hits, sb_btn, "btn_sb", [this]() {
        sidebar_open_ = !sidebar_open_;
        last_body_width_ = 0.0f;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    x += 40.0f;

    // Brand emblem ("ENCARTA '95")
    D2D1_RECT_F brand_r = D2D1::RectF(x, 8, x + 195, 48);
    // Gold diamond monogram icon
    D2D1_RECT_F badge = D2D1::RectF(x, 15, x + 26, 41);
    draw_rounded_box(rt, badge, 6.0f, theme_.accent_teal, theme_.accent_gold, 1.5f);
    draw_text(rt, L"E", fmt_center_.Get(), badge, rgba(0xFFFFFF));
    draw_text(rt, L"ENCARTA '95", fmt_brand_.Get(), D2D1::RectF(x + 34, 8, x + 195, 48), theme_.accent_gold);
    add_hit(collect_hits, brand_r, "btn_home_brand", [this]() {
        play_ui_click();
        view_mode_ = ViewMode::Home;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    x += 192.0f;

    // Back / Forward History buttons
    auto draw_nav_btn = [&](const std::string& id, const wchar_t* glyph, bool enabled, std::function<void()> cb) {
        D2D1_RECT_F r = D2D1::RectF(x, 13, x + 30, 43);
        draw_rounded_box(rt, r, 6.0f, (enabled && is_hovered(id)) ? theme_.chrome_elevated : rgba(0, 0),
                         enabled ? theme_.border : rgba(0, 0), 1.0f);
        draw_text(rt, glyph, fmt_center_.Get(), r, enabled ? theme_.chrome_text : rgba(0x465265));
        if (enabled) add_hit(collect_hits, r, id, std::move(cb));
        x += 34.0f;
    };
    draw_nav_btn("nav_back", L"\u2190", history_pos_ > 0, [this]() { play_ui_click(); navigate_back(); });
    draw_nav_btn("nav_fwd",  L"\u2192", history_pos_ + 1 < static_cast<int>(history_.size()), [this]() { play_ui_click(); navigate_forward(); });
    x += 8.0f;

    // Main View Tabs
    auto draw_tab = [&](const std::string& id, const wchar_t* label, float tw, ViewMode vm) {
        bool active = (view_mode_ == vm);
        D2D1_RECT_F r = D2D1::RectF(x, 12, x + tw, 44);
        D2D1_COLOR_F bg = active ? theme_.sidebar_active : (is_hovered(id) ? theme_.chrome_elevated : rgba(0, 0));
        D2D1_COLOR_F brd = active ? (vm == ViewMode::MindMaze ? theme_.accent_gold : theme_.accent_teal) : rgba(0, 0);
        draw_rounded_box(rt, r, 7.0f, bg, brd, 1.0f);
        draw_text(rt, label, fmt_center_.Get(), r,
                  active ? rgba(0xFFFFFF) : (vm == ViewMode::MindMaze ? theme_.accent_gold : theme_.chrome_muted));
        add_hit(collect_hits, r, id, [this, vm]() {
            play_ui_click();
            if (vm == ViewMode::Article && !has_article_ && db_.is_open()) {
                uint32_t id0 = db_.find_article_by_title("Einstein, Albert");
                navigate_to_article(id0 != 0xFFFFFFFFu ? id0 : 0, true);
            } else if (vm == ViewMode::Dictionary) {
                view_mode_ = ViewMode::Dictionary;
                if (!dict_entry_.valid) dict_lookup("encyclopedia", dict_book_);
                InvalidateRect(hwnd_, nullptr, FALSE);
            } else if (vm == ViewMode::InterActivities) {
                view_mode_ = ViewMode::InterActivities;
                ia_open_app(ia_app_);
            } else {
                view_mode_ = vm;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        });
        x += tw + 2.0f;
    };
    draw_tab("tab_home", L"Home",       46.0f, ViewMode::Home);
    draw_tab("tab_art",  L"Articles",   58.0f, ViewMode::Article);
    draw_tab("tab_gal",  L"Gallery",    54.0f, ViewMode::Gallery);
    draw_tab("tab_atl",  L"Atlas",      44.0f, ViewMode::Atlas);
    draw_tab("tab_tl",   L"Timeline",   60.0f, ViewMode::Timeline);
    draw_tab("tab_mm",   L"MindMaze",   70.0f, ViewMode::MindMaze);
    draw_tab("tab_ia",   L"Interact",   60.0f, ViewMode::InterActivities);
    draw_tab("tab_dict", L"Dict",       42.0f, ViewMode::Dictionary);
    draw_tab("tab_anat", L"Anatomy",    60.0f, ViewMode::Anatomy);
    draw_tab("tab_hil",  L"Highlights", 68.0f, ViewMode::Highlights);
    draw_tab("tab_cat",  L"Topics",     50.0f, ViewMode::Categories);

    // Right-aligned Remaster controls (Random, Visual Restoration 2x/1x, Theme Parchment/Dark, Open ISO)
    float rx = w - 14.0f;
    auto draw_right_pill = [&](const std::string& id, const wchar_t* label, float pw, D2D1_COLOR_F accent, std::function<void()> cb) {
        D2D1_RECT_F r = D2D1::RectF(rx - pw, 13, rx, 43);
        draw_rounded_box(rt, r, 7.0f, is_hovered(id) ? theme_.chrome_elevated : rgba(0x161C26), accent, 1.0f);
        draw_text(rt, label, fmt_center_.Get(), r, theme_.chrome_text);
        add_hit(collect_hits, r, id, std::move(cb));
        rx -= (pw + 8.0f);
    };

    draw_right_pill("btn_iso", L"ISO...", 56.0f, theme_.border, [this]() { prompt_open_iso(); });
    draw_right_pill("btn_theme", dark_reading_ ? L"Theme: Dark" : L"Theme: Parchment", 126.0f, theme_.border, [this]() {
        dark_reading_ = !dark_reading_;
        theme_ = make_theme(dark_reading_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    draw_right_pill("btn_upscale", remaster_2x_ ? L"Remaster 2x" : L"Original 1x", 104.0f,
                    remaster_2x_ ? theme_.accent_teal : theme_.accent_gold, [this]() {
        remaster_2x_ = !remaster_2x_;
        if (lightbox_open_) open_lightbox(lightbox_ref_, lightbox_article_id_);
        if (motion_open_) render_current_motion_frame();
        if (mm_has_active_quest_ && (mm_phase_ == MindMazePhase::Exploring || mm_phase_ == MindMazePhase::Question)) {
            mm_rebuild_current_room();
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    if (rx - 78.0f > x) {
        draw_right_pill("btn_rand", L"Random", 70.0f, theme_.border, [this]() {
            play_ui_click();
            navigate_random();
        });
    }
}

void EncartaApp::render_sidebar(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.sidebar_bg));
    rt->DrawLine(D2D1::Point2F(x + w - 0.5f, y), D2D1::Point2F(x + w - 0.5f, y + h), brush(rt, theme_.border), 1.0f);

    float py = y + 14.0f;
    float pad = 14.0f;
    float iw = w - pad * 2.0f;

    // Header: PINPOINTER + Title/Full-Text toggle
    draw_text(rt, L"PINPOINTER", fmt_ui_small_.Get(), D2D1::RectF(x + pad, py, x + pad + 110, py + 22), theme_.accent_gold);
    D2D1_RECT_F ft_btn = D2D1::RectF(x + w - pad - 102, py - 2, x + w - pad, py + 22);
    draw_rounded_box(rt, ft_btn, 5.0f, full_text_mode_ ? theme_.sidebar_active : theme_.chrome_elevated,
                     full_text_mode_ ? theme_.accent_teal : theme_.border, 1.0f);
    draw_text(rt, full_text_mode_ ? L"Full-Text: ON" : L"Title Search", fmt_center_.Get(), ft_btn, theme_.chrome_text);
    add_hit(collect_hits, ft_btn, "pin_ft_toggle", [this]() {
        full_text_mode_ = !full_text_mode_;
        refresh_pinpointer();
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    py += 30.0f;

    // Search Input Box
    D2D1_RECT_F sbox = D2D1::RectF(x + pad, py, x + pad + iw, py + 36);
    draw_rounded_box(rt, sbox, 8.0f, rgba(0x0D1117), search_focused_ ? theme_.accent_teal : theme_.border, search_focused_ ? 1.6f : 1.0f);
    std::wstring display_q = search_text_.empty()
        ? (search_focused_ ? L"" : L"Search 26,249 articles (Ctrl+F)...")
        : search_text_;
    if (search_focused_ && caret_visible_) display_q += L"|";
    draw_text(rt, display_q, fmt_ui_.Get(), D2D1::RectF(sbox.left + 10, sbox.top, sbox.right - 28, sbox.bottom),
              search_text_.empty() && !search_focused_ ? theme_.chrome_muted : theme_.chrome_text);
    add_hit(collect_hits, sbox, "pin_search_box", [this]() {
        search_focused_ = true;
        caret_visible_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    if (!search_text_.empty()) {
        D2D1_RECT_F clr = D2D1::RectF(sbox.right - 26, sbox.top + 4, sbox.right - 4, sbox.bottom - 4);
        draw_text(rt, L"\u2715", fmt_center_.Get(), clr, theme_.chrome_muted);
        add_hit(collect_hits, clr, "pin_clear", [this]() {
            search_text_.clear();
            refresh_pinpointer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }
    py += 44.0f;

    // Active Category Filter Chip
    D2D1_RECT_F cat_chip = D2D1::RectF(x + pad, py, x + pad + iw, py + 28);
    bool has_cat = !active_cat_grp_.empty();
    draw_rounded_box(rt, cat_chip, 6.0f, has_cat ? theme_.sidebar_active : theme_.chrome_elevated,
                     has_cat ? theme_.accent_teal : theme_.border, 1.0f);
    std::wstring clabel = L"Filter: " + utf8_to_wide(active_cat_label_) + (has_cat ? L"  (\u2715)" : L"  \u25BE");
    draw_text(rt, clabel, fmt_ui_small_.Get(), D2D1::RectF(cat_chip.left + 10, cat_chip.top, cat_chip.right - 8, cat_chip.bottom),
              has_cat ? rgba(0xFFFFFF) : theme_.chrome_muted);
    add_hit(collect_hits, cat_chip, "pin_cat_chip", [this]() {
        if (!active_cat_grp_.empty()) {
            active_cat_grp_.clear();
            active_cat_label_ = "All Categories";
            refresh_pinpointer();
        } else {
            view_mode_ = ViewMode::Categories;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    py += 34.0f;

    // Media Filter Pills (All / Img / Aud / Ani / Cht)
    struct MFPill { MediaFilter f; const wchar_t* lbl; const char* id; };
    const MFPill pills[] = {
        {MediaFilter::All,        L"All", "mf_all"},
        {MediaFilter::Images,     L"Img", "mf_img"},
        {MediaFilter::Audio,      L"Aud", "mf_aud"},
        {MediaFilter::Animations, L"Ani", "mf_ani"},
        {MediaFilter::Charts,     L"Cht", "mf_cht"}
    };
    float pw = (iw - 16.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
        D2D1_RECT_F pr = D2D1::RectF(x + pad + i * (pw + 4.0f), py, x + pad + i * (pw + 4.0f) + pw, py + 24);
        bool on = (active_media_filter_ == pills[i].f);
        draw_rounded_box(rt, pr, 5.0f, on ? theme_.accent_teal : theme_.chrome_elevated);
        draw_text(rt, pills[i].lbl, fmt_center_.Get(), pr, on ? rgba(0xFFFFFF) : theme_.chrome_muted);
        add_hit(collect_hits, pr, pills[i].id, [this, mf = pills[i].f]() {
            active_media_filter_ = mf;
            refresh_pinpointer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }
    py += 32.0f;

    // Results count line
    wchar_t cnt_buf[64];
    std::swprintf(cnt_buf, 64, L"%zu matching articles", pinpointer_results_.size());
    draw_text(rt, cnt_buf, fmt_ui_small_.Get(), D2D1::RectF(x + pad, py, x + pad + iw, py + 18), theme_.chrome_muted);
    py += 22.0f;
    rt->DrawLine(D2D1::Point2F(x, py), D2D1::Point2F(x + w, py), brush(rt, theme_.border), 1.0f);
    py += 2.0f;

    // Virtualized scrollable article list
    float list_h = std::max(40.0f, (y + h) - py);
    const float row_h = 30.0f;
    float max_scroll = std::max(0.0f, pinpointer_results_.size() * row_h - list_h + 12.0f);
    sidebar_scroll_ = std::clamp(sidebar_scroll_, 0.0f, max_scroll);

    rt->PushAxisAlignedClip(D2D1::RectF(x, py, x + w - 1, y + h), D2D1_ANTIALIAS_MODE_ALIASED);

    size_t first_idx = static_cast<size_t>(std::max(0.0f, std::floor(sidebar_scroll_ / row_h)));
    size_t vis_count = static_cast<size_t>(std::ceil(list_h / row_h)) + 2;

    for (size_t i = first_idx; i < pinpointer_results_.size() && i < first_idx + vis_count; ++i) {
        uint32_t tid = pinpointer_results_[i];
        const auto* sum = db_.get_summary(tid);
        if (!sum) continue;

        float ry = py + i * row_h - sidebar_scroll_;
        D2D1_RECT_F rr = D2D1::RectF(x + 6, ry + 1, x + w - 8, ry + row_h - 1);
        std::string rid = "pin_row_" + std::to_string(tid);
        bool selected = (has_article_ && view_mode_ == ViewMode::Article && current_article_.topic_id == tid);

        if (selected) {
            draw_rounded_box(rt, rr, 6.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
        } else if (is_hovered(rid)) {
            draw_rounded_box(rt, rr, 6.0f, theme_.sidebar_hover);
        }

        // Category color dot
        D2D1_ELLIPSE dot = D2D1::Ellipse(D2D1::Point2F(rr.left + 12, (rr.top + rr.bottom) * 0.5f), 3.5f, 3.5f);
        rt->FillEllipse(dot, brush(rt, category_color(sum->primary_cat)));

        std::wstring wt = EncartaDatabase::cp1252_to_wide(sum->title);
        draw_text(rt, wt, selected ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                  D2D1::RectF(rr.left + 24, rr.top, rr.right - 8, rr.bottom),
                  selected ? rgba(0xFFFFFF) : theme_.chrome_text);

        if (ry + row_h > py && ry < y + h) {
            D2D1_RECT_F hit_r = D2D1::RectF(rr.left, std::max(py, rr.top), rr.right, std::min(y + h, rr.bottom));
            add_hit(collect_hits, hit_r, rid, [this, tid]() {
                play_ui_click();
                search_focused_ = false;
                navigate_to_article(tid, true);
            });
        }
    }

    // Subtle scrollbar thumb
    if (max_scroll > 0.0f) {
        float thumb_h = std::max(28.0f, list_h * (list_h / (pinpointer_results_.size() * row_h)));
        float thumb_y = py + (sidebar_scroll_ / max_scroll) * (list_h - thumb_h);
        draw_rounded_box(rt, D2D1::RectF(x + w - 6, thumb_y, x + w - 2, thumb_y + thumb_h), 2.0f, rgba(0x475569, 0.7f));
    }

    rt->PopAxisAlignedClip();
}

void EncartaApp::render_home_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    rt->PushAxisAlignedClip(D2D1::RectF(x, y, x + w, y + h), D2D1_ANTIALIAS_MODE_ALIASED);

    float pad = 32.0f;
    float cw = std::min(1040.0f, w - pad * 2.0f);
    float cx = x + (w - cw) * 0.5f;
    float cy = y + 26.0f;

    // 1. Hero Showcase Card (Dark Obsidian Heritage + Authentic 1995 Cover Art!)
    float hero_h = 228.0f;
    D2D1_RECT_F hero = D2D1::RectF(cx, cy, cx + cw, cy + hero_h);
    draw_rounded_box(rt, hero, 14.0f, rgba(0x131922), theme_.accent_gold, 1.2f);

    float text_right = hero.right - 24.0f;
    if (!cover_key_.empty()) {
        ComPtr<ID2D1Bitmap> bmp;
        auto git = gpu_bitmaps_.find(cover_key_);
        if (git != gpu_bitmaps_.end()) {
            bmp = git->second;
        } else {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto it = decoded_images_.find(cover_key_);
            if (it != decoded_images_.end()) {
                bmp = create_d2d_bitmap(rt, it->second);
                if (bmp) gpu_bitmaps_[cover_key_] = bmp;
            }
        }
        if (bmp) {
            D2D1_SIZE_F bs = bmp->GetSize();
            float img_h = hero_h - 24.0f;
            float img_w = img_h * (bs.width / std::max(1.0f, bs.height));
            if (img_w > cw * 0.38f) {
                img_w = cw * 0.38f;
                img_h = img_w * (bs.height / std::max(1.0f, bs.width));
            }
            D2D1_RECT_F ir = D2D1::RectF(hero.right - img_w - 16.0f, hero.top + (hero_h - img_h) * 0.5f,
                                         hero.right - 16.0f, hero.top + (hero_h + img_h) * 0.5f);
            rt->DrawBitmap(bmp.Get(), ir, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(ir, brush(rt, rgba(0xDFAD52, 0.5f)), 1.0f);
            text_right = ir.left - 24.0f;
        }
    }

    draw_text(rt, L"MICROSOFT ENCARTA '95  \u00B7  NATIVE WINDOWS 11 REMASTER", fmt_ui_small_.Get(),
              D2D1::RectF(hero.left + 28, hero.top + 22, text_right, hero.top + 42), theme_.accent_teal);
    draw_text(rt, L"The Complete Multimedia Encyclopedia", fmt_title_.Get(),
              D2D1::RectF(hero.left + 28, hero.top + 44, text_right, hero.top + 96), rgba(0xFAF7F0));

    wchar_t stats[240];
    std::swprintf(stats, 240, L"%zu Articles  \u00B7  342 Atlas Maps  \u00B7  9,198 MindMaze Qs  \u00B7  8 InterActivities  \u00B7  AHD Dictionary",
                  db_.article_count());
    draw_text(rt, stats, fmt_body_.Get(),
              D2D1::RectF(hero.left + 28, hero.top + 100, text_right, hero.top + 148), rgba(0xB8C4D4));

    // Quick Hero CTA Buttons
    float hx = hero.left + 28.0f;
    auto hero_cta = [&](const std::string& id, const wchar_t* lbl, float bw, D2D1_COLOR_F bg, D2D1_COLOR_F bg_h,
                        D2D1_COLOR_F brd, D2D1_COLOR_F fg, std::function<void()> cb) {
        if (hx + bw > text_right + 4.0f) return;
        D2D1_RECT_F r = D2D1::RectF(hx, hero.bottom - 54, hx + bw, hero.bottom - 18);
        draw_rounded_box(rt, r, 8.0f, is_hovered(id) ? bg_h : bg, brd, brd.a > 0.01f ? 1.0f : 0.0f);
        draw_text(rt, lbl, fmt_center_.Get(), r, fg);
        add_hit(collect_hits, r, id, std::move(cb));
        hx = r.right + 8.0f;
    };
    hero_cta("home_mindmaze", L"\u2694 MindMaze", 112.0f, theme_.accent_gold, rgba(0xE8B960), theme_.accent_gold, rgba(0x11151C), [this]() {
        play_ui_click();
        view_mode_ = ViewMode::MindMaze;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    hero_cta("home_interact", L"8 InterActivities", 122.0f, theme_.accent_teal, theme_.accent_teal_hover, rgba(0, 0), rgba(0xFFFFFF), [this]() {
        play_ui_click();
        view_mode_ = ViewMode::InterActivities;
        ia_open_app(InteractApp::Hub);
    });
    hero_cta("home_dict", L"Dictionary", 92.0f, rgba(0x1E2633), rgba(0x283344), theme_.accent_gold, theme_.accent_gold, [this]() {
        play_ui_click();
        view_mode_ = ViewMode::Dictionary;
        if (!dict_entry_.valid) dict_lookup("encyclopedia", DictBook::Dictionary);
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    hero_cta("home_atlas", L"World Atlas", 96.0f, rgba(0x1E2633), rgba(0x283344), theme_.accent_teal, rgba(0xE2F4F2), [this]() {
        play_ui_click();
        view_mode_ = ViewMode::Atlas;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    hero_cta("home_theme", L"\u266B '95 Theme", 98.0f, rgba(0x222938), theme_.accent_gold, theme_.accent_gold,
             is_hovered("home_theme") ? rgba(0x11151C) : theme_.accent_gold, [this]() {
        play_hilite_audio("enctheme.wav", "Microsoft Encarta '95 Theme");
    });

    cy += hero_h + 26.0f;

    // 2. Featured Classic Articles Strip
    draw_text(rt, L"FEATURED 1995 ARTICLES", fmt_ui_small_.Get(),
              D2D1::RectF(cx, cy, cx + 300, cy + 20), theme_.text_secondary);
    cy += 26.0f;

    const char* featured[] = {
        "Beethoven, Ludwig van", "Dinosaur", "Airplane", "Heart",
        "Einstein, Albert", "Apollo Program", "United States of America", "Renaissance"
    };
    float fx = cx;
    float fy = cy;
    for (int i = 0; i < 8; ++i) {
        std::wstring label = utf8_to_wide(featured[i]);
        float pw = std::max(96.0f, static_cast<float>(label.size()) * 8.2f + 26.0f);
        if (fx + pw > cx + cw) { fx = cx; fy += 38.0f; }
        D2D1_RECT_F pill = D2D1::RectF(fx, fy, fx + pw, fy + 30.0f);
        std::string hid = "feat_" + std::to_string(i);
        draw_rounded_box(rt, pill, 15.0f, is_hovered(hid) ? theme_.accent_teal : theme_.card_bg, theme_.card_border, 1.0f);
        draw_text(rt, label, fmt_center_.Get(), pill, is_hovered(hid) ? rgba(0xFFFFFF) : theme_.text_primary);
        add_hit(collect_hits, pill, hid, [this, title = std::string(featured[i])]() {
            play_ui_click();
            uint32_t tid = db_.find_article_by_title(title);
            if (tid != 0xFFFFFFFFu) navigate_to_article(tid, true);
        });
        fx += pw + 10.0f;
    }
    cy = fy + 48.0f;

    // 3. Nine Subject Categories Grid (3x3)
    draw_text(rt, L"EXPLORE BY SUBJECT AREA", fmt_ui_small_.Get(),
              D2D1::RectF(cx, cy, cx + 300, cy + 20), theme_.text_secondary);
    cy += 26.0f;

    const auto& cats = db_.top_categories();
    int cols = (cw >= 740.0f) ? 3 : 2;
    float gap = 14.0f;
    float card_w = (cw - gap * (cols - 1)) / cols;
    float card_h = 74.0f;

    for (size_t i = 0; i < cats.size(); ++i) {
        int col = static_cast<int>(i) % cols;
        int row = static_cast<int>(i) / cols;
        float bx = cx + col * (card_w + gap);
        float by = cy + row * (card_h + gap);
        if (by > y + h) break;

        D2D1_RECT_F cr = D2D1::RectF(bx, by, bx + card_w, by + card_h);
        std::string cid = "hcat_" + std::to_string(cats[i].cat_num);
        D2D1_COLOR_F accent = category_color(cats[i].cat_num);
        draw_rounded_box(rt, cr, 10.0f, theme_.card_bg, is_hovered(cid) ? accent : theme_.card_border, is_hovered(cid) ? 1.8f : 1.0f);

        // Left vertical accent stripe
        draw_rounded_box(rt, D2D1::RectF(cr.left + 8, cr.top + 12, cr.left + 13, cr.bottom - 12), 2.5f, accent);

        draw_text(rt, EncartaDatabase::cp1252_to_wide(cats[i].title), fmt_ui_bold_.Get(),
                  D2D1::RectF(cr.left + 24, cr.top + 14, cr.right - 12, cr.top + 38), theme_.text_primary);
        wchar_t sub[64];
        std::swprintf(sub, 64, L"%u articles  \u00B7  %zu topics", cats[i].item_count, db_.subcategories(cats[i].cat_num).size());
        draw_text(rt, sub, fmt_ui_small_.Get(),
                  D2D1::RectF(cr.left + 24, cr.top + 40, cr.right - 12, cr.bottom - 10), theme_.text_secondary);

        add_hit(collect_hits, cr, cid, [this, gname = cats[i].grp_name, gtitle = cats[i].title, cnum = cats[i].cat_num]() {
            play_ui_click();
            active_cat_grp_ = gname;
            active_cat_label_ = gtitle;
            selected_cat_num_ = cnum;
            refresh_pinpointer();
            view_mode_ = ViewMode::Categories;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }

    rt->PopAxisAlignedClip();
}

void EncartaApp::render_article_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    if (!has_article_) {
        draw_text(rt, L"Select an article from the Pinpointer on the left.", fmt_h2_.Get(),
                  D2D1::RectF(x + 40, y + 40, x + w - 40, y + 90), theme_.text_secondary);
        return;
    }

    bool show_rail = (w >= 780.0f);
    float body_pane_w = show_rail ? (w - kRailW) : w;

    // 1. Softly draw authentic WTRMARK.DLL Category Watermark behind top-right of reading canvas!
    if (!watermark_key_.empty()) {
        ComPtr<ID2D1Bitmap> wmbmp;
        auto git = gpu_bitmaps_.find(watermark_key_);
        if (git != gpu_bitmaps_.end()) {
            wmbmp = git->second;
        } else {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto it = decoded_images_.find(watermark_key_);
            if (it != decoded_images_.end()) {
                wmbmp = create_d2d_bitmap(rt, it->second);
                if (wmbmp) gpu_bitmaps_[watermark_key_] = wmbmp;
            }
        }
        if (wmbmp) {
            D2D1_SIZE_F ws = wmbmp->GetSize();
            float scale = 0.85f;
            float ww = ws.width * scale;
            float wh = ws.height * scale;
            D2D1_RECT_F wr = D2D1::RectF(x + body_pane_w - ww - 18.0f, y + 18.0f,
                                         x + body_pane_w - 18.0f, y + 18.0f + wh);
            rt->DrawBitmap(wmbmp.Get(), wr, theme_.watermark_opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }

    // 2. Non-scrolling Article Header Banner
    float hdr_h = 98.0f;
    float margin_x = std::max(28.0f, (body_pane_w - 740.0f) * 0.5f);
    float col_w = std::min(740.0f, body_pane_w - margin_x * 2.0f);

    if (!current_article_.category_name.empty()) {
        D2D1_COLOR_F cc = category_color(current_article_.primary_cat);
        std::wstring cat_w = EncartaDatabase::cp1252_to_wide(current_article_.category_name);
        float bw = std::min(col_w, static_cast<float>(cat_w.size()) * 7.2f + 28.0f);
        D2D1_RECT_F badge = D2D1::RectF(x + margin_x, y + 16, x + margin_x + bw, y + 38);
        draw_rounded_box(rt, badge, 11.0f, D2D1::ColorF(cc.r, cc.g, cc.b, 0.16f), cc, 1.0f);
        draw_text(rt, cat_w, fmt_ui_small_.Get(), D2D1::RectF(badge.left + 10, badge.top, badge.right - 8, badge.bottom), cc);
    }

    if (mm_clue_return_active_) {
        D2D1_RECT_F rbtn = D2D1::RectF(x + margin_x + col_w - 236.0f, y + 12.0f, x + margin_x + col_w, y + 40.0f);
        draw_rounded_box(rt, rbtn, 7.0f, is_hovered("art_ret_mm") ? rgba(0xE8B960) : theme_.accent_gold);
        draw_text(rt, L"\u2190 Return to MindMaze Question", fmt_center_.Get(), rbtn, rgba(0x11151C));
        add_hit(collect_hits, rbtn, "art_ret_mm", [this]() {
            play_ui_click();
            mm_clue_return_active_ = false;
            view_mode_ = ViewMode::MindMaze;
            mm_q_last_tick_ = std::chrono::steady_clock::now();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    } else if (db_.dictionary().is_available()) {
        D2D1_RECT_F dbtn = D2D1::RectF(x + margin_x + col_w - 138.0f, y + 13.0f, x + margin_x + col_w, y + 38.0f);
        draw_rounded_box(rt, dbtn, 7.0f, is_hovered("art_dict_btn") ? theme_.accent_teal : theme_.card_bg, theme_.accent_teal, 1.0f);
        draw_text(rt, L"\U0001F4D6 Define Word", fmt_center_.Get(), dbtn, is_hovered("art_dict_btn") ? rgba(0xFFFFFF) : theme_.text_link);
        add_hit(collect_hits, dbtn, "art_dict_btn", [this]() {
            play_ui_click();
            std::string w = current_article_.title;
            size_t sep = w.find_first_of(",(");
            if (sep != std::string::npos) w = w.substr(0, sep);
            view_mode_ = ViewMode::Dictionary;
            dict_lookup(w, DictBook::Dictionary);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }

    draw_text(rt, current_article_.wtitle, fmt_title_.Get(),
              D2D1::RectF(x + margin_x, y + 42, x + margin_x + col_w, y + 90), theme_.text_heading);
    rt->DrawLine(D2D1::Point2F(x + margin_x, y + hdr_h - 4.0f),
                 D2D1::Point2F(x + margin_x + col_w, y + hdr_h - 4.0f),
                 brush(rt, theme_.accent_gold), 1.6f);

    // 3. Scrollable Rich Article Body
    article_body_viewport_ = D2D1::RectF(x, y + hdr_h, x + body_pane_w, y + h);
    rebuild_article_layouts(col_w);

    float view_h = article_body_viewport_.bottom - article_body_viewport_.top;
    float max_scroll = std::max(0.0f, article_total_h_ - view_h);
    article_scroll_ = std::clamp(article_scroll_, 0.0f, max_scroll);

    rt->PushAxisAlignedClip(article_body_viewport_, D2D1_ANTIALIAS_MODE_ALIASED);

    // Prepare link brush per-frame on this render target
    ComPtr<ID2D1SolidColorBrush> link_brush;
    rt->CreateSolidColorBrush(theme_.text_link, link_brush.GetAddressOf());

    float text_x = x + margin_x;
    float base_y = article_body_viewport_.top + 14.0f - article_scroll_;

    for (size_t i = 0; i < para_layouts_.size(); ++i) {
        const auto& pl = para_layouts_[i];
        if (!pl.layout) continue;
        float py = base_y + pl.y_offset;
        if (py + pl.height < article_body_viewport_.top - 20.0f) continue;
        if (py > article_body_viewport_.bottom + 20.0f) break;

        // Bind emerald-teal brush to every clickable hyperlink range inside this paragraph
        if (link_brush) {
            for (const auto& lk : pl.links) {
                pl.layout->SetDrawingEffect(link_brush.Get(), DWRITE_TEXT_RANGE{lk.start, lk.length});
            }
        }

        const auto& para = current_article_.paragraphs[i];
        D2D1_COLOR_F col = para.is_heading ? theme_.text_heading : theme_.text_primary;
        rt->DrawTextLayout(D2D1::Point2F(text_x, py), pl.layout.Get(), brush(rt, col), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }

    // Subtle body scrollbar
    if (max_scroll > 0.0f) {
        float thumb_h = std::max(32.0f, view_h * (view_h / std::max(1.0f, article_total_h_)));
        float thumb_y = article_body_viewport_.top + (article_scroll_ / max_scroll) * (view_h - thumb_h);
        draw_rounded_box(rt, D2D1::RectF(x + body_pane_w - 7, thumb_y, x + body_pane_w - 2, thumb_y + thumb_h),
                         2.5f, rgba(0x64748B, 0.45f));
    }
    rt->PopAxisAlignedClip();

    // 4. Right Media, Outline & See Also Rail
    if (show_rail) {
        float rx = x + body_pane_w;
        rt->FillRectangle(D2D1::RectF(rx, y, x + w, y + h), brush(rt, theme_.card_bg));
        rt->DrawLine(D2D1::Point2F(rx + 0.5f, y), D2D1::Point2F(rx + 0.5f, y + h), brush(rt, theme_.card_border), 1.0f);

        rt->PushAxisAlignedClip(D2D1::RectF(rx, y, x + w, y + h), D2D1_ANTIALIAS_MODE_ALIASED);

        float pad = 16.0f;
        float rw = kRailW - pad * 2.0f;
        float ry = y + 16.0f - rail_scroll_;
        int scale = remaster_2x_ ? 2 : 1;

        // 4A. Embedded Media Cards (Photos via POEMWINC.DLL + Audio/MIDI!)
        if (!current_article_.media.empty()) {
            wchar_t mh[64];
            std::swprintf(mh, 64, L"MULTIMEDIA (%zu)", current_article_.media.size());
            draw_text(rt, mh, fmt_ui_small_.Get(), D2D1::RectF(rx + pad, ry, rx + pad + rw, ry + 20), theme_.accent_teal);
            ry += 26.0f;

            for (size_t i = 0; i < current_article_.media.size(); ++i) {
                const auto& m = current_article_.media[i];
                bool is_motion = (m.kind == MediaKind::Video || m.kind == MediaKind::Animation) && !m.audio_stream.empty();
                bool has_image = !m.stream_name.empty() || is_motion;
                bool has_audio = !is_motion && !m.audio_stream.empty();
                float card_h = has_image ? 206.0f : 72.0f;

                D2D1_RECT_F cr = D2D1::RectF(rx + pad, ry, rx + pad + rw, ry + card_h);
                bool visible = (cr.bottom > y - 120.0f && cr.top < y + h + 120.0f);
                std::string mid = "media_card_" + std::to_string(i);
                if (visible) {
                    draw_rounded_box(rt, cr, 10.0f, theme_.page_bg,
                                     is_hovered(mid) ? theme_.accent_teal : theme_.card_border, is_hovered(mid) ? 1.8f : 1.0f);

                    float label_top = cr.top + 10.0f;
                    if (has_image) {
                        D2D1_RECT_F img_box = D2D1::RectF(cr.left + 8, cr.top + 8, cr.right - 8, cr.top + 148);
                        draw_rounded_box(rt, img_box, 6.0f, rgba(0x10141B));

                        std::string key = "card:" + m.r_id + ":" + (m.stream_name.empty() ? m.audio_stream : m.stream_name) + ":" + std::to_string(scale);
                        ComPtr<ID2D1Bitmap> bmp;
                        auto git = gpu_bitmaps_.find(key);
                        if (git != gpu_bitmaps_.end()) {
                            bmp = git->second;
                        } else {
                            std::lock_guard<std::mutex> lock(img_mutex_);
                            auto dit = decoded_images_.find(key);
                            if (dit != decoded_images_.end()) {
                                bmp = create_d2d_bitmap(rt, dit->second);
                                if (bmp) gpu_bitmaps_[key] = bmp;
                            }
                        }

                        if (bmp) {
                            D2D1_SIZE_F bs = bmp->GetSize();
                            float bw = img_box.right - img_box.left;
                            float bh = img_box.bottom - img_box.top;
                            float s = std::min(bw / std::max(1.0f, bs.width), bh / std::max(1.0f, bs.height));
                            float dw = bs.width * s;
                            float dh = bs.height * s;
                            D2D1_RECT_F dst = D2D1::RectF(
                                img_box.left + (bw - dw) * 0.5f, img_box.top + (bh - dh) * 0.5f,
                                img_box.left + (bw + dw) * 0.5f, img_box.top + (bh + dh) * 0.5f);
                            rt->DrawBitmap(bmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                        } else {
                            bool failed = false;
                            {
                                std::lock_guard<std::mutex> lock(img_mutex_);
                                failed = failed_images_.count(key) > 0;
                            }
                            if (!failed) {
                                enqueue_media_decode(key, m, false, scale, remaster_2x_, true);
                                draw_text(rt, L"Loading preview...", fmt_center_.Get(), img_box, theme_.chrome_muted);
                            } else {
                                draw_text(rt, media_kind_badge(m.kind, m.is_fractal), fmt_center_.Get(), img_box, theme_.chrome_muted);
                            }
                        }
                        if (is_motion) {
                            float cxp = (img_box.left + img_box.right) * 0.5f;
                            float cyp = (img_box.top + img_box.bottom) * 0.5f;
                            D2D1_RECT_F pill = D2D1::RectF(cxp - 24, cyp - 16, cxp + 24, cyp + 16);
                            draw_rounded_box(rt, pill, 16.0f, rgba(0x0D1117, 0.80f), theme_.accent_gold, 1.4f);
                            draw_text(rt, L"\u25B6", fmt_center_.Get(), pill, theme_.accent_gold);
                        }
                        label_top = img_box.bottom + 6.0f;
                    }

                    // Media badge & title
                    draw_text(rt, media_kind_badge(m.kind, m.is_fractal), fmt_ui_small_.Get(),
                              D2D1::RectF(cr.left + 10, label_top, cr.right - 10, label_top + 16),
                              is_motion ? theme_.accent_gold : theme_.accent_teal);
                    std::wstring mt = EncartaDatabase::cp1252_to_wide(m.title.empty() ? m.r_id : m.title);
                    draw_text(rt, mt, fmt_ui_bold_.Get(),
                              D2D1::RectF(cr.left + 10, label_top + 18, cr.right - ((has_audio || is_motion) ? 74.0f : 10.0f), cr.bottom - 6),
                              theme_.text_primary);

                    if (is_motion) {
                        D2D1_RECT_F pbtn = D2D1::RectF(cr.right - 68, label_top + 16, cr.right - 10, cr.bottom - 10);
                        draw_rounded_box(rt, pbtn, 6.0f, theme_.accent_gold);
                        draw_text(rt, L"\u25B6 Watch", fmt_center_.Get(), pbtn, rgba(0x11151C));
                    } else if (has_audio) {
                        D2D1_RECT_F pbtn = D2D1::RectF(cr.right - 64, label_top + 16, cr.right - 10, cr.bottom - 10);
                        draw_rounded_box(rt, pbtn, 6.0f, theme_.accent_teal);
                        draw_text(rt, L"\u25B6 Play", fmt_center_.Get(), pbtn, rgba(0xFFFFFF));
                    }

                    if (cr.bottom > y && cr.top < y + h) {
                        D2D1_RECT_F hr = D2D1::RectF(cr.left, std::max(y, cr.top), cr.right, std::min(y + h, cr.bottom));
                        add_hit(collect_hits, hr, mid, [this, m, is_motion, has_audio, has_image]() {
                            if (is_motion) {
                                play_ui_click();
                                open_motion_player(m, current_article_.topic_id);
                            } else if (has_audio) {
                                play_media_audio(m);
                            } else if (has_image) {
                                play_ui_click();
                                open_lightbox(m, current_article_.topic_id);
                            }
                        });
                    }
                }
                ry += card_h + 12.0f;
            }
            ry += 8.0f;
        }

        // 4B. Article Outline
        if (!current_article_.outline.empty()) {
            draw_text(rt, L"ARTICLE OUTLINE", fmt_ui_small_.Get(), D2D1::RectF(rx + pad, ry, rx + pad + rw, ry + 20), theme_.accent_gold);
            ry += 24.0f;
            for (size_t i = 0; i < current_article_.outline.size(); ++i) {
                const auto& o = current_article_.outline[i];
                float indent = (o.level > 1) ? 14.0f : 0.0f;
                D2D1_RECT_F orr = D2D1::RectF(rx + pad + indent, ry, rx + pad + rw, ry + 26);
                std::string oid = "out_" + std::to_string(i);
                if (is_hovered(oid)) draw_rounded_box(rt, orr, 5.0f, theme_.page_bg);
                draw_text(rt, L"\u2022  " + o.heading, fmt_ui_.Get(), D2D1::RectF(orr.left + 4, orr.top, orr.right - 4, orr.bottom), theme_.text_primary);
                if (orr.bottom > y && orr.top < y + h) {
                    add_hit(collect_hits, orr, oid, [this, pidx = o.paragraph_index]() {
                        if (pidx < para_layouts_.size()) {
                            article_scroll_ = std::max(0.0f, para_layouts_[pidx].y_offset - 10.0f);
                            InvalidateRect(hwnd_, nullptr, FALSE);
                        }
                    });
                }
                ry += 26.0f;
            }
            ry += 14.0f;
        }

        // 4C. See Also Cross-References (from SEEALSO.DAT!)
        if (!current_article_.see_also.empty()) {
            wchar_t sh[64];
            std::swprintf(sh, 64, L"SEE ALSO (%zu)", current_article_.see_also.size());
            draw_text(rt, sh, fmt_ui_small_.Get(), D2D1::RectF(rx + pad, ry, rx + pad + rw, ry + 20), theme_.accent_teal);
            ry += 26.0f;
            for (size_t i = 0; i < current_article_.see_also.size() && i < 30; ++i) {
                const auto& sa = current_article_.see_also[i];
                D2D1_RECT_F sr = D2D1::RectF(rx + pad, ry, rx + pad + rw, ry + 26);
                std::string sid = "sa_" + std::to_string(i);
                if (is_hovered(sid)) draw_rounded_box(rt, sr, 5.0f, theme_.page_bg);
                draw_text(rt, L"\u2192  " + EncartaDatabase::cp1252_to_wide(sa.title), fmt_ui_.Get(),
                          D2D1::RectF(sr.left + 6, sr.top, sr.right - 6, sr.bottom), theme_.text_link);
                if (sr.bottom > y && sr.top < y + h && sa.topic_id != 0xFFFFFFFFu) {
                    add_hit(collect_hits, sr, sid, [this, tid = sa.topic_id]() {
                        play_ui_click();
                        navigate_to_article(tid, true);
                    });
                }
                ry += 26.0f;
            }
        }

        float rail_content_h = (ry + rail_scroll_) - y + 32.0f;
        rail_scroll_ = std::clamp(rail_scroll_, 0.0f, std::max(0.0f, rail_content_h - h));
        rt->PopAxisAlignedClip();
    }
}

void EncartaApp::render_gallery_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));

    float pad = 26.0f;
    float hy = y + 18.0f;
    draw_text(rt, L"Encarta '95 Media Gallery", fmt_title_.Get(), D2D1::RectF(x + pad, hy, x + 500, hy + 44), theme_.text_heading);

    // Filter pills
    wchar_t all_lbl[48];
    std::swprintf(all_lbl, 48, L"All (%zu)", db_.gallery_entries().size());
    struct GPill { MediaKind k; const wchar_t* lbl; const char* id; };
    const GPill gpills[] = {
        {MediaKind::Unknown, all_lbl,         "gal_all"},
        {MediaKind::Image,   L"Photos & Art", "gal_img"},
        {MediaKind::Audio,   L"Audio",        "gal_aud"},
        {MediaKind::Midi,    L"MIDI",         "gal_mid"},
        {MediaKind::Video,   L"Video / Anim", "gal_vid"}
    };
    float px = x + pad;
    float py = hy + 52.0f;
    for (int i = 0; i < 5; ++i) {
        float pw = (i == 0) ? 106.0f : 98.0f;
        D2D1_RECT_F pr = D2D1::RectF(px, py, px + pw, py + 28);
        bool on = (gallery_filter_ == gpills[i].k);
        draw_rounded_box(rt, pr, 14.0f, on ? theme_.accent_teal : theme_.card_bg, theme_.card_border, 1.0f);
        draw_text(rt, gpills[i].lbl, fmt_center_.Get(), pr, on ? rgba(0xFFFFFF) : theme_.text_primary);
        add_hit(collect_hits, pr, gpills[i].id, [this, k = gpills[i].k]() {
            gallery_filter_ = k;
            refresh_gallery();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        px += pw + 8.0f;
    }

    float grid_y = py + 42.0f;
    float grid_h = std::max(80.0f, (y + h) - grid_y);
    float avail_w = w - pad * 2.0f;
    int cols = std::max(2, static_cast<int>(avail_w / 225.0f));
    float gap = 14.0f;
    float cw = (avail_w - gap * (cols - 1)) / cols;
    float ch = 192.0f;

    int total_rows = static_cast<int>((gallery_results_.size() + cols - 1) / cols);
    float max_scroll = std::max(0.0f, total_rows * (ch + gap) - grid_h + 24.0f);
    gallery_scroll_ = std::clamp(gallery_scroll_, 0.0f, max_scroll);

    rt->PushAxisAlignedClip(D2D1::RectF(x, grid_y, x + w, y + h), D2D1_ANTIALIAS_MODE_ALIASED);

    for (size_t i = 0; i < gallery_results_.size(); ++i) {
        int col = static_cast<int>(i) % cols;
        int row = static_cast<int>(i) / cols;
        float bx = x + pad + col * (cw + gap);
        float by = grid_y + row * (ch + gap) - gallery_scroll_;
        if (by + ch < grid_y) continue;
        if (by > y + h) break;

        const auto& ge = db_.gallery_entries()[gallery_results_[i]];
        D2D1_RECT_F cr = D2D1::RectF(bx, by, bx + cw, by + ch);
        std::string gid = "gal_item_" + std::to_string(i);
        draw_rounded_box(rt, cr, 10.0f, theme_.card_bg, is_hovered(gid) ? theme_.accent_teal : theme_.card_border, is_hovered(gid) ? 1.8f : 1.0f);

        D2D1_RECT_F thumb_r = D2D1::RectF(cr.left + 8, cr.top + 8, cr.right - 8, cr.top + 128);
        draw_rounded_box(rt, thumb_r, 6.0f, rgba(0x10141B));

        std::string key = "gthumb:" + ge.r_id;
        ComPtr<ID2D1Bitmap> bmp;
        auto git = gpu_bitmaps_.find(key);
        if (git != gpu_bitmaps_.end()) {
            bmp = git->second;
        } else {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto dit = decoded_images_.find(key);
            if (dit != decoded_images_.end()) {
                if (gpu_bitmaps_.size() > 480) {
                    size_t removed = 0;
                    for (auto bit = gpu_bitmaps_.begin(); bit != gpu_bitmaps_.end() && removed < 120; ) {
                        if (bit->first.rfind("gthumb:", 0) == 0 && bit->first != key) {
                            bit = gpu_bitmaps_.erase(bit);
                            ++removed;
                        } else {
                            ++bit;
                        }
                    }
                }
                bmp = create_d2d_bitmap(rt, dit->second);
                if (bmp) gpu_bitmaps_[key] = bmp;
            }
        }
        bool is_motion_card = (ge.kind == MediaKind::Video || ge.kind == MediaKind::Animation);
        if (bmp) {
            D2D1_SIZE_F bs = bmp->GetSize();
            float s = std::min((thumb_r.right - thumb_r.left) / std::max(1.0f, bs.width),
                               (thumb_r.bottom - thumb_r.top) / std::max(1.0f, bs.height));
            float dw = bs.width * s, dh = bs.height * s;
            float ox = thumb_r.left + ((thumb_r.right - thumb_r.left) - dw) * 0.5f;
            float oy = thumb_r.top + ((thumb_r.bottom - thumb_r.top) - dh) * 0.5f;
            rt->DrawBitmap(bmp.Get(), D2D1::RectF(ox, oy, ox + dw, oy + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if (is_motion_card) {
                float cxp = (thumb_r.left + thumb_r.right) * 0.5f;
                float cyp = (thumb_r.top + thumb_r.bottom) * 0.5f;
                D2D1_RECT_F pill = D2D1::RectF(cxp - 22, cyp - 15, cxp + 22, cyp + 15);
                draw_rounded_box(rt, pill, 15.0f, rgba(0x0D1117, 0.80f), theme_.accent_gold, 1.3f);
                draw_text(rt, L"\u25B6", fmt_center_.Get(), pill, theme_.accent_gold);
            }
        } else {
            // Dynamically enqueue visible gallery preview at ANY scroll position (including live AVI/MMM first frames!)
            MediaRef mr;
            bool resolved = db_.resolve_media_ref(ge.r_id, ge.title, 0, mr);
            bool has_img_preview = resolved && (!mr.stream_name.empty() ||
                ((mr.kind == MediaKind::Video || mr.kind == MediaKind::Animation) && !mr.audio_stream.empty()));
            bool failed = false;
            if (has_img_preview) {
                std::lock_guard<std::mutex> lock(img_mutex_);
                failed = failed_images_.count(key) > 0;
            }
            if (has_img_preview && !failed) {
                enqueue_media_decode(key, mr, true, 1, false, false);
                draw_text(rt, L"Loading preview...", fmt_center_.Get(), thumb_r, theme_.chrome_muted);
            } else {
                const wchar_t* icon = (ge.kind == MediaKind::Audio || ge.kind == MediaKind::Midi) ? L"\u266B  AUDIO"
                                    : (ge.kind == MediaKind::Video || ge.kind == MediaKind::Animation) ? L"\u25B6  VIDEO"
                                    : media_kind_badge(ge.kind, true);
                draw_text(rt, icon, fmt_center_.Get(), thumb_r,
                          (ge.kind == MediaKind::Audio || ge.kind == MediaKind::Midi) ? theme_.accent_gold : theme_.chrome_muted);
            }
        }

        draw_text(rt, EncartaDatabase::cp1252_to_wide(ge.title), fmt_ui_bold_.Get(),
                  D2D1::RectF(cr.left + 10, thumb_r.bottom + 6, cr.right - 10, thumb_r.bottom + 28), theme_.text_primary);
        draw_text(rt, EncartaDatabase::cp1252_to_wide(ge.article_title.empty() ? ge.type_code : ge.article_title),
                  fmt_ui_small_.Get(), D2D1::RectF(cr.left + 10, thumb_r.bottom + 30, cr.right - 10, cr.bottom - 6), theme_.text_secondary);

        D2D1_RECT_F hr = D2D1::RectF(cr.left, std::max(grid_y, cr.top), cr.right, std::min(y + h, cr.bottom));
        add_hit(collect_hits, hr, gid, [this, ge]() {
            MediaRef mr;
            db_.resolve_media_ref(ge.r_id, ge.title, 0, mr);
            if ((mr.kind == MediaKind::Video || mr.kind == MediaKind::Animation) && !mr.audio_stream.empty()) {
                play_ui_click();
                open_motion_player(mr, ge.article_topic_id);
            } else if (!mr.audio_stream.empty()) {
                play_media_audio(mr);
            } else if (!mr.stream_name.empty()) {
                play_ui_click();
                open_lightbox(mr, ge.article_topic_id);
            } else if (ge.article_topic_id != 0xFFFFFFFFu) {
                play_ui_click();
                navigate_to_article(ge.article_topic_id, true);
            }
        });
    }
    rt->PopAxisAlignedClip();
}

void EncartaApp::render_categories_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));

    float pad = 28.0f;
    draw_text(rt, L"Subject Categories & 93 Subtopics", fmt_title_.Get(),
              D2D1::RectF(x + pad, y + 18, x + w - pad, y + 62), theme_.text_heading);

    float top_y = y + 74.0f;
    float left_w = std::min(320.0f, w * 0.38f);

    // Left column: 9 Main Categories
    const auto& cats = db_.top_categories();
    float ly = top_y;
    for (const auto& c : cats) {
        bool sel = (selected_cat_num_ == c.cat_num);
        D2D1_RECT_F r = D2D1::RectF(x + pad, ly, x + pad + left_w, ly + 46);
        std::string cid = "cat_main_" + std::to_string(c.cat_num);
        D2D1_COLOR_F cc = category_color(c.cat_num);
        draw_rounded_box(rt, r, 8.0f, sel ? D2D1::ColorF(cc.r, cc.g, cc.b, 0.16f) : theme_.card_bg,
                         sel || is_hovered(cid) ? cc : theme_.card_border, sel ? 1.8f : 1.0f);
        draw_rounded_box(rt, D2D1::RectF(r.left + 8, r.top + 10, r.left + 12, r.bottom - 10), 2.0f, cc);
        draw_text(rt, EncartaDatabase::cp1252_to_wide(c.title), fmt_ui_bold_.Get(),
                  D2D1::RectF(r.left + 20, r.top + 4, r.right - 66, r.bottom - 4), theme_.text_primary);
        wchar_t cnt[32];
        std::swprintf(cnt, 32, L"%u", c.item_count);
        draw_text(rt, cnt, fmt_center_.Get(), D2D1::RectF(r.right - 60, r.top, r.right - 8, r.bottom), theme_.text_secondary);

        add_hit(collect_hits, r, cid, [this, c]() {
            play_ui_click();
            selected_cat_num_ = c.cat_num;
            active_cat_grp_ = c.grp_name;
            active_cat_label_ = c.title;
            refresh_pinpointer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        ly += 54.0f;
    }

    // Right column: Subcategories of selected category
    float rx = x + pad + left_w + 24.0f;
    float rw = std::max(200.0f, (x + w - pad) - rx);
    const auto& subs = db_.subcategories(selected_cat_num_);
    D2D1_COLOR_F cc = category_color(selected_cat_num_);

    int cols = (rw >= 520.0f) ? 2 : 1;
    float gap = 12.0f;
    float sw = (rw - gap * (cols - 1)) / cols;
    float sh = 58.0f;

    for (size_t i = 0; i < subs.size(); ++i) {
        int col = static_cast<int>(i) % cols;
        int row = static_cast<int>(i) / cols;
        float sx = rx + col * (sw + gap);
        float sy = top_y + row * (sh + gap);
        if (sy + sh > y + h) break;

        D2D1_RECT_F sr = D2D1::RectF(sx, sy, sx + sw, sy + sh);
        std::string sid = "subcat_" + std::to_string(i);
        bool active = (active_cat_grp_ == subs[i].grp_name);
        draw_rounded_box(rt, sr, 9.0f, active ? D2D1::ColorF(cc.r, cc.g, cc.b, 0.16f) : theme_.card_bg,
                         active || is_hovered(sid) ? cc : theme_.card_border, active ? 1.8f : 1.0f);
        draw_text(rt, EncartaDatabase::cp1252_to_wide(subs[i].title), fmt_ui_bold_.Get(),
                  D2D1::RectF(sr.left + 14, sr.top + 8, sr.right - 14, sr.top + 30), theme_.text_primary);
        wchar_t sc[48];
        std::swprintf(sc, 48, L"%u articles  \u2014  click to browse in Pinpointer", subs[i].item_count);
        draw_text(rt, sc, fmt_ui_small_.Get(), D2D1::RectF(sr.left + 14, sr.top + 32, sr.right - 14, sr.bottom - 6), theme_.text_secondary);

        add_hit(collect_hits, sr, sid, [this, g = subs[i]]() {
            play_ui_click();
            active_cat_grp_ = g.grp_name;
            active_cat_label_ = g.title;
            sidebar_open_ = true;
            refresh_pinpointer();
            if (!pinpointer_results_.empty()) {
                navigate_to_article(pinpointer_results_[0], true);
            } else {
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        });
    }
}

void EncartaApp::render_audio_bar(ID2D1RenderTarget* rt, float w, float h, bool collect_hits) {
    float by = h - kAudioBarH;
    rt->FillRectangle(D2D1::RectF(0, by, w, h), brush(rt, rgba(0x111722)));
    rt->DrawLine(D2D1::Point2F(0, by), D2D1::Point2F(w, by), brush(rt, theme_.accent_teal), 1.5f);

    // Play/Pause + Stop buttons
    D2D1_RECT_F pp = D2D1::RectF(18, by + 12, 86, by + 44);
    draw_rounded_box(rt, pp, 7.0f, theme_.accent_teal);
    draw_text(rt, audio_.is_paused() ? L"\u25B6 Play" : L"\u23F8 Pause", fmt_center_.Get(), pp, rgba(0xFFFFFF));
    add_hit(collect_hits, pp, "aud_pp", [this]() { audio_.toggle_pause(); InvalidateRect(hwnd_, nullptr, FALSE); });

    D2D1_RECT_F st = D2D1::RectF(94, by + 12, 150, by + 44);
    draw_rounded_box(rt, st, 7.0f, theme_.chrome_elevated, theme_.border, 1.0f);
    draw_text(rt, L"\u25A0 Stop", fmt_center_.Get(), st, theme_.chrome_text);
    add_hit(collect_hits, st, "aud_stop", [this]() { audio_.stop(); InvalidateRect(hwnd_, nullptr, FALSE); });

    std::wstring badge = audio_.is_midi() ? L"MIDI" : L"MS-ADPCM 22kHz";
    std::wstring title = EncartaDatabase::cp1252_to_wide(audio_.current_title());
    draw_text(rt, badge + L"  \u00B7  " + title, fmt_ui_bold_.Get(),
              D2D1::RectF(168, by + 6, w - 160, by + 30), theme_.chrome_text);

    // Progress track
    double dur = std::max(0.01, audio_.duration_seconds());
    double pos = std::clamp(audio_.position_seconds(), 0.0, dur);
    float frac = static_cast<float>(pos / dur);
    float bar_l = 168.0f, bar_r = w - 160.0f;
    draw_rounded_box(rt, D2D1::RectF(bar_l, by + 36, bar_r, by + 42), 3.0f, rgba(0x283242));
    draw_rounded_box(rt, D2D1::RectF(bar_l, by + 36, bar_l + (bar_r - bar_l) * frac, by + 42), 3.0f, theme_.accent_gold);

    std::wstring time_s = format_mmss(pos) + L" / " + format_mmss(dur);
    draw_text(rt, time_s, fmt_center_.Get(), D2D1::RectF(w - 150, by + 10, w - 16, by + 46), theme_.chrome_muted);
}

void EncartaApp::render_lightbox(ID2D1RenderTarget* rt, float w, float h, bool collect_hits) {
    // Modal dark glass backdrop (absorbs clicks outside card to close)
    D2D1_RECT_F full = D2D1::RectF(0, 0, w, h);
    rt->FillRectangle(full, brush(rt, rgba(0x070A10, 0.84f)));

    float mw = std::min(1060.0f, w - 72.0f);
    float mh = std::min(780.0f, h - 64.0f);
    D2D1_RECT_F modal = D2D1::RectF((w - mw) * 0.5f, (h - mh) * 0.5f, (w + mw) * 0.5f, (h + mh) * 0.5f);

    // Clicking backdrop closes lightbox (register backdrop hit BEFORE modal interior hits)
    add_hit(collect_hits, full, "lb_backdrop", [this]() { close_lightbox(); });
    add_hit(collect_hits, modal, "lb_modal_eat", []() {}); // Absorb clicks inside modal

    draw_rounded_box(rt, modal, 14.0f, rgba(0x131822), theme_.accent_gold, 1.4f);

    // Header bar
    std::wstring title = EncartaDatabase::cp1252_to_wide(lightbox_ref_.title.empty() ? lightbox_ref_.r_id : lightbox_ref_.title);
    draw_text(rt, title, fmt_h2_.Get(), D2D1::RectF(modal.left + 22, modal.top + 14, modal.right - 220, modal.top + 44), rgba(0xFAF7F0));

    // Close button
    D2D1_RECT_F cls = D2D1::RectF(modal.right - 46, modal.top + 12, modal.right - 14, modal.top + 42);
    draw_rounded_box(rt, cls, 6.0f, is_hovered("lb_close") ? theme_.accent_crimson : rgba(0x232B3A));
    draw_text(rt, L"\u2715", fmt_center_.Get(), cls, rgba(0xFFFFFF));
    add_hit(collect_hits, cls, "lb_close", [this]() { close_lightbox(); });

    // Restoration info badge
    D2D1_RECT_F rbadge = D2D1::RectF(modal.right - 210, modal.top + 14, modal.right - 56, modal.top + 40);
    draw_rounded_box(rt, rbadge, 13.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
    draw_text(rt, remaster_2x_ ? L"2x Restored 24-Bit" : L"1x Original 24-Bit", fmt_center_.Get(), rbadge, rgba(0xFFFFFF));
    add_hit(collect_hits, rbadge, "lb_toggle_res", [this]() {
        remaster_2x_ = !remaster_2x_;
        open_lightbox(lightbox_ref_, lightbox_article_id_);
    });

    // Image stage
    float cap_h = 138.0f;
    D2D1_RECT_F stage = D2D1::RectF(modal.left + 20, modal.top + 54, modal.right - 20, modal.bottom - cap_h);
    draw_rounded_box(rt, stage, 10.0f, rgba(0x0B0E14), theme_.border, 1.0f);

    ComPtr<ID2D1Bitmap> bmp;
    auto git = gpu_bitmaps_.find(lightbox_img_key_);
    if (git != gpu_bitmaps_.end()) {
        bmp = git->second;
    } else {
        std::lock_guard<std::mutex> lock(img_mutex_);
        auto dit = decoded_images_.find(lightbox_img_key_);
        if (dit != decoded_images_.end()) {
            bmp = create_d2d_bitmap(rt, dit->second);
            if (bmp) gpu_bitmaps_[lightbox_img_key_] = bmp;
        }
    }

    if (bmp) {
        D2D1_SIZE_F bs = bmp->GetSize();
        float sw = (stage.right - stage.left) - 20.0f;
        float sh = (stage.bottom - stage.top) - 20.0f;
        float s = std::min(sw / std::max(1.0f, bs.width), sh / std::max(1.0f, bs.height));
        if (!lightbox_zoom_2x_) s = std::min(s, 1.5f);
        float dw = bs.width * s, dh = bs.height * s;
        float ox = stage.left + ((stage.right - stage.left) - dw) * 0.5f;
        float oy = stage.top + ((stage.bottom - stage.top) - dh) * 0.5f;
        rt->DrawBitmap(bmp.Get(), D2D1::RectF(ox, oy, ox + dw, oy + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
        bool failed = false;
        {
            std::lock_guard<std::mutex> lock(img_mutex_);
            failed = failed_images_.count(lightbox_img_key_) > 0;
        }
        if (!failed && !lightbox_ref_.stream_name.empty()) {
            int scale = remaster_2x_ ? 2 : 1;
            enqueue_media_decode(lightbox_img_key_, lightbox_ref_, false, scale, remaster_2x_, true);
            draw_text(rt, L"Decoding High-Res Encarta Media...", fmt_center_.Get(), stage, theme_.chrome_muted);
        } else {
            draw_text(rt, L"Preview Unavailable", fmt_center_.Get(), stage, theme_.chrome_muted);
        }
    }

    // Caption & Credit Footer
    float fy = stage.bottom + 12.0f;
    std::wstring cap = EncartaDatabase::cp1252_to_wide(lightbox_ref_.caption);
    if (cap.empty()) cap = L"Encarta '95 Multimedia Archive  (" + utf8_to_wide(lightbox_ref_.stream_name) + L")";
    draw_text(rt, cap, fmt_caption_.Get(), D2D1::RectF(modal.left + 22, fy, modal.right - 160, modal.bottom - 34), rgba(0xDCE4EF));

    if (!lightbox_ref_.credit.empty()) {
        draw_text(rt, L"Credit: " + EncartaDatabase::cp1252_to_wide(lightbox_ref_.credit), fmt_ui_small_.Get(),
                  D2D1::RectF(modal.left + 22, modal.bottom - 30, modal.right - 160, modal.bottom - 10), theme_.accent_gold);
    }

    if (lightbox_article_id_ != 0xFFFFFFFFu && (!has_article_ || current_article_.topic_id != lightbox_article_id_)) {
        D2D1_RECT_F jbtn = D2D1::RectF(modal.right - 148, modal.bottom - 48, modal.right - 20, modal.bottom - 14);
        draw_rounded_box(rt, jbtn, 7.0f, theme_.accent_teal);
        draw_text(rt, L"Open Article", fmt_center_.Get(), jbtn, rgba(0xFFFFFF));
        add_hit(collect_hits, jbtn, "lb_jump_art", [this, tid = lightbox_article_id_]() {
            close_lightbox();
            navigate_to_article(tid, true);
        });
    }
}

void EncartaApp::render_atlas_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    const auto& atlas = db_.atlas();
    if (!atlas.is_open()) {
        draw_text(rt, L"ENCYC95/ATLAS.M12 World Atlas archive was not found on this disc.", fmt_h2_.Get(),
                  D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), theme_.text_secondary);
        return;
    }

    if (atlas_map_idx_ <= 0) atlas_select_map(atlas.default_globe_map_idx());
    const AtlasMap* cur_map = atlas.get_map(atlas_map_idx_);
    if (!cur_map) return;

    float pad = 18.0f;
    float left_w = 244.0f;
    float right_w = std::min(308.0f, std::max(250.0f, w * 0.255f));
    float body_y = y + 14.0f;
    float body_h = std::max(200.0f, h - 28.0f);

    // ------------------------------------------------------------------------
    // 1. Left Column: Place Finder (5,768 places) + 6 Quick 3D Globe Views
    // ------------------------------------------------------------------------
    D2D1_RECT_F left_card = D2D1::RectF(x + pad, body_y, x + pad + left_w, body_y + body_h);
    atlas_left_rect_ = left_card;
    draw_rounded_box(rt, left_card, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);

    float lx = left_card.left + 12.0f;
    float ly = left_card.top + 12.0f;
    float lw = left_w - 24.0f;

    draw_text(rt, L"WORLD ATLAS FINDER", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 18), theme_.accent_gold);
    ly += 20.0f;
    wchar_t acnt[64];
    std::swprintf(acnt, 64, L"%zu Maps  \u00B7  %zu Places", atlas.map_count(), atlas.feature_count());
    draw_text(rt, acnt, fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 16), theme_.text_secondary);
    ly += 22.0f;

    // Live Place Search Box
    D2D1_RECT_F sbox = D2D1::RectF(lx, ly, lx + lw, ly + 32.0f);
    draw_rounded_box(rt, sbox, 7.0f, dark_reading_ ? rgba(0x0E131B) : rgba(0xFFFFFF),
                     atlas_search_focused_ ? theme_.accent_teal : theme_.card_border, atlas_search_focused_ ? 1.6f : 1.0f);
    std::wstring disp_q = atlas_search_text_.empty()
        ? (atlas_search_focused_ ? L"" : L"Find city, country, sea...")
        : atlas_search_text_;
    if (atlas_search_focused_ && caret_visible_) disp_q += L"|";
    draw_text(rt, disp_q, fmt_ui_.Get(), D2D1::RectF(sbox.left + 8, sbox.top, sbox.right - 24, sbox.bottom),
              (atlas_search_text_.empty() && !atlas_search_focused_) ? theme_.text_secondary : theme_.text_primary);
    add_hit(collect_hits, sbox, "atlas_search_box", [this]() {
        search_focused_ = false;
        atlas_search_focused_ = true;
        caret_visible_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    if (!atlas_search_text_.empty()) {
        D2D1_RECT_F clr = D2D1::RectF(sbox.right - 22, sbox.top + 4, sbox.right - 4, sbox.bottom - 4);
        draw_text(rt, L"\u2715", fmt_center_.Get(), clr, theme_.text_secondary);
        add_hit(collect_hits, clr, "atlas_search_clr", [this]() {
            atlas_search_text_.clear();
            atlas_refresh_search();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }
    ly += 40.0f;

    // 6 Quick 3D Globe Views (2x3 Grid)
    draw_text(rt, L"3D GLOBE VIEWS", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 16), theme_.accent_teal);
    ly += 20.0f;
    struct GlobeShortcut { int idx; const wchar_t* label; };
    const GlobeShortcut globes[] = {
        {281, L"N. America"}, {290, L"Europe"},     {291, L"Africa"},
        {279, L"Asia"},       {254, L"S. America"}, {280, L"Australia"}
    };
    float gpw = (lw - 6.0f) * 0.5f;
    for (int i = 0; i < 6; ++i) {
        int col = i % 2;
        int row = i / 2;
        D2D1_RECT_F gr = D2D1::RectF(lx + col * (gpw + 6.0f), ly + row * 28.0f,
                                     lx + col * (gpw + 6.0f) + gpw, ly + row * 28.0f + 24.0f);
        bool on = (atlas_map_idx_ == globes[i].idx);
        std::string gid = "atlas_glb_" + std::to_string(i);
        draw_rounded_box(rt, gr, 6.0f,
                         on ? theme_.accent_teal : (is_hovered(gid) ? theme_.page_bg : rgba(0x161D28, dark_reading_ ? 0.9f : 0.08f)),
                         on ? theme_.accent_teal : theme_.card_border, 1.0f);
        draw_text(rt, globes[i].label, fmt_center_.Get(), gr, on ? rgba(0xFFFFFF) : theme_.text_primary);
        add_hit(collect_hits, gr, gid, [this, idx = globes[i].idx]() {
            play_ui_click();
            atlas_select_map(idx);
        });
    }
    ly += 90.0f;
    rt->DrawLine(D2D1::Point2F(left_card.left + 8, ly), D2D1::Point2F(left_card.right - 8, ly), brush(rt, theme_.card_border), 1.0f);
    ly += 6.0f;

    // Virtualized Place Search Results List
    float list_top = ly;
    float list_h = std::max(40.0f, left_card.bottom - list_top - 8.0f);
    const float row_h = 38.0f;
    float max_sc = std::max(0.0f, atlas_search_results_.size() * row_h - list_h + 8.0f);
    atlas_search_scroll_ = std::clamp(atlas_search_scroll_, 0.0f, max_sc);

    rt->PushAxisAlignedClip(D2D1::RectF(left_card.left + 4, list_top, left_card.right - 4, left_card.bottom - 4), D2D1_ANTIALIAS_MODE_ALIASED);
    size_t f0 = static_cast<size_t>(std::max(0.0f, std::floor(atlas_search_scroll_ / row_h)));
    size_t vcnt = static_cast<size_t>(std::ceil(list_h / row_h)) + 2;
    const auto& all_feats = atlas.features();
    for (size_t i = f0; i < atlas_search_results_.size() && i < f0 + vcnt; ++i) {
        size_t fi = atlas_search_results_[i];
        const auto& f = all_feats[fi];
        float ry = list_top + i * row_h - atlas_search_scroll_;
        D2D1_RECT_F rr = D2D1::RectF(left_card.left + 8, ry + 1, left_card.right - 10, ry + row_h - 2);
        std::string rid = "atlas_f_" + std::to_string(fi);
        bool sel = (atlas_selected_hs_ >= 0 && atlas_selected_hs_ < static_cast<int>(atlas_hotspots_.size()) &&
                    atlas_hotspots_[atlas_selected_hs_].feature_idx == static_cast<int>(fi));
        if (sel) {
            draw_rounded_box(rt, rr, 6.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
        } else if (is_hovered(rid)) {
            draw_rounded_box(rt, rr, 6.0f, dark_reading_ ? rgba(0x232B3A) : rgba(0xEAE4D6));
        }
        bool has_wav = !f.wav_stream.empty();
        draw_text(rt, EncartaDatabase::cp1252_to_wide(f.name), sel ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                  D2D1::RectF(rr.left + 8, rr.top + 2, rr.right - (has_wav ? 24 : 8), rr.top + 20),
                  sel ? rgba(0xFFFFFF) : theme_.text_primary);
        const AtlasMap* fm = atlas.get_map(f.map_idx);
        std::wstring sub = fm ? EncartaDatabase::cp1252_to_wide(fm->name) : L"World Atlas";
        draw_text(rt, sub, fmt_ui_small_.Get(),
                  D2D1::RectF(rr.left + 8, rr.top + 19, rr.right - (has_wav ? 24 : 8), rr.bottom),
                  sel ? rgba(0xC8F0EC) : theme_.text_secondary);
        if (has_wav) {
            draw_text(rt, L"\U0001F50A", fmt_center_.Get(),
                      D2D1::RectF(rr.right - 24, rr.top + 4, rr.right - 4, rr.bottom - 4), theme_.accent_gold);
        }
        if (rr.bottom > list_top && rr.top < left_card.bottom) {
            D2D1_RECT_F hr = D2D1::RectF(rr.left, std::max(list_top, rr.top), rr.right, std::min(left_card.bottom, rr.bottom));
            add_hit(collect_hits, hr, rid, [this, fi]() {
                play_ui_click();
                atlas_search_focused_ = false;
                const auto& feat = db_.atlas().features()[fi];
                if (feat.map_idx > 0) {
                    atlas_select_map(feat.map_idx, static_cast<int>(fi));
                }
            });
        }
    }
    rt->PopAxisAlignedClip();

    // ------------------------------------------------------------------------
    // 2. Right Column: Place Inspector + Pronunciation + Legend + Map Places
    // ------------------------------------------------------------------------
    float rx = x + w - pad - right_w;
    D2D1_RECT_F right_card = D2D1::RectF(rx, body_y, rx + right_w, body_y + body_h);
    atlas_right_rect_ = right_card;
    draw_rounded_box(rt, right_card, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);

    // ------------------------------------------------------------------------
    // 3. Center Interactive Cartography Stage (2x Restored .DI$ + Vector PLY2)
    // ------------------------------------------------------------------------
    float stage_x = left_card.right + 14.0f;
    float stage_w = std::max(260.0f, rx - stage_x - 14.0f);
    D2D1_RECT_F stage = D2D1::RectF(stage_x, body_y, stage_x + stage_w, body_y + body_h);
    // Seamless deep space (#000000) backdrop for Level-1 3D Globes so Earth floats cleanly!
    draw_rounded_box(rt, stage, 12.0f, (cur_map->level == 1) ? rgba(0x000000) : rgba(0x0D121B), theme_.accent_gold, 1.2f);

    // Top Stage Header: Breadcrumb Trail + Zoom Out + Legend Toggle
    float top_bar_h = 46.0f;
    D2D1_RECT_F sbar = D2D1::RectF(stage.left + 1, stage.top + 1, stage.right - 1, stage.top + top_bar_h);
    rt->FillRectangle(sbar, brush(rt, rgba(0x131A26)));
    rt->DrawLine(D2D1::Point2F(stage.left, sbar.bottom), D2D1::Point2F(stage.right, sbar.bottom), brush(rt, rgba(0x273244)), 1.0f);

    // Build parent breadcrumb chain (root globe -> ... -> current map)
    std::vector<const AtlasMap*> crumbs;
    const AtlasMap* walk = cur_map;
    for (int depth = 0; walk && depth < 6; ++depth) {
        crumbs.push_back(walk);
        walk = (walk->parent_idx > 0 && walk->parent_idx != walk->index) ? atlas.get_map(walk->parent_idx) : nullptr;
    }
    std::reverse(crumbs.begin(), crumbs.end());

    // Right-side stage controls first (Legend + Zoom Out)
    float sbx = stage.right - 12.0f;
    D2D1_RECT_F leg_btn = D2D1::RectF(sbx - 74.0f, stage.top + 9, sbx, stage.top + 37);
    draw_rounded_box(rt, leg_btn, 6.0f, atlas_show_legend_ ? theme_.accent_gold : (is_hovered("atlas_leg") ? rgba(0x253042) : rgba(0x1A2230)),
                     theme_.accent_gold, 1.0f);
    draw_text(rt, L"Legend", fmt_center_.Get(), leg_btn, atlas_show_legend_ ? rgba(0x11151C) : theme_.accent_gold);
    add_hit(collect_hits, leg_btn, "atlas_leg", [this]() {
        play_ui_click();
        atlas_show_legend_ = !atlas_show_legend_;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    sbx = leg_btn.left - 8.0f;

    if (cur_map->parent_idx > 0) {
        D2D1_RECT_F zout = D2D1::RectF(sbx - 94.0f, stage.top + 9, sbx, stage.top + 37);
        draw_rounded_box(rt, zout, 6.0f, is_hovered("atlas_zout") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"\u2191 Zoom Out", fmt_center_.Get(), zout, rgba(0xFFFFFF));
        add_hit(collect_hits, zout, "atlas_zout", [this, pidx = cur_map->parent_idx]() {
            play_ui_click();
            atlas_select_map(pidx);
        });
        sbx = zout.left - 8.0f;
    }

    // Draw clickable breadcrumbs along left side of stage bar
    float cx_b = stage.left + 14.0f;
    for (size_t ci = 0; ci < crumbs.size(); ++ci) {
        bool is_last = (ci + 1 == crumbs.size());
        std::wstring clbl = EncartaDatabase::cp1252_to_wide(crumbs[ci]->name);
        float cw_b = std::min(180.0f, std::max(54.0f, static_cast<float>(clbl.size()) * 7.6f + 16.0f));
        if (cx_b + cw_b > sbx - 4.0f) break;
        D2D1_RECT_F cr = D2D1::RectF(cx_b, stage.top + 10, cx_b + cw_b, stage.top + 36);
        std::string cid = "atlas_crumb_" + std::to_string(ci);
        if (!is_last) {
            draw_rounded_box(rt, cr, 5.0f, is_hovered(cid) ? rgba(0x243043) : rgba(0x18202D));
            draw_text(rt, clbl, fmt_center_.Get(), cr, rgba(0xA8B8CD));
            add_hit(collect_hits, cr, cid, [this, idx = crumbs[ci]->index]() {
                play_ui_click();
                atlas_select_map(idx);
            });
            cx_b = cr.right + 4.0f;
            draw_text(rt, L"\u203A", fmt_center_.Get(), D2D1::RectF(cx_b, stage.top + 10, cx_b + 12, stage.top + 36), theme_.accent_gold);
            cx_b += 14.0f;
        } else {
            draw_text(rt, clbl, fmt_ui_bold_.Get(), D2D1::RectF(cx_b + 2, stage.top + 8, sbx - 6, stage.top + 38), rgba(0xFAF7F0));
        }
    }

    // Load & Cache Map .DI$ Bitmap (2x Lanczos-3 Restored when remaster_2x_ is ON)
    int scale = remaster_2x_ ? 2 : 1;
    std::string mkey = "atlas_map:" + std::to_string(atlas_map_idx_) + ":" + std::to_string(scale);
    ComPtr<ID2D1Bitmap> map_bmp;
    auto git = gpu_bitmaps_.find(mkey);
    if (git != gpu_bitmaps_.end()) {
        map_bmp = git->second;
    } else {
        ImageBGRA mimg;
        {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto dit = decoded_images_.find(mkey);
            if (dit != decoded_images_.end()) mimg = dit->second;
        }
        if (!mimg.valid() && atlas.load_map_image(atlas_map_idx_, mimg, remaster_2x_)) {
            std::lock_guard<std::mutex> lock(img_mutex_);
            if (decoded_images_.size() > 700) {
                for (auto it = decoded_images_.begin(); it != decoded_images_.end(); ) {
                    if (it->first.rfind("atlas_map:", 0) == 0 && it->first != mkey) {
                        it = decoded_images_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            decoded_images_[mkey] = mimg;
        }
        if (mimg.valid()) {
            map_bmp = create_d2d_bitmap(rt, mimg);
            if (map_bmp) gpu_bitmaps_[mkey] = map_bmp;
        }
    }

    float bot_bar_h = 38.0f;
    float map_area_top = sbar.bottom + 14.0f;
    float map_area_bot = stage.bottom - bot_bar_h - 12.0f;
    float map_area_l = stage.left + (cur_map->level == 1 ? 46.0f : 16.0f);
    float map_area_r = stage.right - (cur_map->level == 1 ? 46.0f : 16.0f);
    float avail_w = std::max(120.0f, map_area_r - map_area_l);
    float avail_h = std::max(120.0f, map_area_bot - map_area_top);

    atlas_map_dst_ = {};
    if (map_bmp) {
        D2D1_SIZE_F bs = map_bmp->GetSize();
        float s = std::min(avail_w / std::max(1.0f, bs.width), avail_h / std::max(1.0f, bs.height));
        float dw = bs.width * s;
        float dh = bs.height * s;
        float ox = map_area_l + (avail_w - dw) * 0.5f;
        float oy = map_area_top + (avail_h - dh) * 0.5f;
        atlas_map_dst_ = D2D1::RectF(ox, oy, ox + dw, oy + dh);

        rt->DrawBitmap(map_bmp.Get(), atlas_map_dst_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        if (cur_map->level != 1) {
            rt->DrawRectangle(atlas_map_dst_, brush(rt, rgba(0xDFAD52, 0.35f)), 1.0f);
        }

        // Draw crisp vector PLY2 highlight for Selected & Hovered regions/cities!
        rt->PushAxisAlignedClip(atlas_map_dst_, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (atlas_selected_hs_ >= 0 && atlas_selected_hs_ < static_cast<int>(atlas_hotspots_.size())) {
            const auto& shs = atlas_hotspots_[atlas_selected_hs_];
            draw_ply2_overlay(rt, shs.geom, atlas_map_dst_, atlas_src_w_, atlas_src_h_,
                              rgba(0xDFAD52, 0.24f), theme_.accent_gold, 2.2f);
            // Add a crisp glowing location beacon for small cities/landmarks so selection pops immediately!
            if (shs.geom.area_estimate() < 1200.0f) {
                float sx_m = (atlas_map_dst_.right - atlas_map_dst_.left) / static_cast<float>(atlas_src_w_);
                float sy_m = (atlas_map_dst_.bottom - atlas_map_dst_.top) / static_cast<float>(atlas_src_h_);
                float bx = atlas_map_dst_.left + 0.5f * (shs.geom.x1 + shs.geom.x2) * sx_m;
                float by = atlas_map_dst_.top + 0.5f * (shs.geom.y1 + shs.geom.y2) * sy_m;
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 13.0f, 13.0f), brush(rt, rgba(0xDFAD52, 0.32f)));
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 9.0f, 9.0f), brush(rt, theme_.accent_gold), 2.0f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 3.8f, 3.8f), brush(rt, theme_.accent_teal));
            }
        }
        if (atlas_hover_hs_ >= 0 && atlas_hover_hs_ < static_cast<int>(atlas_hotspots_.size()) && atlas_hover_hs_ != atlas_selected_hs_) {
            const auto& hhs = atlas_hotspots_[atlas_hover_hs_];
            D2D1_COLOR_F col = (hhs.zoom_map_idx > 0) ? theme_.accent_teal : theme_.accent_gold;
            draw_ply2_overlay(rt, hhs.geom, atlas_map_dst_, atlas_src_w_, atlas_src_h_,
                              D2D1::ColorF(col.r, col.g, col.b, 0.22f), col, 2.0f);
        }
        rt->PopAxisAlignedClip();

        // Floating Hover Tooltip
        if (atlas_hover_hs_ >= 0 && atlas_hover_hs_ < static_cast<int>(atlas_hotspots_.size())) {
            const auto& hhs = atlas_hotspots_[atlas_hover_hs_];
            std::wstring tip = EncartaDatabase::cp1252_to_wide(hhs.display_name);
            if (hhs.zoom_map_idx > 0) tip += L"  (Click to Zoom)";
            else if (!hhs.wav_stream.empty()) tip += L"  (\U0001F50A)";
            float tw = std::min(280.0f, std::max(100.0f, static_cast<float>(tip.size()) * 7.2f + 22.0f));
            float tx = std::clamp(mouse_x_ + 14.0f, stage.left + 10.0f, stage.right - tw - 10.0f);
            float ty = std::clamp(mouse_y_ - 34.0f, sbar.bottom + 8.0f, stage.bottom - bot_bar_h - 34.0f);
            D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 28.0f);
            draw_rounded_box(rt, tr, 6.0f, rgba(0x111722, 0.94f), theme_.accent_gold, 1.0f);
            draw_text(rt, tip, fmt_center_.Get(), tr, rgba(0xFAF7F0));
        }
    }

    // Level-1 3D Globe Compass Rotation Arrows (N / S / W / E)!
    if (cur_map->level == 1) {
        auto draw_compass = [&](const std::string& id, const wchar_t* glyph, int target_idx, float cx_c, float cy_c) {
            if (target_idx <= 0) return;
            const AtlasMap* tm = atlas.get_map(target_idx);
            if (!tm) return;
            bool hov = is_hovered(id);
            float rad = 18.0f;
            D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(cx_c, cy_c), rad, rad);
            rt->FillEllipse(e, brush(rt, hov ? theme_.accent_gold : rgba(0x182130, 0.90f)));
            rt->DrawEllipse(e, brush(rt, theme_.accent_gold), 1.4f);
            draw_text(rt, glyph, fmt_center_.Get(), D2D1::RectF(cx_c - rad, cy_c - rad, cx_c + rad, cy_c + rad),
                      hov ? rgba(0x11151C) : theme_.accent_gold);
            add_hit(collect_hits, D2D1::RectF(cx_c - rad, cy_c - rad, cx_c + rad, cy_c + rad), id, [this, target_idx]() {
                play_ui_click();
                atlas_select_map(target_idx);
            });
        };
        float mid_x = (stage.left + stage.right) * 0.5f;
        float mid_y = (map_area_top + map_area_bot) * 0.5f;
        draw_compass("atlas_cmp_n", L"\u25B2", cur_map->compass_n, mid_x, sbar.bottom + 24.0f);
        draw_compass("atlas_cmp_s", L"\u25BC", cur_map->compass_s, mid_x, stage.bottom - bot_bar_h - 22.0f);
        draw_compass("atlas_cmp_w", L"\u25C0", cur_map->compass_w, stage.left + 24.0f, mid_y);
        draw_compass("atlas_cmp_e", L"\u25B6", cur_map->compass_e, stage.right - 24.0f, mid_y);
    }

    // Bottom Stage Bar: Cartographic Distance Scale Bar + Level Badge
    D2D1_RECT_F bbar = D2D1::RectF(stage.left + 1, stage.bottom - bot_bar_h, stage.right - 1, stage.bottom - 1);
    rt->FillRectangle(bbar, brush(rt, rgba(0x131A26)));
    rt->DrawLine(D2D1::Point2F(stage.left, bbar.top), D2D1::Point2F(stage.right, bbar.top), brush(rt, rgba(0x273244)), 1.0f);

    if (cur_map->scale_miles > 0) {
        float bar_x = stage.left + 16.0f;
        float bar_y = bbar.top + 22.0f;
        float bar_w = 88.0f;
        rt->DrawLine(D2D1::Point2F(bar_x, bar_y), D2D1::Point2F(bar_x + bar_w, bar_y), brush(rt, theme_.accent_gold), 2.0f);
        rt->DrawLine(D2D1::Point2F(bar_x, bar_y - 5), D2D1::Point2F(bar_x, bar_y + 1), brush(rt, theme_.accent_gold), 1.6f);
        rt->DrawLine(D2D1::Point2F(bar_x + bar_w * 0.5f, bar_y - 3), D2D1::Point2F(bar_x + bar_w * 0.5f, bar_y + 1), brush(rt, theme_.accent_gold), 1.2f);
        rt->DrawLine(D2D1::Point2F(bar_x + bar_w, bar_y - 5), D2D1::Point2F(bar_x + bar_w, bar_y + 1), brush(rt, theme_.accent_gold), 1.6f);
        int km = static_cast<int>(std::lround(cur_map->scale_miles * 1.60934));
        wchar_t sbuf[64];
        std::swprintf(sbuf, 64, L"Scale: %u mi (%d km)", cur_map->scale_miles, km);
        draw_text(rt, sbuf, fmt_ui_small_.Get(), D2D1::RectF(bar_x + bar_w + 10, bbar.top + 8, bar_x + bar_w + 200, bbar.bottom - 4), rgba(0xC5D2E3));
    } else {
        draw_text(rt, L"Use Compass Arrows or Keyboard Arrows to Spin 3D Globe", fmt_ui_small_.Get(),
                  D2D1::RectF(stage.left + 16, bbar.top + 8, stage.right - 160, bbar.bottom - 4), rgba(0x9BAAC0));
    }
    std::wstring lvl_str = utf8_to_wide(AtlasEngine::level_label(cur_map->level));
    draw_text(rt, lvl_str, fmt_ui_small_.Get(), D2D1::RectF(stage.right - 150, bbar.top + 8, stage.right - 14, bbar.bottom - 4), theme_.accent_teal);

    // ------------------------------------------------------------------------
    // 4. Populate Right Place Inspector Panel
    // ------------------------------------------------------------------------
    rt->PushAxisAlignedClip(right_card, D2D1_ANTIALIAS_MODE_ALIASED);
    float ix = right_card.left + 14.0f;
    float iy = right_card.top + 14.0f;
    float iw = right_w - 28.0f;

    // Resolve active subject: selected hotspot OR current map
    std::string subj_name = cur_map->name;
    std::string subj_wav;
    uint32_t subj_ctx = 0;
    int subj_zoom = 0;
    std::wstring subj_sub = utf8_to_wide(AtlasEngine::level_label(cur_map->level));

    if (atlas_selected_hs_ >= 0 && atlas_selected_hs_ < static_cast<int>(atlas_hotspots_.size())) {
        const auto& hs = atlas_hotspots_[atlas_selected_hs_];
        subj_name = hs.display_name;
        subj_wav = hs.wav_stream;
        subj_ctx = hs.context_id;
        subj_zoom = hs.zoom_map_idx;
        subj_sub = L"On " + EncartaDatabase::cp1252_to_wide(cur_map->name) + L" map";
    } else {
        // Look up pronunciation & article for current map name itself
        for (const auto& f : all_feats) {
            if (f.name_lower == cur_map->name_lower) {
                subj_wav = f.wav_stream;
                subj_ctx = f.context_id;
                break;
            }
        }
    }

    uint32_t subj_tid = (subj_ctx != 0) ? db_.resolve_context_id(subj_ctx) : 0xFFFFFFFFu;
    if (subj_tid == 0xFFFFFFFFu) subj_tid = db_.find_article_by_title(subj_name);

    draw_text(rt, L"PLACE INSPECTOR", fmt_ui_small_.Get(), D2D1::RectF(ix, iy, ix + iw, iy + 16), theme_.accent_gold);
    iy += 18.0f;
    draw_text(rt, EncartaDatabase::cp1252_to_wide(subj_name), fmt_h1_.Get(), D2D1::RectF(ix, iy, ix + iw, iy + 32), theme_.text_heading);
    iy += 32.0f;
    draw_text(rt, subj_sub, fmt_ui_small_.Get(), D2D1::RectF(ix, iy, ix + iw, iy + 18), theme_.text_secondary);
    iy += 26.0f;

    // Action Buttons: Spoken GSM 6.10 Pronunciation + Read Encyclopedia Article + Zoom In
    if (!subj_wav.empty()) {
        D2D1_RECT_F pbtn = D2D1::RectF(ix, iy, ix + iw, iy + 34.0f);
        draw_rounded_box(rt, pbtn, 7.0f, is_hovered("atlas_pron") ? rgba(0xE8B960) : theme_.accent_gold);
        draw_text(rt, L"\U0001F50A  Pronounce Place Name", fmt_center_.Get(), pbtn, rgba(0x11151C));
        add_hit(collect_hits, pbtn, "atlas_pron", [this, wv = subj_wav, nm = subj_name]() {
            atlas_play_pronunciation(wv, nm);
        });
        iy += 40.0f;
    }
    if (subj_tid != 0xFFFFFFFFu) {
        D2D1_RECT_F abtn = D2D1::RectF(ix, iy, ix + iw, iy + 34.0f);
        draw_rounded_box(rt, abtn, 7.0f, is_hovered("atlas_art") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"Read Encyclopedia Article  \u2192", fmt_center_.Get(), abtn, rgba(0xFFFFFF));
        add_hit(collect_hits, abtn, "atlas_art", [this, subj_tid]() {
            play_ui_click();
            navigate_to_article(subj_tid, true);
        });
        iy += 40.0f;
    }
    if (subj_zoom > 0 && subj_zoom != atlas_map_idx_) {
        const AtlasMap* zm = atlas.get_map(subj_zoom);
        std::wstring zlbl = L"Zoom Into " + (zm ? EncartaDatabase::cp1252_to_wide(zm->name) : L"Region") + L" Map";
        D2D1_RECT_F zbtn = D2D1::RectF(ix, iy, ix + iw, iy + 32.0f);
        draw_rounded_box(rt, zbtn, 7.0f, is_hovered("atlas_zin") ? theme_.sidebar_active : theme_.page_bg, theme_.accent_teal, 1.2f);
        draw_text(rt, zlbl, fmt_center_.Get(), zbtn, is_hovered("atlas_zin") ? rgba(0xFFFFFF) : theme_.accent_teal);
        add_hit(collect_hits, zbtn, "atlas_zin", [this, subj_zoom]() {
            play_ui_click();
            atlas_select_map(subj_zoom);
        });
        iy += 38.0f;
    }

    // Optional Map Legend Panel (LEGEND.DIB)
    if (atlas_show_legend_) {
        std::string lkey = "atlas_legend";
        ComPtr<ID2D1Bitmap> lbmp;
        auto lgit = gpu_bitmaps_.find(lkey);
        if (lgit != gpu_bitmaps_.end()) {
            lbmp = lgit->second;
        } else {
            ImageBGRA limg;
            if (atlas.load_legend_image(limg)) {
                lbmp = create_d2d_bitmap(rt, limg);
                if (lbmp) gpu_bitmaps_[lkey] = lbmp;
            }
        }
        if (lbmp) {
            D2D1_SIZE_F ls = lbmp->GetSize();
            float lh = std::min(190.0f, iw * (ls.height / std::max(1.0f, ls.width)));
            D2D1_RECT_F lbox = D2D1::RectF(ix, iy, ix + iw, iy + lh + 8.0f);
            draw_rounded_box(rt, lbox, 8.0f, rgba(0xFFFFFF), theme_.card_border, 1.0f);
            rt->DrawBitmap(lbmp.Get(), D2D1::RectF(ix + 4, iy + 4, ix + iw - 4, iy + lh + 4), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            iy += lh + 16.0f;
        }
    }

    rt->DrawLine(D2D1::Point2F(ix, iy), D2D1::Point2F(ix + iw, iy), brush(rt, theme_.card_border), 1.0f);
    iy += 10.0f;

    // Deduplicated List of Places & Zoomable Regions on Current Map
    draw_text(rt, L"PLACES & REGIONS ON THIS MAP", fmt_ui_small_.Get(), D2D1::RectF(ix, iy, ix + iw, iy + 18), theme_.accent_teal);
    iy += 22.0f;

    float plist_top = iy;
    float plist_h = std::max(40.0f, right_card.bottom - plist_top - 8.0f);

    // Build deduplicated display indices
    std::vector<int> unique_hs;
    std::unordered_set<std::string> seen_names;
    for (int i = 0; i < static_cast<int>(atlas_hotspots_.size()); ++i) {
        const auto& hs = atlas_hotspots_[i];
        if (hs.display_name.empty()) continue;
        std::string key = EncartaDatabase::to_lower_ascii(hs.display_name);
        if (seen_names.insert(key).second) {
            unique_hs.push_back(i);
        }
    }

    const float prow_h = 30.0f;
    float max_ps = std::max(0.0f, unique_hs.size() * prow_h - plist_h + 8.0f);
    atlas_places_scroll_ = std::clamp(atlas_places_scroll_, 0.0f, max_ps);

    rt->PushAxisAlignedClip(D2D1::RectF(right_card.left + 4, plist_top, right_card.right - 4, right_card.bottom - 4), D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t ui = 0; ui < unique_hs.size(); ++ui) {
        int hi = unique_hs[ui];
        const auto& hs = atlas_hotspots_[hi];
        float py = plist_top + ui * prow_h - atlas_places_scroll_;
        if (py + prow_h < plist_top || py > right_card.bottom) continue;
        D2D1_RECT_F pr = D2D1::RectF(ix, py + 1, ix + iw, py + prow_h - 1);
        std::string pid = "atlas_mp_" + std::to_string(hi);
        bool sel = (hi == atlas_selected_hs_);
        if (sel) {
            draw_rounded_box(rt, pr, 6.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
        } else if (is_hovered(pid)) {
            draw_rounded_box(rt, pr, 6.0f, dark_reading_ ? rgba(0x232B3A) : rgba(0xEAE4D6));
        }
        bool has_zoom = (hs.zoom_map_idx > 0 && hs.zoom_map_idx != atlas_map_idx_);
        bool has_wav = !hs.wav_stream.empty();
        float right_pad = (has_zoom ? 20.0f : 0.0f) + (has_wav ? 20.0f : 0.0f) + 6.0f;
        draw_text(rt, EncartaDatabase::cp1252_to_wide(hs.display_name), sel ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                  D2D1::RectF(pr.left + 8, pr.top, pr.right - right_pad, pr.bottom),
                  sel ? rgba(0xFFFFFF) : theme_.text_primary);
        if (has_wav) {
            draw_text(rt, L"\U0001F50A", fmt_center_.Get(),
                      D2D1::RectF(pr.right - right_pad, pr.top, pr.right - right_pad + 20, pr.bottom), theme_.accent_gold);
        }
        if (has_zoom) {
            draw_text(rt, L"\u2192", fmt_center_.Get(),
                      D2D1::RectF(pr.right - 20, pr.top, pr.right - 2, pr.bottom), sel ? rgba(0xFFFFFF) : theme_.accent_teal);
        }
        D2D1_RECT_F hr = D2D1::RectF(pr.left, std::max(plist_top, pr.top), pr.right, std::min(right_card.bottom, pr.bottom));
        add_hit(collect_hits, hr, pid, [this, hi, has_zoom, zidx = hs.zoom_map_idx]() {
            play_ui_click();
            if (atlas_selected_hs_ == hi && has_zoom) {
                atlas_select_map(zidx);
            } else {
                atlas_selected_hs_ = hi;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        });
    }
    rt->PopAxisAlignedClip();
    rt->PopAxisAlignedClip();
}

void EncartaApp::render_timeline_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    const auto& tl = db_.timeline();
    if (!tl.is_open()) {
        draw_text(rt, L"ENCYC95/TIMELINE.M12 Historical Timeline archive was not found on this disc.", fmt_h2_.Get(),
                  D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), theme_.text_secondary);
        return;
    }

    float pad = 16.0f;
    float top_h = 44.0f;

    // ------------------------------------------------------------------------
    // 1. Top Era Navigation Bar + Live Year Badge + Pan Arrows
    // ------------------------------------------------------------------------
    D2D1_RECT_F top_bar = D2D1::RectF(x + pad, y + 10.0f, x + w - pad, y + 10.0f + top_h);
    draw_rounded_box(rt, top_bar, 10.0f, rgba(0x131924), theme_.accent_gold, 1.0f);

    float mural_w = (w - pad * 2.0f);
    float mural_h = std::clamp(h * 0.41f, 240.0f, 356.0f);
    float mural_scale = mural_h / static_cast<float>(TimelineEngine::kPanoramaHeight);
    float vis_src_w = mural_w / std::max(0.1f, mural_scale);
    float max_sx = std::max(0.0f, static_cast<float>(TimelineEngine::kPanoramaWidth) - vis_src_w);
    timeline_scroll_x_ = std::clamp(timeline_scroll_x_, 0.0f, max_sx);

    int32_t center_year = tl.x_to_year(timeline_scroll_x_ + vis_src_w * 0.5f);
    std::wstring yr_lbl = utf8_to_wide(TimelineEngine::format_year(center_year));

    D2D1_RECT_F ybadge = D2D1::RectF(top_bar.left + 10, top_bar.top + 7, top_bar.left + 148, top_bar.bottom - 7);
    draw_rounded_box(rt, ybadge, 6.0f, theme_.accent_gold);
    draw_text(rt, yr_lbl, fmt_center_.Get(), ybadge, rgba(0x11151C));

    // Right Pan Arrows
    float px_r = top_bar.right - 10.0f;
    D2D1_RECT_F pan_r = D2D1::RectF(px_r - 32, top_bar.top + 8, px_r, top_bar.bottom - 8);
    draw_rounded_box(rt, pan_r, 6.0f, is_hovered("tl_pan_r") ? theme_.accent_teal : rgba(0x1F2937), theme_.border, 1.0f);
    draw_text(rt, L"\u25B6", fmt_center_.Get(), pan_r, rgba(0xFFFFFF));
    add_hit(collect_hits, pan_r, "tl_pan_r", [this, max_sx]() {
        timeline_scroll_x_ = std::min(max_sx, timeline_scroll_x_ + 520.0f);
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    px_r -= 38.0f;

    D2D1_RECT_F pan_l = D2D1::RectF(px_r - 32, top_bar.top + 8, px_r, top_bar.bottom - 8);
    draw_rounded_box(rt, pan_l, 6.0f, is_hovered("tl_pan_l") ? theme_.accent_teal : rgba(0x1F2937), theme_.border, 1.0f);
    draw_text(rt, L"\u25C0", fmt_center_.Get(), pan_l, rgba(0xFFFFFF));
    add_hit(collect_hits, pan_l, "tl_pan_l", [this]() {
        timeline_scroll_x_ = std::max(0.0f, timeline_scroll_x_ - 520.0f);
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    px_r -= 42.0f;

    // Quick Era Jump Pills
    struct EraJump { int32_t year; const wchar_t* label; float bw; };
    const EraJump eras[] = {
        {-15000000, L"Prehistory", 76.0f},
        {-3500,     L"3500 BC",    64.0f},
        {-1000,     L"1000 BC",    64.0f},
        {1,         L"AD 1",       50.0f},
        {500,       L"AD 500",     58.0f},
        {1000,      L"AD 1000",    64.0f},
        {1500,      L"AD 1500",    64.0f},
        {1776,      L"AD 1776",    64.0f},
        {1900,      L"AD 1900",    64.0f},
        {1960,      L"Modern",     60.0f}
    };
    float ex = ybadge.right + 12.0f;
    for (int i = 0; i < 10; ++i) {
        if (ex + eras[i].bw > px_r) break;
        D2D1_RECT_F er = D2D1::RectF(ex, top_bar.top + 8, ex + eras[i].bw, top_bar.bottom - 8);
        std::string eid = "tl_era_" + std::to_string(i);
        draw_rounded_box(rt, er, 6.0f, is_hovered(eid) ? theme_.accent_teal : rgba(0x1C2432), rgba(0x2D3A4E), 1.0f);
        draw_text(rt, eras[i].label, fmt_center_.Get(), er, is_hovered(eid) ? rgba(0xFFFFFF) : rgba(0xD2DCEB));
        add_hit(collect_hits, er, eid, [this, yr = eras[i].year]() {
            play_ui_click();
            timeline_jump_to_year(yr);
        });
        ex = er.right + 5.0f;
    }

    // ------------------------------------------------------------------------
    // 2. Date Ruler (TP.DB) + 15,840 x 400 Panoramic Illustrated Mural
    // ------------------------------------------------------------------------
    float ruler_h = 26.0f;
    float ruler_y = top_bar.bottom + 8.0f;
    D2D1_RECT_F ruler = D2D1::RectF(x + pad, ruler_y, x + w - pad, ruler_y + ruler_h);
    rt->FillRectangle(ruler, brush(rt, rgba(0x0F1520)));
    rt->DrawRectangle(ruler, brush(rt, rgba(0x2A364B)), 1.0f);

    rt->PushAxisAlignedClip(ruler, D2D1_ANTIALIAS_MODE_ALIASED);
    for (const auto& tp : tl.periods()) {
        float sx = ruler.left + (static_cast<float>(tp.x_px) - timeline_scroll_x_) * mural_scale;
        if (sx < ruler.left - 80.0f || sx > ruler.right + 80.0f) continue;
        rt->DrawLine(D2D1::Point2F(sx, ruler.top + 14), D2D1::Point2F(sx, ruler.bottom), brush(rt, theme_.accent_gold), 1.4f);
        draw_text(rt, utf8_to_wide(tp.label), fmt_ui_small_.Get(),
                  D2D1::RectF(sx + 4, ruler.top + 2, sx + 116, ruler.bottom - 2), theme_.accent_gold);
    }
    rt->PopAxisAlignedClip();

    D2D1_RECT_F mural = D2D1::RectF(x + pad, ruler.bottom, x + w - pad, ruler.bottom + mural_h);
    timeline_mural_rect_ = mural;
    rt->FillRectangle(mural, brush(rt, rgba(0x0B0F17)));

    // Stream & Cache ONLY Visible Panoramic Strips (TC001.RLE..TC099.RLE, 160x400 each!)
    rt->PushAxisAlignedClip(mural, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    int s0 = std::clamp(static_cast<int>(std::floor(timeline_scroll_x_ / TimelineEngine::kStripWidth)), 0, TimelineEngine::kStripCount - 1);
    int s1 = std::clamp(static_cast<int>(std::floor((timeline_scroll_x_ + vis_src_w) / TimelineEngine::kStripWidth)), 0, TimelineEngine::kStripCount - 1);

    for (int s = s0; s <= s1; ++s) {
        std::string skey = "tl_strip:" + std::to_string(s);
        ComPtr<ID2D1Bitmap> sbmp;
        auto git = gpu_bitmaps_.find(skey);
        if (git != gpu_bitmaps_.end()) {
            sbmp = git->second;
        } else {
            ImageBGRA simg;
            {
                std::lock_guard<std::mutex> lock(img_mutex_);
                auto dit = decoded_images_.find(skey);
                if (dit != decoded_images_.end()) simg = dit->second;
            }
            if (!simg.valid() && tl.load_strip(s, simg)) {
                std::lock_guard<std::mutex> lock(img_mutex_);
                decoded_images_[skey] = simg;
            }
            if (simg.valid()) {
                sbmp = create_d2d_bitmap(rt, simg);
                if (sbmp) gpu_bitmaps_[skey] = sbmp;
            }
        }
        if (sbmp) {
            float sx0 = mural.left + (static_cast<float>(s * TimelineEngine::kStripWidth) - timeline_scroll_x_) * mural_scale;
            float sx1 = mural.left + (static_cast<float>((s + 1) * TimelineEngine::kStripWidth) - timeline_scroll_x_) * mural_scale + 0.6f;
            rt->DrawBitmap(sbmp.Get(), D2D1::RectF(sx0, mural.top, sx1, mural.bottom), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }

    // Draw TIMESHED.PLY vector highlights on Selected & Hovered events
    D2D1_RECT_F full_pano_dst = D2D1::RectF(
        mural.left - timeline_scroll_x_ * mural_scale, mural.top,
        mural.left + (static_cast<float>(TimelineEngine::kPanoramaWidth) - timeline_scroll_x_) * mural_scale, mural.bottom);

    if (timeline_selected_hs_ >= 0 && timeline_selected_hs_ < static_cast<int>(tl.hotspots().size())) {
        draw_ply2_overlay(rt, tl.hotspots()[timeline_selected_hs_].geom, full_pano_dst,
                          TimelineEngine::kPanoramaWidth, TimelineEngine::kPanoramaHeight,
                          rgba(0xDFAD52, 0.20f), theme_.accent_gold, 2.4f);
    }
    if (timeline_hover_hs_ >= 0 && timeline_hover_hs_ < static_cast<int>(tl.hotspots().size()) && timeline_hover_hs_ != timeline_selected_hs_) {
        draw_ply2_overlay(rt, tl.hotspots()[timeline_hover_hs_].geom, full_pano_dst,
                          TimelineEngine::kPanoramaWidth, TimelineEngine::kPanoramaHeight,
                          rgba(0x14B8A6, 0.20f), theme_.accent_teal, 2.0f);
    }

    // Hover Tooltip inside Mural
    if (timeline_hover_hs_ >= 0 && timeline_hover_hs_ < static_cast<int>(tl.hotspots().size()) && !timeline_dragging_) {
        const auto& hhs = tl.hotspots()[timeline_hover_hs_];
        std::wstring tip = EncartaDatabase::cp1252_to_wide(hhs.title);
        if (!hhs.tmap_stream.empty()) tip += L"  [\U0001F5FA Map]";
        float tw = std::min(320.0f, std::max(100.0f, static_cast<float>(tip.size()) * 7.2f + 22.0f));
        float tx = std::clamp(mouse_x_ + 14.0f, mural.left + 8.0f, mural.right - tw - 8.0f);
        float ty = std::clamp(mouse_y_ - 32.0f, mural.top + 8.0f, mural.bottom - 34.0f);
        D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 28.0f);
        draw_rounded_box(rt, tr, 6.0f, rgba(0x111722, 0.94f), theme_.accent_gold, 1.0f);
        draw_text(rt, tip, fmt_center_.Get(), tr, rgba(0xFAF7F0));
    }
    rt->PopAxisAlignedClip();
    rt->DrawRectangle(mural, brush(rt, theme_.accent_gold), 1.0f);

    // Panoramic Overview Scrubber Track right below mural
    D2D1_RECT_F scrub = D2D1::RectF(mural.left, mural.bottom + 5.0f, mural.right, mural.bottom + 17.0f);
    timeline_scrubber_rect_ = scrub;
    draw_rounded_box(rt, scrub, 6.0f, rgba(0x151D2B), rgba(0x2B384E), 1.0f);
    float thumb_frac = std::clamp(vis_src_w / static_cast<float>(TimelineEngine::kPanoramaWidth), 0.04f, 1.0f);
    float thumb_w = (scrub.right - scrub.left) * thumb_frac;
    float pos_frac = (max_sx > 1.0f) ? (timeline_scroll_x_ / max_sx) : 0.0f;
    float thumb_x = scrub.left + pos_frac * ((scrub.right - scrub.left) - thumb_w);
    draw_rounded_box(rt, D2D1::RectF(thumb_x, scrub.top + 1.5f, thumb_x + thumb_w, scrub.bottom - 1.5f), 4.5f, theme_.accent_gold);

    // ------------------------------------------------------------------------
    // 3. Bottom Split Panel: Chronology List (Left) + Historical Essay & Map (Right)
    // ------------------------------------------------------------------------
    float split_y = scrub.bottom + 10.0f;
    float split_h = std::max(140.0f, (y + h) - split_y - 12.0f);

    float ev_w = std::min(312.0f, std::max(240.0f, w * 0.27f));
    D2D1_RECT_F ev_card = D2D1::RectF(x + pad, split_y, x + pad + ev_w, split_y + split_h);
    timeline_events_rect_ = ev_card;
    draw_rounded_box(rt, ev_card, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);

    draw_text(rt, L"CHRONOLOGY  (238 EVENTS)", fmt_ui_small_.Get(),
              D2D1::RectF(ev_card.left + 12, ev_card.top + 10, ev_card.right - 12, ev_card.top + 28), theme_.accent_gold);
    rt->DrawLine(D2D1::Point2F(ev_card.left + 8, ev_card.top + 32), D2D1::Point2F(ev_card.right - 8, ev_card.top + 32),
                 brush(rt, theme_.card_border), 1.0f);

    const auto& evs = tl.events();
    float ev_list_top = ev_card.top + 36.0f;
    float ev_list_h = std::max(40.0f, ev_card.bottom - ev_list_top - 6.0f);
    const float ev_row_h = 28.0f;
    float max_ev_sc = std::max(0.0f, evs.size() * ev_row_h - ev_list_h + 8.0f);
    timeline_events_scroll_ = std::clamp(timeline_events_scroll_, 0.0f, max_ev_sc);

    rt->PushAxisAlignedClip(D2D1::RectF(ev_card.left + 4, ev_list_top, ev_card.right - 4, ev_card.bottom - 4), D2D1_ANTIALIAS_MODE_ALIASED);
    size_t e0 = static_cast<size_t>(std::max(0.0f, std::floor(timeline_events_scroll_ / ev_row_h)));
    size_t ecnt = static_cast<size_t>(std::ceil(ev_list_h / ev_row_h)) + 2;
    for (size_t i = e0; i < evs.size() && i < e0 + ecnt; ++i) {
        const auto& ev = evs[i];
        float ry = ev_list_top + i * ev_row_h - timeline_events_scroll_;
        D2D1_RECT_F rr = D2D1::RectF(ev_card.left + 8, ry + 1, ev_card.right - 8, ry + ev_row_h - 1);
        if (ev.is_era_divider) {
            draw_rounded_box(rt, rr, 4.0f, dark_reading_ ? rgba(0x1A2230) : rgba(0xEFE8D8));
            draw_text(rt, utf8_to_wide(ev.title), fmt_ui_small_.Get(),
                      D2D1::RectF(rr.left + 8, rr.top, rr.right - 8, rr.bottom), theme_.accent_gold);
            continue;
        }
        bool sel = (ev.hotspot_idx >= 0 && ev.hotspot_idx == timeline_selected_hs_) ||
                   (timeline_selected_hs_ >= 0 && timeline_selected_hs_ < static_cast<int>(tl.hotspots().size()) &&
                    ev.timeline_ctx_id != 0 && ev.timeline_ctx_id == tl.hotspots()[timeline_selected_hs_].timeline_ctx_id);
        std::string eid = "tl_ev_" + std::to_string(i);
        if (sel) {
            draw_rounded_box(rt, rr, 6.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
        } else if (is_hovered(eid)) {
            draw_rounded_box(rt, rr, 6.0f, dark_reading_ ? rgba(0x232B3A) : rgba(0xEAE4D6));
        }
        bool has_map = (ev.hotspot_idx >= 0 && !tl.hotspots()[ev.hotspot_idx].tmap_stream.empty());
        draw_text(rt, EncartaDatabase::cp1252_to_wide(ev.title), sel ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                  D2D1::RectF(rr.left + 8, rr.top, rr.right - (has_map ? 24 : 6), rr.bottom),
                  sel ? rgba(0xFFFFFF) : theme_.text_primary);
        if (has_map) {
            draw_text(rt, L"\U0001F5FA", fmt_center_.Get(),
                      D2D1::RectF(rr.right - 22, rr.top, rr.right - 2, rr.bottom), theme_.accent_gold);
        }
        if (rr.bottom > ev_list_top && rr.top < ev_card.bottom) {
            D2D1_RECT_F hr = D2D1::RectF(rr.left, std::max(ev_list_top, rr.top), rr.right, std::min(ev_card.bottom, rr.bottom));
            add_hit(collect_hits, hr, eid, [this, hi = ev.hotspot_idx, xpx = ev.x_px]() {
                play_ui_click();
                if (hi >= 0) {
                    timeline_select_hotspot(hi, true);
                } else {
                    float vw = std::max(400.0f, timeline_mural_rect_.right - timeline_mural_rect_.left);
                    timeline_scroll_x_ = std::max(0.0f, xpx - vw * 0.5f);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            });
        }
    }
    rt->PopAxisAlignedClip();

    // Right Column: Historical Essay + Historical Empire Map (TMAP) + TimelineJump Article Pills
    D2D1_RECT_F es_card = D2D1::RectF(ev_card.right + 14.0f, split_y, x + w - pad, split_y + split_h);
    timeline_essay_rect_ = es_card;
    draw_rounded_box(rt, es_card, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);

    // Optional Right-Side Visual Companion (Historical Empire Map TMAPxxx.RLE OR Attached R-ID Photo!)
    bool show_companion = (!timeline_active_tmap_.empty() || (has_timeline_essay_ && !timeline_essay_.media_rids.empty()));
    float comp_w = (show_companion && (es_card.right - es_card.left) >= 560.0f) ? 248.0f : 0.0f;
    float text_right = es_card.right - 16.0f - (comp_w > 0.0f ? comp_w + 14.0f : 0.0f);

    if (comp_w > 0.0f) {
        D2D1_RECT_F comp = D2D1::RectF(es_card.right - comp_w - 14.0f, es_card.top + 14.0f,
                                       es_card.right - 14.0f, es_card.bottom - 14.0f);
        draw_rounded_box(rt, comp, 10.0f, rgba(0x0E131D), theme_.accent_gold, 1.0f);

        if (!timeline_active_tmap_.empty()) {
            draw_text(rt, L"HISTORICAL EMPIRE MAP", fmt_ui_small_.Get(),
                      D2D1::RectF(comp.left + 10, comp.top + 8, comp.right - 10, comp.top + 24), theme_.accent_gold);
            std::string tkey = "tl_tmap:" + timeline_active_tmap_ + ":" + std::to_string(remaster_2x_ ? 2 : 1);
            ComPtr<ID2D1Bitmap> tbmp;
            auto git = gpu_bitmaps_.find(tkey);
            if (git != gpu_bitmaps_.end()) {
                tbmp = git->second;
            } else {
                ImageBGRA timg;
                {
                    std::lock_guard<std::mutex> lock(img_mutex_);
                    auto dit = decoded_images_.find(tkey);
                    if (dit != decoded_images_.end()) timg = dit->second;
                }
                if (!timg.valid() && tl.load_historical_map(timeline_active_tmap_, timg, remaster_2x_)) {
                    std::lock_guard<std::mutex> lock(img_mutex_);
                    decoded_images_[tkey] = timg;
                }
                if (timg.valid()) {
                    tbmp = create_d2d_bitmap(rt, timg);
                    if (tbmp) gpu_bitmaps_[tkey] = tbmp;
                }
            }
            if (tbmp) {
                D2D1_SIZE_F ts = tbmp->GetSize();
                float aw = (comp.right - comp.left) - 16.0f;
                float ah = (comp.bottom - comp.top) - 52.0f;
                float s = std::min(aw / std::max(1.0f, ts.width), ah / std::max(1.0f, ts.height));
                float dw = ts.width * s, dh = ts.height * s;
                D2D1_RECT_F dst = D2D1::RectF(
                    comp.left + ((comp.right - comp.left) - dw) * 0.5f,
                    comp.top + 28.0f + (ah - dh) * 0.5f,
                    comp.left + ((comp.right - comp.left) + dw) * 0.5f,
                    comp.top + 28.0f + (ah + dh) * 0.5f);
                rt->DrawBitmap(tbmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            draw_text(rt, utf8_to_wide(timeline_active_tmap_), fmt_ui_small_.Get(),
                      D2D1::RectF(comp.left + 10, comp.bottom - 22, comp.right - 10, comp.bottom - 4), rgba(0x9BAAC0));
        } else if (has_timeline_essay_ && !timeline_essay_.media_rids.empty()) {
            draw_text(rt, L"ARCHIVE ILLUSTRATION", fmt_ui_small_.Get(),
                      D2D1::RectF(comp.left + 10, comp.top + 8, comp.right - 10, comp.top + 24), theme_.accent_teal);
            const std::string& rid = timeline_essay_.media_rids[0];
            MediaRef mr;
            if (db_.resolve_media_ref(rid, timeline_essay_.title, 'I', mr) && !mr.stream_name.empty()) {
                std::string mkey = "tl_media:" + rid;
                ComPtr<ID2D1Bitmap> mbmp;
                auto git = gpu_bitmaps_.find(mkey);
                if (git != gpu_bitmaps_.end()) {
                    mbmp = git->second;
                } else {
                    ImageBGRA mimg;
                    bool have = false;
                    {
                        std::lock_guard<std::mutex> lock(img_mutex_);
                        auto dit = decoded_images_.find(mkey);
                        if (dit != decoded_images_.end()) { mimg = dit->second; have = true; }
                    }
                    if (have && mimg.valid()) {
                        mbmp = create_d2d_bitmap(rt, mimg);
                        if (mbmp) gpu_bitmaps_[mkey] = mbmp;
                    } else {
                        enqueue_media_decode(mkey, mr, true, 1, false, true);
                    }
                }
                if (mbmp) {
                    D2D1_SIZE_F ms = mbmp->GetSize();
                    float aw = (comp.right - comp.left) - 16.0f;
                    float ah = (comp.bottom - comp.top) - 56.0f;
                    float s = std::min(aw / std::max(1.0f, ms.width), ah / std::max(1.0f, ms.height));
                    float dw = ms.width * s, dh = ms.height * s;
                    D2D1_RECT_F dst = D2D1::RectF(
                        comp.left + ((comp.right - comp.left) - dw) * 0.5f,
                        comp.top + 28.0f + (ah - dh) * 0.5f,
                        comp.left + ((comp.right - comp.left) + dw) * 0.5f,
                        comp.top + 28.0f + (ah + dh) * 0.5f);
                    rt->DrawBitmap(mbmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    draw_text(rt, L"Loading Media...", fmt_center_.Get(), comp, rgba(0x94A3B8));
                }
                draw_text(rt, L"Click to Enlarge in Lightbox", fmt_ui_small_.Get(),
                          D2D1::RectF(comp.left + 10, comp.bottom - 24, comp.right - 10, comp.bottom - 6), theme_.accent_gold);
                add_hit(collect_hits, comp, "tl_comp_open", [this, mr]() {
                    play_ui_click();
                    open_lightbox(mr, 0xFFFFFFFFu);
                });
            }
        }
    }

    // Scrollable Essay Body + TimelineJump Encyclopedia Pills
    rt->PushAxisAlignedClip(D2D1::RectF(es_card.left + 10, es_card.top + 10, text_right + 4, es_card.bottom - 10), D2D1_ANTIALIAS_MODE_ALIASED);
    float ex_t = es_card.left + 16.0f;
    float ew_t = std::max(180.0f, text_right - ex_t);
    float ey = es_card.top + 14.0f - timeline_essay_scroll_;
    if (collect_hits) {
        timeline_essay_layouts_.clear();
        timeline_essay_body_x_ = ex_t;
        timeline_essay_body_top_ = es_card.top + 14.0f;
    }

    if (has_timeline_essay_) {
        draw_text(rt, L"HISTORICAL ESSAY  \u00B7  TIMELINE.M12", fmt_ui_small_.Get(),
                  D2D1::RectF(ex_t, ey, ex_t + ew_t, ey + 18), theme_.accent_teal);
        ey += 20.0f;

        std::wstring etitle = EncartaDatabase::cp1252_to_wide(timeline_essay_.title);
        ComPtr<IDWriteTextLayout> tlay;
        if (SUCCEEDED(dwrite_factory_->CreateTextLayout(etitle.c_str(), static_cast<UINT32>(etitle.size()),
                                                        fmt_h1_.Get(), ew_t, 120.0f, tlay.GetAddressOf()))) {
            DWRITE_TEXT_METRICS tm{};
            tlay->GetMetrics(&tm);
            rt->DrawTextLayout(D2D1::Point2F(ex_t, ey), tlay.Get(), brush(rt, theme_.text_heading));
            ey += tm.height + 12.0f;
        }

        // Render essay paragraphs with clickable inline TimelineJump Encyclopedia links!
        for (const auto& para : timeline_essay_.paragraphs) {
            std::wstring ptext;
            ParaLayout pl_rec;
            for (const auto& r : para.runs) {
                uint32_t st = static_cast<uint32_t>(ptext.size());
                ptext += r.text;
                uint32_t ln = static_cast<uint32_t>(ptext.size()) - st;
                if (r.is_link && ln > 0) {
                    uint32_t tid = db_.resolve_context_id(r.encarta_ctx_id);
                    if (tid != 0xFFFFFFFFu) {
                        pl_rec.links.push_back({st, ln, tid});
                    }
                }
            }
            if (ptext.empty()) continue;
            ComPtr<IDWriteTextLayout> play;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(ptext.c_str(), static_cast<UINT32>(ptext.size()),
                                                            fmt_body_.Get(), ew_t, 4000.0f, play.GetAddressOf()))) {
                play->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.38f, 1.08f);
                ComPtr<ID2D1SolidColorBrush> lbr;
                rt->CreateSolidColorBrush(theme_.text_link, lbr.GetAddressOf());
                for (const auto& ls : pl_rec.links) {
                    DWRITE_TEXT_RANGE tr{ls.start, ls.length};
                    play->SetUnderline(TRUE, tr);
                    play->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, tr);
                    if (lbr) play->SetDrawingEffect(lbr.Get(), tr);
                }
                DWRITE_TEXT_METRICS pm{};
                play->GetMetrics(&pm);
                if (ey + pm.height > es_card.top && ey < es_card.bottom) {
                    rt->DrawTextLayout(D2D1::Point2F(ex_t, ey), play.Get(), brush(rt, theme_.text_primary));
                }
                if (collect_hits && !pl_rec.links.empty()) {
                    pl_rec.layout = play;
                    pl_rec.y_offset = ey + timeline_essay_scroll_ - timeline_essay_body_top_;
                    pl_rec.height = pm.height;
                    timeline_essay_layouts_.push_back(std::move(pl_rec));
                }
                ey += pm.height + 10.0f;
            }
        }

        // Clickable Encyclopedia Article Jump Pills (from TimelineJump('0x...') macros!)
        if (!timeline_essay_.article_links.empty()) {
            ey += 6.0f;
            draw_text(rt, L"RELATED ENCYCLOPEDIA ARTICLES", fmt_ui_small_.Get(),
                      D2D1::RectF(ex_t, ey, ex_t + ew_t, ey + 18), theme_.accent_gold);
            ey += 22.0f;

            float lx_p = ex_t;
            for (size_t li = 0; li < timeline_essay_.article_links.size(); ++li) {
                const auto& al = timeline_essay_.article_links[li];
                uint32_t tid = db_.resolve_context_id(al.encarta_ctx_id);
                if (tid == 0xFFFFFFFFu) tid = db_.find_article_by_title(al.label);
                if (tid == 0xFFFFFFFFu) continue;
                const auto* sum = db_.get_summary(tid);
                std::wstring plbl = L"\u2192 " + (sum ? EncartaDatabase::cp1252_to_wide(sum->title) : utf8_to_wide(al.label));
                float pw = std::min(ew_t, std::max(94.0f, static_cast<float>(plbl.size()) * 7.6f + 22.0f));
                if (lx_p + pw > ex_t + ew_t) { lx_p = ex_t; ey += 34.0f; }
                D2D1_RECT_F pr = D2D1::RectF(lx_p, ey, lx_p + pw, ey + 28.0f);
                std::string lid = "tl_jmp_" + std::to_string(li);
                draw_rounded_box(rt, pr, 14.0f, is_hovered(lid) ? theme_.accent_teal_hover : theme_.accent_teal);
                draw_text(rt, plbl, fmt_center_.Get(), pr, rgba(0xFFFFFF));
                if (pr.bottom > es_card.top && pr.top < es_card.bottom) {
                    D2D1_RECT_F hr = D2D1::RectF(pr.left, std::max(es_card.top, pr.top), pr.right, std::min(es_card.bottom, pr.bottom));
                    add_hit(collect_hits, hr, lid, [this, tid]() {
                        play_ui_click();
                        navigate_to_article(tid, true);
                    });
                }
                lx_p = pr.right + 8.0f;
            }
            ey += 38.0f;
        }
    } else {
        draw_text(rt, L"Click any illustrated event on the 15,840-pixel Timeline panorama or chronology list to read its historical essay.",
                  fmt_body_.Get(), D2D1::RectF(ex_t, ey + 18, ex_t + ew_t, ey + 90), theme_.text_secondary);
    }

    float max_es_sc = std::max(0.0f, (ey + timeline_essay_scroll_) - es_card.bottom + 24.0f);
    timeline_essay_scroll_ = std::clamp(timeline_essay_scroll_, 0.0f, max_es_sc);
    rt->PopAxisAlignedClip();
}

void EncartaApp::render_mindmaze_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    // Rich dark obsidian medieval theater surface for castle immersion
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, rgba(0x0E131C)));
    const auto& mm = db_.mindmaze();
    if (!mm.is_open()) {
        draw_text(rt, L"MindMaze archives (MM95.EXE / MINDMAZE.DB / MM95BAG.M12) were not found on this disc.",
                  fmt_h2_.Get(), D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), rgba(0xB8C4D4));
        return;
    }

    int scale = remaster_2x_ ? 2 : 1;
    auto get_mm_bmp = [&](const std::string& key, std::function<bool(ImageBGRA&)> loader) -> ComPtr<ID2D1Bitmap> {
        auto git = gpu_bitmaps_.find(key);
        if (git != gpu_bitmaps_.end()) return git->second;
        ImageBGRA img;
        {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto dit = decoded_images_.find(key);
            if (dit != decoded_images_.end()) img = dit->second;
        }
        if (!img.valid() && loader(img) && img.valid()) {
            std::lock_guard<std::mutex> lock(img_mutex_);
            decoded_images_[key] = img;
        }
        if (img.valid()) {
            ComPtr<ID2D1Bitmap> bmp = create_d2d_bitmap(rt, img);
            if (bmp) gpu_bitmaps_[key] = bmp;
            return bmp;
        }
        return nullptr;
    };

    float pad = 18.0f;
    mm_stage_dst_ = {};

    // ========================================================================
    // PHASE 1: TITLE / QUEST SETUP SCREEN (MM95.EXE #163 Dragon & Jester Banner)
    // ========================================================================
    if (mm_phase_ == MindMazePhase::Title) {
        float setup_w = std::min(358.0f, std::max(300.0f, w * 0.32f));
        float stage_w = std::max(320.0f, w - setup_w - pad * 3.0f);
        D2D1_RECT_F stage = D2D1::RectF(x + pad, y + pad, x + pad + stage_w, y + h - pad);
        D2D1_RECT_F panel = D2D1::RectF(stage.right + pad, y + pad, x + w - pad, y + h - pad);

        // Left: Iconic 636x437 Celtic Dragon & Jester Title Art!
        draw_rounded_box(rt, stage, 14.0f, rgba(0x141B27), theme_.accent_gold, 1.4f);
        ComPtr<ID2D1Bitmap> banner = get_mm_bmp("mm_banner:" + std::to_string(scale), [&](ImageBGRA& out) {
            return mm.load_title_banner(out, remaster_2x_);
        });
        if (banner) {
            D2D1_SIZE_F bs = banner->GetSize();
            float aw = (stage.right - stage.left) - 28.0f;
            float ah = (stage.bottom - stage.top) - 96.0f;
            float s = std::min(aw / std::max(1.0f, bs.width), ah / std::max(1.0f, bs.height));
            float dw = bs.width * s, dh = bs.height * s;
            float ox = stage.left + ((stage.right - stage.left) - dw) * 0.5f;
            float oy = stage.top + 18.0f + (ah - dh) * 0.5f;
            D2D1_RECT_F dst = D2D1::RectF(ox, oy, ox + dw, oy + dh);
            rt->DrawBitmap(banner.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(dst, brush(rt, rgba(0xDFAD52, 0.7f)), 1.5f);
        }
        draw_text(rt, L"Who dares to enter Castle MindMaze? Answer Encarta trivia riddles to break Zorlock's time-space curse!",
                  fmt_body_.Get(), D2D1::RectF(stage.left + 22, stage.bottom - 66, stage.right - 22, stage.bottom - 14), rgba(0xD8E2EE));

        // Right: Quest Configuration Card
        draw_rounded_box(rt, panel, 14.0f, rgba(0x161E2B), rgba(0x2D3B50), 1.0f);
        float px = panel.left + 18.0f;
        float py = panel.top + 16.0f;
        float pw = (panel.right - panel.left) - 36.0f;

        draw_text(rt, L"CASTLE MINDMAZE  \u00B7  1995 EDITION", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_gold);
        py += 22.0f;
        draw_text(rt, L"Begin Your Quest", fmt_h1_.Get(), D2D1::RectF(px, py, px + pw, py + 32), rgba(0xFAF7F0));
        py += 34.0f;
        wchar_t qcnt[96];
        std::swprintf(qcnt, 96, L"%zu Encarta Trivia Questions  \u00B7  14 Castle Characters", mm.question_count());
        draw_text(rt, qcnt, fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), rgba(0x94A3B8));
        py += 26.0f;

        // Difficulty Selector (Levels 1..4 from MINDMAZE.IDX!)
        draw_text(rt, L"DIFFICULTY LEVEL", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_teal);
        py += 22.0f;
        const wchar_t* dlbls[] = { L"1 \u00B7 Apprentice", L"2 \u00B7 Explorer", L"3 \u00B7 Scholar", L"4 \u00B7 Master" };
        float dw_btn = (pw - 8.0f) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            int col = i % 2, row = i / 2;
            D2D1_RECT_F dr = D2D1::RectF(px + col * (dw_btn + 8.0f), py + row * 34.0f,
                                         px + col * (dw_btn + 8.0f) + dw_btn, py + row * 34.0f + 28.0f);
            bool on = (mm_difficulty_ == i);
            std::string did = "mm_diff_" + std::to_string(i);
            draw_rounded_box(rt, dr, 6.0f, on ? theme_.accent_teal : (is_hovered(did) ? rgba(0x243043) : rgba(0x1D2636)),
                             on ? theme_.accent_teal : rgba(0x314056), 1.0f);
            draw_text(rt, dlbls[i], fmt_center_.Get(), dr, on ? rgba(0xFFFFFF) : rgba(0xD5DFEC));
            add_hit(collect_hits, dr, did, [this, i]() {
                play_ui_click();
                mm_difficulty_ = i;
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }
        py += 76.0f;

        // Area of Interest Selector (All Areas + 9 Encarta Categories!)
        draw_text(rt, L"AREA OF INTEREST", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_teal);
        py += 22.0f;
        const wchar_t* clbls[10] = {
            L"All Areas (Mixed)", L"Physical Science", L"Life Science", L"Geography",
            L"History", L"Social Science", L"Religion & Phil.", L"Art & Literature",
            L"Performing Arts", L"Sports & Hobbies"
        };
        for (int i = 0; i < 10; ++i) {
            int cat_val = i - 1; // -1 = All Areas, 0..8 = Encarta category
            int col = i % 2, row = i / 2;
            D2D1_RECT_F cr = D2D1::RectF(px + col * (dw_btn + 8.0f), py + row * 30.0f,
                                         px + col * (dw_btn + 8.0f) + dw_btn, py + row * 30.0f + 25.0f);
            bool on = (mm_cat_filter_ == cat_val);
            std::string cid = "mm_cat_" + std::to_string(i);
            draw_rounded_box(rt, cr, 6.0f, on ? theme_.accent_gold : (is_hovered(cid) ? rgba(0x243043) : rgba(0x1D2636)),
                             on ? theme_.accent_gold : rgba(0x2C384D), 1.0f);
            draw_text(rt, clbls[i], fmt_center_.Get(), cr, on ? rgba(0x11151C) : rgba(0xCFD9E6));
            add_hit(collect_hits, cr, cid, [this, cat_val]() {
                play_ui_click();
                mm_cat_filter_ = cat_val;
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }
        py += 160.0f;

        // Audio toggles (Castle MIDI & Sound Effects)
        D2D1_RECT_F mbtn = D2D1::RectF(px, py, px + dw_btn, py + 28.0f);
        draw_rounded_box(rt, mbtn, 6.0f, mm_music_enabled_ ? rgba(0x1E3A3A) : rgba(0x1D2636),
                         mm_music_enabled_ ? theme_.accent_teal : rgba(0x314056), 1.0f);
        draw_text(rt, mm_music_enabled_ ? L"\u266B Castle MIDI: ON" : L"\u266B Castle MIDI: OFF", fmt_center_.Get(), mbtn, rgba(0xE2F4F2));
        add_hit(collect_hits, mbtn, "mm_tog_midi", [this]() {
            mm_music_enabled_ = !mm_music_enabled_;
            if (!mm_music_enabled_) audio_.stop();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        D2D1_RECT_F sbtn = D2D1::RectF(px + dw_btn + 8.0f, py, px + pw, py + 28.0f);
        draw_rounded_box(rt, sbtn, 6.0f, mm_sfx_enabled_ ? rgba(0x1E3A3A) : rgba(0x1D2636),
                         mm_sfx_enabled_ ? theme_.accent_teal : rgba(0x314056), 1.0f);
        draw_text(rt, mm_sfx_enabled_ ? L"\U0001F50A SFX: ON" : L"\U0001F50A SFX: OFF", fmt_center_.Get(), sbtn, rgba(0xE2F4F2));
        add_hit(collect_hits, sbtn, "mm_tog_sfx", [this]() {
            mm_sfx_enabled_ = !mm_sfx_enabled_;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        // Bottom Launch Buttons
        float by = panel.bottom - 18.0f;
        D2D1_RECT_F pro_btn = D2D1::RectF(px, by - 34.0f, px + pw, by);
        draw_rounded_box(rt, pro_btn, 8.0f, is_hovered("mm_prologue") ? rgba(0x283548) : rgba(0x1D2636), rgba(0x3E506B), 1.0f);
        draw_text(rt, L"Read 1995 Prologue Story", fmt_center_.Get(), pro_btn, rgba(0xDCE4EF));
        add_hit(collect_hits, pro_btn, "mm_prologue", [this]() {
            play_ui_click();
            mm_prologue_page_ = 0;
            mm_phase_ = MindMazePhase::Prologue;
            mm_play_music("INTRO.MID");
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        by -= 42.0f;

        if (mm_has_active_quest_) {
            D2D1_RECT_F res_btn = D2D1::RectF(px, by - 36.0f, px + pw, by);
            draw_rounded_box(rt, res_btn, 8.0f, is_hovered("mm_resume") ? theme_.accent_teal_hover : theme_.accent_teal);
            draw_text(rt, L"Resume Active Quest  \u2192", fmt_center_.Get(), res_btn, rgba(0xFFFFFF));
            add_hit(collect_hits, res_btn, "mm_resume", [this]() {
                play_ui_click();
                mm_phase_ = mm_active_q_ ? MindMazePhase::Question : MindMazePhase::Exploring;
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
            by -= 44.0f;
        }

        D2D1_RECT_F go_btn = D2D1::RectF(px, by - 42.0f, px + pw, by);
        draw_rounded_box(rt, go_btn, 8.0f, is_hovered("mm_enter_go") ? rgba(0xECC06A) : theme_.accent_gold);
        draw_text(rt, L"\u2694  Enter Castle MindMaze", fmt_center_.Get(), go_btn, rgba(0x11151C));
        add_hit(collect_hits, go_btn, "mm_enter_go", [this]() {
            mm_play_sfx("DOOROPEN.WAV");
            mm_start_new_game(true);
        });
        return;
    }

    // ========================================================================
    // PHASE 2: AUTHENTIC 1995 PROLOGUE SCROLLS (OPEN1.DI$, OPEN2.DI$)
    // ========================================================================
    if (mm_phase_ == MindMazePhase::Prologue) {
        float cw = std::min(780.0f, w - pad * 2.0f);
        float ch = std::min(680.0f, h - pad * 2.0f);
        D2D1_RECT_F card = D2D1::RectF(x + (w - cw) * 0.5f, y + (h - ch) * 0.5f,
                                       x + (w + cw) * 0.5f, y + (h + ch) * 0.5f);
        draw_rounded_box(rt, card, 14.0f, rgba(0x161D29), theme_.accent_gold, 1.4f);

        wchar_t phdr[64];
        std::swprintf(phdr, 64, L"MINDMAZE PROLOGUE  \u00B7  PAGE %d OF 2", mm_prologue_page_ + 1);
        draw_text(rt, phdr, fmt_ui_small_.Get(), D2D1::RectF(card.left + 22, card.top + 16, card.right - 22, card.top + 36), theme_.accent_gold);

        std::string sname = (mm_prologue_page_ == 0) ? "OPEN1.DI$" : "OPEN2.DI$";
        ComPtr<ID2D1Bitmap> pbmp = get_mm_bmp("mm_bag:" + sname + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return mm.load_bag_image(sname, out, false, remaster_2x_);
        });
        if (pbmp) {
            D2D1_SIZE_F ps = pbmp->GetSize();
            float aw = cw - 48.0f, ah = ch - 118.0f;
            float s = std::min(aw / std::max(1.0f, ps.width), ah / std::max(1.0f, ps.height));
            float dw = ps.width * s, dh = ps.height * s;
            D2D1_RECT_F dst = D2D1::RectF(card.left + (cw - dw) * 0.5f, card.top + 44.0f + (ah - dh) * 0.5f,
                                          card.left + (cw + dw) * 0.5f, card.top + 44.0f + (ah + dh) * 0.5f);
            rt->DrawBitmap(pbmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(dst, brush(rt, rgba(0xDFAD52, 0.5f)), 1.2f);
        }

        float by = card.bottom - 52.0f;
        D2D1_RECT_F back_b = D2D1::RectF(card.left + 22, by, card.left + 150, by + 34);
        draw_rounded_box(rt, back_b, 7.0f, rgba(0x212B3B), rgba(0x3B4B64), 1.0f);
        draw_text(rt, mm_prologue_page_ == 0 ? L"\u2190 Back to Title" : L"\u2190 Page 1", fmt_center_.Get(), back_b, rgba(0xDCE4EF));
        add_hit(collect_hits, back_b, "mm_pro_back", [this]() {
            play_ui_click();
            if (mm_prologue_page_ > 0) --mm_prologue_page_;
            else mm_phase_ = MindMazePhase::Title;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        D2D1_RECT_F next_b = D2D1::RectF(card.right - 210, by, card.right - 22, by + 34);
        draw_rounded_box(rt, next_b, 7.0f, is_hovered("mm_pro_next") ? rgba(0xECC06A) : theme_.accent_gold);
        draw_text(rt, mm_prologue_page_ == 0 ? L"Next Page  \u2192" : L"Enter Castle Atrium  \u2192",
                  fmt_center_.Get(), next_b, rgba(0x11151C));
        add_hit(collect_hits, next_b, "mm_pro_next", [this]() {
            play_ui_click();
            if (mm_prologue_page_ == 0) mm_prologue_page_ = 1;
            else mm_start_new_game(true);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        return;
    }

    // ========================================================================
    // PHASE 3: CASTLE ENTRANCE ATRIUM (ATRIUM.DI$ + Rank/Award Status)
    // ========================================================================
    if (mm_phase_ == MindMazePhase::Atrium) {
        float cw = std::min(1060.0f, w - pad * 2.0f);
        float ch = std::min(680.0f, h - pad * 2.0f);
        D2D1_RECT_F card = D2D1::RectF(x + (w - cw) * 0.5f, y + (h - ch) * 0.5f,
                                       x + (w + cw) * 0.5f, y + (h + ch) * 0.5f);
        draw_rounded_box(rt, card, 14.0f, rgba(0x151C28), theme_.accent_gold, 1.4f);

        MindMazeAward aw = MindMazeEngine::award_for_score(mm_score_);
        draw_text(rt, L"CASTLE MINDMAZE ATRIUM  \u00B7  CLICK THE STAIRS OR BEGIN EXPEDITION", fmt_ui_small_.Get(),
                  D2D1::RectF(card.left + 22, card.top + 14, card.right - 160, card.top + 34), theme_.accent_gold);

        D2D1_RECT_F tbtn = D2D1::RectF(card.right - 140, card.top + 10, card.right - 18, card.top + 36);
        draw_rounded_box(rt, tbtn, 6.0f, is_hovered("mm_atr_title") ? rgba(0x273449) : rgba(0x1C2534), rgba(0x364760), 1.0f);
        draw_text(rt, L"Quest Setup", fmt_center_.Get(), tbtn, rgba(0xD2DCEB));
        add_hit(collect_hits, tbtn, "mm_atr_title", [this]() {
            play_ui_click();
            mm_phase_ = MindMazePhase::Title;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        ComPtr<ID2D1Bitmap> abmp = get_mm_bmp("mm_bag:ATRIUM.DI$:" + std::to_string(scale), [&](ImageBGRA& out) {
            return mm.load_bag_image("ATRIUM.DI$", out, false, remaster_2x_);
        });
        if (abmp) {
            D2D1_SIZE_F as = abmp->GetSize();
            float mw = cw - 40.0f, mh = ch - 184.0f;
            float s = std::min(mw / std::max(1.0f, as.width), mh / std::max(1.0f, as.height));
            float dw = as.width * s, dh = as.height * s;
            D2D1_RECT_F dst = D2D1::RectF(card.left + (cw - dw) * 0.5f, card.top + 44.0f + (mh - dh) * 0.5f,
                                          card.left + (cw + dw) * 0.5f, card.top + 44.0f + (mh + dh) * 0.5f);
            rt->DrawBitmap(abmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(dst, brush(rt, rgba(0xDFAD52, 0.55f)), 1.2f);

            // Clickable glowing stairs portal right over the Atrium stone staircase!
            D2D1_RECT_F stairs = D2D1::RectF(
                dst.left + dw * 0.38f, dst.top + dh * 0.04f,
                dst.left + dw * 0.54f, dst.top + dh * 0.65f);
            if (is_hovered("mm_atr_stairs")) {
                draw_rounded_box(rt, stairs, 8.0f, rgba(0xDFAD52, 0.22f), theme_.accent_gold, 2.0f);
            }
            add_hit(collect_hits, stairs, "mm_atr_stairs", [this]() {
                mm_play_sfx("DOOROPEN.WAV");
                mm_enter_floor(mm_floor_level_);
            });
        }

        // Bottom Atrium Progress & Action Footer
        float fy = card.bottom - 122.0f;
        D2D1_RECT_F fbox = D2D1::RectF(card.left + 20, fy, card.right - 20, card.bottom - 18);
        draw_rounded_box(rt, fbox, 10.0f, rgba(0x101621), rgba(0x2A384D), 1.0f);

        wchar_t sline[160];
        std::swprintf(sline, 160, L"Rank: %s   \u00B7   Score: %d / 20,000   \u00B7   Floor %d of 3   \u00B7   Area: %s",
                      utf8_to_wide(aw.rank_title).c_str(), mm_score_, mm_floor_level_,
                      utf8_to_wide(MindMazeEngine::category_name(mm_cat_filter_)).c_str());
        draw_text(rt, sline, fmt_ui_bold_.Get(), D2D1::RectF(fbox.left + 18, fbox.top + 14, fbox.right - 240, fbox.top + 36), rgba(0xFAF7F0));

        // Progress bar toward Master Scholar (20,000 pts)
        float bar_w = std::max(180.0f, (fbox.right - fbox.left) - 270.0f);
        D2D1_RECT_F track = D2D1::RectF(fbox.left + 18, fbox.top + 44, fbox.left + 18 + bar_w, fbox.top + 56);
        draw_rounded_box(rt, track, 6.0f, rgba(0x1E2736));
        float pct = std::clamp(static_cast<float>(mm_score_) / 20000.0f, 0.0f, 1.0f);
        if (pct > 0.005f) {
            draw_rounded_box(rt, D2D1::RectF(track.left, track.top, track.left + bar_w * pct, track.bottom), 6.0f, theme_.accent_gold);
        }
        draw_text(rt, L"Click on the winding stone stairs to climb into Castle MindMaze and continue your quest.",
                  fmt_caption_.Get(), D2D1::RectF(fbox.left + 18, fbox.top + 66, fbox.right - 240, fbox.bottom - 10), rgba(0xA4B3C7));

        D2D1_RECT_F climb = D2D1::RectF(fbox.right - 224, fbox.top + 26, fbox.right - 16, fbox.bottom - 26);
        draw_rounded_box(rt, climb, 8.0f, is_hovered("mm_atr_go") ? rgba(0xECC06A) : theme_.accent_gold);
        wchar_t clbl[64];
        std::swprintf(clbl, 64, L"Ascend to Floor %d  \u2192", mm_floor_level_);
        draw_text(rt, clbl, fmt_center_.Get(), climb, rgba(0x11151C));
        add_hit(collect_hits, climb, "mm_atr_go", [this]() {
            mm_play_sfx("DOOROPEN.WAV");
            mm_enter_floor(mm_floor_level_);
        });
        return;
    }

    // ========================================================================
    // PHASE 6: VICTORY / THRONE ROOM CELEBRATION (END1.DI$..END6.DI$)
    // ========================================================================
    if (mm_phase_ == MindMazePhase::Victory) {
        float cw = std::min(960.0f, w - pad * 2.0f);
        float ch = std::min(680.0f, h - pad * 2.0f);
        D2D1_RECT_F card = D2D1::RectF(x + (w - cw) * 0.5f, y + (h - ch) * 0.5f,
                                       x + (w + cw) * 0.5f, y + (h + ch) * 0.5f);
        draw_rounded_box(rt, card, 14.0f, rgba(0x151C28), theme_.accent_gold, 1.8f);

        MindMazeAward aw = MindMazeEngine::award_for_score(mm_score_);
        wchar_t vhdr[96];
        std::swprintf(vhdr, 96, L"\u2605  ZORLOCK'S CURSE IS BROKEN!  \u00B7  EPILOGUE PAGE %d OF 6", mm_victory_page_ + 1);
        draw_text(rt, vhdr, fmt_ui_small_.Get(), D2D1::RectF(card.left + 24, card.top + 16, card.right - 24, card.top + 36), theme_.accent_gold);

        float left_col_w = cw * 0.55f;
        std::string ename = "END" + std::to_string(mm_victory_page_ + 1) + ".DI$";
        ComPtr<ID2D1Bitmap> ebmp = get_mm_bmp("mm_bag:" + ename + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return mm.load_bag_image(ename, out, false, remaster_2x_);
        });
        D2D1_RECT_F img_box = D2D1::RectF(card.left + 22, card.top + 44, card.left + 22 + left_col_w, card.bottom - 70);
        draw_rounded_box(rt, img_box, 10.0f, rgba(0x0D121B), rgba(0x314056), 1.0f);
        if (ebmp) {
            D2D1_SIZE_F es = ebmp->GetSize();
            float aw_i = (img_box.right - img_box.left) - 16.0f, ah_i = (img_box.bottom - img_box.top) - 16.0f;
            float s = std::min(aw_i / std::max(1.0f, es.width), ah_i / std::max(1.0f, es.height));
            float dw = es.width * s, dh = es.height * s;
            D2D1_RECT_F dst = D2D1::RectF(img_box.left + ((img_box.right - img_box.left) - dw) * 0.5f,
                                          img_box.top + ((img_box.bottom - img_box.top) - dh) * 0.5f,
                                          img_box.left + ((img_box.right - img_box.left) + dw) * 0.5f,
                                          img_box.top + ((img_box.bottom - img_box.top) + dh) * 0.5f);
            rt->DrawBitmap(ebmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }

        // Right Victory Summary & Award Emblem
        float rx = img_box.right + 20.0f;
        float rw = card.right - 22.0f - rx;
        float ry = card.top + 48.0f;
        draw_text(rt, L"Victory in Castle MindMaze", fmt_h1_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 34), rgba(0xFAF7F0));
        ry += 40.0f;
        std::wstring vmsg = EncartaDatabase::cp1252_to_wide(mm.victory_message());
        if (vmsg.empty()) vmsg = L"Congratulations, traveler! The curse has been broken!";
        draw_text(rt, vmsg, fmt_body_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 180.0f), rgba(0xD2DCEB));
        ry += 188.0f;

        D2D1_RECT_F aw_card = D2D1::RectF(rx, ry, rx + rw, ry + 132.0f);
        draw_rounded_box(rt, aw_card, 10.0f, rgba(0x101722), theme_.accent_gold, 1.2f);
        draw_text(rt, L"FINAL ROYAL AWARD", fmt_ui_small_.Get(), D2D1::RectF(aw_card.left + 14, aw_card.top + 10, aw_card.right - 14, aw_card.top + 28), theme_.accent_gold);
        draw_text(rt, utf8_to_wide(aw.rank_title), fmt_h2_.Get(), D2D1::RectF(aw_card.left + 14, aw_card.top + 32, aw_card.right - 84, aw_card.top + 62), rgba(0xFFFFFF));
        int acc = (mm_answered_total_ > 0) ? (mm_answered_correct_ * 100 / mm_answered_total_) : 100;
        wchar_t fstats[128];
        std::swprintf(fstats, 128, L"Score: %d pts\nAnswered: %d / %d (%d%%)", mm_score_, mm_answered_correct_, mm_answered_total_, acc);
        draw_text(rt, fstats, fmt_caption_.Get(), D2D1::RectF(aw_card.left + 14, aw_card.top + 66, aw_card.right - 84, aw_card.bottom - 10), rgba(0xB8C4D4));

        if (!aw.sprite_stream.empty()) {
            ComPtr<ID2D1Bitmap> abmp = get_mm_bmp("mm_aw:" + aw.sprite_stream, [&](ImageBGRA& out) {
                return mm.load_bag_image(aw.sprite_stream, out, true, false);
            });
            if (abmp) {
                D2D1_RECT_F med = D2D1::RectF(aw_card.right - 92.0f, aw_card.top + 20.0f,
                                              aw_card.right - 14.0f, aw_card.bottom - 20.0f);
                draw_rounded_box(rt, med, 10.0f, rgba(0x182232), rgba(0xDFAD52, 0.50f), 1.0f);
                D2D1_SIZE_F as = abmp->GetSize();
                float s = std::min(62.0f / std::max(1.0f, as.width), 76.0f / std::max(1.0f, as.height));
                float dw = as.width * s, dh = as.height * s;
                rt->DrawBitmap(abmp.Get(), D2D1::RectF(
                                   med.left + ((med.right - med.left) - dw) * 0.5f,
                                   med.top + ((med.bottom - med.top) - dh) * 0.5f,
                                   med.left + ((med.right - med.left) + dw) * 0.5f,
                                   med.top + ((med.bottom - med.top) + dh) * 0.5f),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }

        // Epilogue Page Nav + Play Again
        float by = card.bottom - 52.0f;
        D2D1_RECT_F prev_b = D2D1::RectF(card.left + 22, by, card.left + 142, by + 34);
        draw_rounded_box(rt, prev_b, 7.0f, rgba(0x212B3B), rgba(0x3B4B64), 1.0f);
        draw_text(rt, L"\u2190 Prev Page", fmt_center_.Get(), prev_b, mm_victory_page_ > 0 ? rgba(0xFFFFFF) : rgba(0x5B6980));
        if (mm_victory_page_ > 0) {
            add_hit(collect_hits, prev_b, "mm_vic_prev", [this]() { play_ui_click(); --mm_victory_page_; InvalidateRect(hwnd_, nullptr, FALSE); });
        }

        D2D1_RECT_F next_b = D2D1::RectF(card.left + 152, by, card.left + 272, by + 34);
        draw_rounded_box(rt, next_b, 7.0f, rgba(0x212B3B), rgba(0x3B4B64), 1.0f);
        draw_text(rt, L"Next Page \u2192", fmt_center_.Get(), next_b, mm_victory_page_ < 5 ? rgba(0xFFFFFF) : rgba(0x5B6980));
        if (mm_victory_page_ < 5) {
            add_hit(collect_hits, next_b, "mm_vic_next", [this]() { play_ui_click(); ++mm_victory_page_; InvalidateRect(hwnd_, nullptr, FALSE); });
        }

        D2D1_RECT_F new_b = D2D1::RectF(card.right - 220, by, card.right - 22, by + 34);
        draw_rounded_box(rt, new_b, 7.0f, is_hovered("mm_vic_new") ? rgba(0xECC06A) : theme_.accent_gold);
        draw_text(rt, L"\u2694  Start New Quest", fmt_center_.Get(), new_b, rgba(0x11151C));
        add_hit(collect_hits, new_b, "mm_vic_new", [this]() {
            play_ui_click();
            mm_phase_ = MindMazePhase::Title;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        return;
    }

    // ========================================================================
    // PHASE 4 & 5: EXPLORING CASTLE CHAMBER (+ OPTIONAL TRIVIA QUESTION MODAL)
    // ========================================================================
    if (mm_room_bmp_key_.empty()) mm_rebuild_current_room();
    const auto& cur_room = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];
    MindMazeAward cur_aw = MindMazeEngine::award_for_score(mm_score_);

    // 1. Top Castle Status Strip
    float bar_h = 46.0f;
    D2D1_RECT_F top_bar = D2D1::RectF(x + pad, y + 12.0f, x + w - pad, y + 12.0f + bar_h);
    draw_rounded_box(rt, top_bar, 10.0f, rgba(0x151D2B), theme_.accent_gold, 1.1f);

    wchar_t fl_lbl[48];
    std::swprintf(fl_lbl, 48, L"FLOOR %d OF 3", mm_floor_level_);
    D2D1_RECT_F fl_pill = D2D1::RectF(top_bar.left + 10, top_bar.top + 8, top_bar.left + 114, top_bar.bottom - 8);
    draw_rounded_box(rt, fl_pill, 6.0f, theme_.accent_gold);
    draw_text(rt, fl_lbl, fmt_center_.Get(), fl_pill, rgba(0x11151C));

    wchar_t sc_lbl[128];
    std::swprintf(sc_lbl, 128, L"Score: %d / 20,000   \u00B7   %s", mm_score_, utf8_to_wide(cur_aw.rank_title).c_str());
    draw_text(rt, sc_lbl, fmt_ui_bold_.Get(), D2D1::RectF(fl_pill.right + 14, top_bar.top + 6, top_bar.left + 440, top_bar.bottom - 6), rgba(0xFAF7F0));

    // Matches Flame Pips Indicator (10 matches!)
    float mx_p = std::max(top_bar.left + 446.0f, (top_bar.left + top_bar.right) * 0.5f - 60.0f);
    if (mx_p + 230.0f < top_bar.right - 220.0f) {
        wchar_t mlbl[48];
        std::swprintf(mlbl, 48, L"\U0001F525 %d Matches", mm_matches_);
        draw_text(rt, mlbl, fmt_ui_bold_.Get(), D2D1::RectF(mx_p, top_bar.top + 6, mx_p + 106, top_bar.bottom - 6),
                  mm_matches_ <= 2 ? rgba(0xF87171) : theme_.accent_gold);
        for (int i = 0; i < 10; ++i) {
            D2D1_ELLIPSE pip = D2D1::Ellipse(D2D1::Point2F(mx_p + 114.0f + i * 11.0f, (top_bar.top + top_bar.bottom) * 0.5f), 3.6f, 3.6f);
            rt->FillEllipse(pip, brush(rt, (i < mm_matches_) ? theme_.accent_gold : rgba(0x2D384C)));
        }
    }

    // Right Bar Quick Buttons (MIDI toggle, Atrium, Setup)
    float rbx = top_bar.right - 10.0f;
    auto top_btn = [&](const std::string& id, const wchar_t* lbl, float bw, bool active, std::function<void()> cb) {
        D2D1_RECT_F r = D2D1::RectF(rbx - bw, top_bar.top + 9, rbx, top_bar.bottom - 9);
        draw_rounded_box(rt, r, 6.0f, active ? theme_.sidebar_active : (is_hovered(id) ? rgba(0x263247) : rgba(0x1C2534)),
                         active ? theme_.accent_teal : rgba(0x32425A), 1.0f);
        draw_text(rt, lbl, fmt_center_.Get(), r, rgba(0xE2EBF6));
        add_hit(collect_hits, r, id, std::move(cb));
        rbx -= (bw + 6.0f);
    };
    top_btn("mm_bar_setup", L"Setup", 58.0f, false, [this]() { play_ui_click(); mm_phase_ = MindMazePhase::Title; InvalidateRect(hwnd_, nullptr, FALSE); });
    top_btn("mm_bar_atr",   L"Atrium", 64.0f, false, [this]() { play_ui_click(); mm_phase_ = MindMazePhase::Atrium; mm_play_music("ATRIUM.MID"); InvalidateRect(hwnd_, nullptr, FALSE); });
    top_btn("mm_bar_midi",  mm_music_enabled_ ? L"\u266B Music" : L"\u266B Muted", 76.0f, mm_music_enabled_, [this]() {
        mm_music_enabled_ = !mm_music_enabled_;
        if (!mm_music_enabled_) audio_.stop();
        else mm_play_music(mm_floor_level_ == 1 ? "BGLOOP1.MID" : (mm_floor_level_ == 2 ? "BGLOOP2.MID" : "BGLOOP3.MID"));
        InvalidateRect(hwnd_, nullptr, FALSE);
    });

    // 2. Main Split: Center 1:1 Castle Chamber Stage + Right Castle HUD Column
    float body_y = top_bar.bottom + 12.0f;
    float body_h = std::max(240.0f, (y + h) - body_y - 14.0f);
    float hud_w = 276.0f;
    float stage_w = std::max(360.0f, (w - pad * 2.0f) - hud_w - 14.0f);

    D2D1_RECT_F stage_card = D2D1::RectF(x + pad, body_y, x + pad + stage_w, body_y + body_h);
    D2D1_RECT_F hud_card   = D2D1::RectF(stage_card.right + 14.0f, body_y, x + w - pad, body_y + body_h);
    draw_rounded_box(rt, stage_card, 12.0f, rgba(0x131924), rgba(0x2B384E), 1.0f);
    draw_rounded_box(rt, hud_card,   12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);

    // Reserve bottom drawer for Character Speech Bubble or Award Banner / Exploration Hint
    float drawer_h = 132.0f;
    float room_area_h = std::max(180.0f, body_h - drawer_h - 18.0f);
    ComPtr<ID2D1Bitmap> room_bmp = get_mm_bmp(mm_room_bmp_key_, [&](ImageBGRA& out) {
        return mm.compose_room_image(cur_room, out, mm_room_hotspots_, remaster_2x_);
    });

    if (room_bmp) {
        D2D1_SIZE_F rs = room_bmp->GetSize();
        float aw = stage_w - 24.0f;
        float ah = room_area_h - 16.0f;
        float s = std::min(aw / std::max(1.0f, rs.width), ah / std::max(1.0f, rs.height));
        float dw = rs.width * s, dh = rs.height * s;
        float ox = stage_card.left + (stage_w - dw) * 0.5f;
        float oy = stage_card.top + 12.0f + (ah - dh) * 0.5f;
        mm_stage_dst_ = D2D1::RectF(ox, oy, ox + dw, oy + dh);

        rt->DrawBitmap(room_bmp.Get(), mm_stage_dst_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        rt->DrawRectangle(mm_stage_dst_, brush(rt, rgba(0xDFAD52, 0.55f)), 1.5f);

        // Render glowing interactive Door / Character / Painting hotspot highlight on hover!
        if (mm_phase_ == MindMazePhase::Exploring && mm_hover_hotspot_ >= 0 &&
            mm_hover_hotspot_ < static_cast<int>(mm_room_hotspots_.size())) {
            const auto& hs = mm_room_hotspots_[mm_hover_hotspot_];
            float sx_h = dw / static_cast<float>(MindMazeEngine::kRoomWidth);
            float sy_h = dh / static_cast<float>(MindMazeEngine::kRoomHeight);
            D2D1_RECT_F hr = D2D1::RectF(ox + hs.x1 * sx_h, oy + hs.y1 * sy_h, ox + hs.x2 * sx_h, oy + hs.y2 * sy_h);
            D2D1_COLOR_F hcol = (hs.kind == MindMazeHotspotKind::Character) ? theme_.accent_teal : theme_.accent_gold;
            draw_rounded_box(rt, hr, 6.0f, D2D1::ColorF(hcol.r, hcol.g, hcol.b, 0.16f), hcol, 2.2f);

            std::wstring tip = utf8_to_wide(hs.label);
            float tw = std::min(280.0f, std::max(110.0f, static_cast<float>(tip.size()) * 7.4f + 22.0f));
            float tx = std::clamp(mouse_x_ + 14.0f, mm_stage_dst_.left + 8.0f, mm_stage_dst_.right - tw - 8.0f);
            float ty = std::clamp(mouse_y_ - 34.0f, mm_stage_dst_.top + 8.0f, mm_stage_dst_.bottom - 34.0f);
            D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 28.0f);
            draw_rounded_box(rt, tr, 6.0f, rgba(0x0E131D, 0.94f), hcol, 1.2f);
            draw_text(rt, tip, fmt_center_.Get(), tr, rgba(0xFAF7F0));
        }

        // Subtle permanent golden indicator over Tower Stairs so players spot their floor goal immediately!
        if (cur_room.is_tower && mm_phase_ == MindMazePhase::Exploring) {
            D2D1_RECT_F tbadge = D2D1::RectF(ox + dw * 0.5f - 105.0f, oy + 10.0f, ox + dw * 0.5f + 105.0f, oy + 36.0f);
            draw_rounded_box(rt, tbadge, 13.0f, rgba(0x111722, 0.90f), theme_.accent_gold, 1.4f);
            draw_text(rt, mm_floor_level_ < 3 ? L"\u2605 Tower Stairs to Next Floor" : L"\u2605 Royal Throne Room Stairs!",
                      fmt_center_.Get(), tbadge, theme_.accent_gold);
        }
    }

    // Bottom Speech Bubble / Award Notification / Exploration Tip Drawer
    D2D1_RECT_F drawer = D2D1::RectF(stage_card.left + 12, stage_card.bottom - drawer_h - 10,
                                     stage_card.right - 12, stage_card.bottom - 10);
    if (!mm_award_banner_.empty()) {
        draw_rounded_box(rt, drawer, 10.0f, rgba(0x1E261A), theme_.accent_gold, 1.6f);
        draw_text(rt, L"\u2605  ROYAL COMMENDATION", fmt_ui_small_.Get(), D2D1::RectF(drawer.left + 16, drawer.top + 12, drawer.right - 90, drawer.top + 30), theme_.accent_gold);
        draw_text(rt, utf8_to_wide(mm_award_banner_), fmt_h2_.Get(), D2D1::RectF(drawer.left + 16, drawer.top + 36, drawer.right - 90, drawer.bottom - 14), rgba(0xFAF7F0));
        D2D1_RECT_F okb = D2D1::RectF(drawer.right - 84, drawer.top + 46, drawer.right - 14, drawer.top + 80);
        draw_rounded_box(rt, okb, 6.0f, theme_.accent_gold);
        draw_text(rt, L"Dismiss", fmt_center_.Get(), okb, rgba(0x11151C));
        add_hit(collect_hits, okb, "mm_aw_ok", [this]() { mm_award_banner_.clear(); InvalidateRect(hwnd_, nullptr, FALSE); });
    } else if (mm_dialogue_open_) {
        draw_rounded_box(rt, drawer, 10.0f, rgba(0xF6EFE0), theme_.accent_gold, 1.6f);
        draw_text(rt, utf8_to_wide(mm_dialogue_speaker_), fmt_ui_bold_.Get(),
                  D2D1::RectF(drawer.left + 16, drawer.top + 10, drawer.right - 160, drawer.top + 30), rgba(0x0F5C56));
        draw_text(rt, EncartaDatabase::cp1252_to_wide(mm_dialogue_text_), fmt_caption_.Get(),
                  D2D1::RectF(drawer.left + 16, drawer.top + 32, drawer.right - 16, drawer.bottom - 10), rgba(0x1E242B));
        D2D1_RECT_F cbtn = D2D1::RectF(drawer.right - 72, drawer.top + 8, drawer.right - 12, drawer.top + 28);
        draw_rounded_box(rt, cbtn, 5.0f, rgba(0xE2D8C3));
        draw_text(rt, L"Close", fmt_center_.Get(), cbtn, rgba(0x2D3748));
        add_hit(collect_hits, cbtn, "mm_dlg_close", [this]() { mm_dialogue_open_ = false; InvalidateRect(hwnd_, nullptr, FALSE); });
    } else {
        draw_rounded_box(rt, drawer, 10.0f, rgba(0x101621), rgba(0x253247), 1.0f);
        std::wstring room_desc = cur_room.is_tower
            ? L"You have discovered the Tower Staircase! Click the spiral stairs to answer the guardian's riddle and ascend."
            : (cur_room.style == MindMazeRoomStyle::ManyDoors ? L"The Room of Many Doors — choose a passage to test your knowledge."
            : (cur_room.style == MindMazeRoomStyle::Grating ? L"The Iron Grating Chamber — echoey footsteps rumble from below."
            : L"Click any oak doorway (or use Arrow Keys / WASD) to explore the castle. Click characters to hear their tale, or paintings to focus a subject!"));
        draw_text(rt, L"CASTLE CHRONICLE", fmt_ui_small_.Get(), D2D1::RectF(drawer.left + 16, drawer.top + 14, drawer.right - 16, drawer.top + 32), theme_.accent_teal);
        draw_text(rt, room_desc, fmt_body_.Get(), D2D1::RectF(drawer.left + 16, drawer.top + 36, drawer.right - 16, drawer.bottom - 14), rgba(0xC5D2E3));
    }

    // 3. Right Castle HUD Column (5x5 Mini-Map + Compass + Strike Match + Subject Focus + Award)
    float hx = hud_card.left + 14.0f;
    float hy = hud_card.top + 14.0f;
    float hw = hud_w - 28.0f;

    draw_text(rt, L"CASTLE FLOOR MAP", fmt_ui_small_.Get(), D2D1::RectF(hx, hy, hx + hw, hy + 18), theme_.accent_gold);
    hy += 22.0f;

    // 5x5 Interactive Castle Labyrinth Mini-Map!
    float map_sz = std::min(hw, 198.0f);
    float map_x0 = hx + (hw - map_sz) * 0.5f;
    D2D1_RECT_F mbox = D2D1::RectF(map_x0, hy, map_x0 + map_sz, hy + map_sz);
    draw_rounded_box(rt, mbox, 8.0f, rgba(0x0B1018), rgba(0x2B384E), 1.0f);

    float cell_sz = (map_sz - 16.0f) / static_cast<float>(MindMazeEngine::kGridSize);
    float gx0 = map_x0 + 8.0f, gy0 = hy + 8.0f;
    for (int gy = 0; gy < MindMazeEngine::kGridSize; ++gy) {
        for (int gx = 0; gx < MindMazeEngine::kGridSize; ++gx) {
            const auto& r = mm_grid_[gy * MindMazeEngine::kGridSize + gx];
            if (!r.exists) continue;
            bool show_cell = r.visited || r.revealed;
            // Also show faint silhouette of locked rooms adjacent to visited rooms!
            bool adj_visited = false;
            if (r.door_n && gy > 0 && mm_grid_[(gy - 1) * 5 + gx].visited) adj_visited = true;
            if (r.door_s && gy < 4 && mm_grid_[(gy + 1) * 5 + gx].visited) adj_visited = true;
            if (r.door_e && gx < 4 && mm_grid_[gy * 5 + (gx + 1)].visited) adj_visited = true;
            if (r.door_w && gx > 0 && mm_grid_[gy * 5 + (gx - 1)].visited) adj_visited = true;
            if (!show_cell && !adj_visited) continue;

            float cx0 = gx0 + gx * cell_sz + 4.0f;
            float cy0 = gy0 + gy * cell_sz + 4.0f;
            float cs = cell_sz - 8.0f;
            D2D1_RECT_F cr = D2D1::RectF(cx0, cy0, cx0 + cs, cy0 + cs);
            bool is_cur = (gx == mm_room_x_ && gy == mm_room_y_);

            D2D1_COLOR_F fill = is_cur ? theme_.accent_gold
                              : (r.visited ? rgba(0x1E6B64)
                              : (r.revealed ? rgba(0x2B394F) : rgba(0x17202F)));
            D2D1_COLOR_F brd  = is_cur ? rgba(0xFFFFFF)
                              : (r.is_tower && (r.visited || r.revealed) ? theme_.accent_gold : rgba(0x475A75));
            draw_rounded_box(rt, cr, 4.0f, fill, brd, is_cur ? 1.8f : 1.0f);

            // Draw doorway connectors for visited/revealed rooms
            if (r.visited || r.revealed) {
                float mx = cx0 + cs * 0.5f, my = cy0 + cs * 0.5f;
                if (r.door_e) rt->DrawLine(D2D1::Point2F(cx0 + cs, my), D2D1::Point2F(cx0 + cs + 8, my), brush(rt, theme_.accent_gold), 2.0f);
                if (r.door_s) rt->DrawLine(D2D1::Point2F(mx, cy0 + cs), D2D1::Point2F(mx, cy0 + cs + 8), brush(rt, theme_.accent_gold), 2.0f);
            }
            if (r.is_tower && (r.visited || r.revealed)) {
                draw_text(rt, L"\u2605", fmt_center_.Get(), cr, is_cur ? rgba(0x11151C) : theme_.accent_gold);
            } else if (is_cur) {
                draw_text(rt, L"\u25CF", fmt_center_.Get(), cr, rgba(0x11151C));
            }
        }
    }
    hy += map_sz + 14.0f;

    // Direction Buttons (N / W / E / S / Tower Stairs)
    draw_text(rt, L"MOVE / DOORS (ARROWS OR CLICK)", fmt_ui_small_.Get(), D2D1::RectF(hx, hy, hx + hw, hy + 18), theme_.accent_teal);
    hy += 22.0f;
    float bw3 = (hw - 8.0f) / 3.0f;
    auto dir_btn = [&](const std::string& id, const wchar_t* lbl, D2D1_RECT_F r, bool enabled, bool gold, std::function<void()> cb) {
        D2D1_COLOR_F bg = !enabled ? rgba(0x18202C)
                        : (gold ? (is_hovered(id) ? rgba(0xECC06A) : theme_.accent_gold)
                                : (is_hovered(id) ? theme_.accent_teal : rgba(0x202C3E)));
        draw_rounded_box(rt, r, 6.0f, bg, enabled ? (gold ? theme_.accent_gold : rgba(0x3B4E6B)) : rgba(0x222C3B), 1.0f);
        draw_text(rt, lbl, fmt_center_.Get(), r, !enabled ? rgba(0x49566B) : (gold ? rgba(0x11151C) : rgba(0xFFFFFF)));
        if (enabled && mm_phase_ == MindMazePhase::Exploring) add_hit(collect_hits, r, id, std::move(cb));
    };
    dir_btn("mm_mv_n", cur_room.is_tower ? L"\u2605 Stairs" : L"\u25B2 North",
            D2D1::RectF(hx + bw3 + 4.0f, hy, hx + bw3 * 2.0f + 4.0f, hy + 28.0f),
            cur_room.door_n || cur_room.is_tower, cur_room.is_tower,
            [this, tw = cur_room.is_tower]() { mm_try_move(0, -1, tw); });
    dir_btn("mm_mv_w", L"\u25C0 West",
            D2D1::RectF(hx, hy + 32.0f, hx + bw3, hy + 60.0f), cur_room.door_w, false, [this]() { mm_try_move(-1, 0, false); });
    dir_btn("mm_mv_s", L"\u25BC South",
            D2D1::RectF(hx + bw3 + 4.0f, hy + 32.0f, hx + bw3 * 2.0f + 4.0f, hy + 60.0f), cur_room.door_s, false, [this]() { mm_try_move(0, 1, false); });
    dir_btn("mm_mv_e", L"East \u25B6",
            D2D1::RectF(hx + (bw3 + 4.0f) * 2.0f, hy + 32.0f, hx + hw, hy + 60.0f), cur_room.door_e, false, [this]() { mm_try_move(1, 0, false); });
    hy += 72.0f;

    // Strike a Match (Illuminate Mini-Map & Reveal Tower Stairs!)
    bool can_match = (mm_matches_ > 1 && mm_phase_ == MindMazePhase::Exploring);
    D2D1_RECT_F match_btn = D2D1::RectF(hx, hy, hx + hw, hy + 32.0f);
    draw_rounded_box(rt, match_btn, 7.0f,
                     can_match ? (is_hovered("mm_match") ? rgba(0x3B2B18) : rgba(0x282016)) : rgba(0x181F2A),
                     can_match ? theme_.accent_gold : rgba(0x2A3546), 1.0f);
    draw_text(rt, L"\U0001F525 Strike Match (Reveal Tower)", fmt_center_.Get(), match_btn,
              can_match ? theme_.accent_gold : rgba(0x526077));
    if (can_match) add_hit(collect_hits, match_btn, "mm_match", [this]() { mm_strike_match(); });
    hy += 42.0f;

    // Active Trivia Subject Focus Chip
    int eff_cat = (mm_painting_cat_override_ >= 0) ? mm_painting_cat_override_ : mm_cat_filter_;
    draw_text(rt, L"NEXT QUESTION SUBJECT", fmt_ui_small_.Get(), D2D1::RectF(hx, hy, hx + hw, hy + 16), theme_.accent_teal);
    hy += 18.0f;
    D2D1_RECT_F cbox = D2D1::RectF(hx, hy, hx + hw, hy + 28.0f);
    draw_rounded_box(rt, cbox, 6.0f, rgba(0x1B2434), rgba(0x31425B), 1.0f);
    std::wstring cs = utf8_to_wide(MindMazeEngine::category_name(eff_cat));
    draw_text(rt, cs, fmt_ui_small_.Get(), D2D1::RectF(cbox.left + 8, cbox.top, cbox.right - 22, cbox.bottom), rgba(0xE2ECF8));
    if (mm_painting_cat_override_ >= 0) {
        D2D1_RECT_F xbtn = D2D1::RectF(cbox.right - 22, cbox.top + 4, cbox.right - 4, cbox.bottom - 4);
        draw_text(rt, L"\u2715", fmt_center_.Get(), xbtn, theme_.accent_gold);
        add_hit(collect_hits, xbtn, "mm_clr_pcat", [this]() { mm_painting_cat_override_ = -1; InvalidateRect(hwnd_, nullptr, FALSE); });
    }
    hy += 38.0f;

    // Award / Rank Card at bottom of HUD
    if (hy + 74.0f < hud_card.bottom - 8.0f) {
        D2D1_RECT_F acard = D2D1::RectF(hx, hy, hx + hw, std::min(hud_card.bottom - 12.0f, hy + 88.0f));
        draw_rounded_box(rt, acard, 8.0f, rgba(0x0E141E), rgba(0x33445E), 1.0f);
        draw_text(rt, L"CURRENT AWARD", fmt_ui_small_.Get(), D2D1::RectF(acard.left + 10, acard.top + 8, acard.right - 64, acard.top + 24), theme_.accent_gold);
        draw_text(rt, utf8_to_wide(cur_aw.rank_title), fmt_ui_bold_.Get(), D2D1::RectF(acard.left + 10, acard.top + 26, acard.right - 64, acard.top + 48), rgba(0xFFFFFF));
        int next_thr = (mm_score_ < 5000) ? 5000 : ((mm_score_ < 10000) ? 10000 : ((mm_score_ < 15000) ? 15000 : 20000));
        wchar_t nxt[64];
        std::swprintf(nxt, 64, L"Next Rank: %d pts", next_thr);
        draw_text(rt, nxt, fmt_ui_small_.Get(), D2D1::RectF(acard.left + 10, acard.top + 52, acard.right - 64, acard.top + 70), rgba(0x94A3B8));
        if (!cur_aw.sprite_stream.empty()) {
            ComPtr<ID2D1Bitmap> abmp = get_mm_bmp("mm_aw:" + cur_aw.sprite_stream, [&](ImageBGRA& out) {
                return mm.load_bag_image(cur_aw.sprite_stream, out, true, false);
            });
            if (abmp) {
                D2D1_RECT_F med = D2D1::RectF(acard.right - 64.0f, acard.top + 10.0f,
                                              acard.right - 10.0f, acard.bottom - 10.0f);
                draw_rounded_box(rt, med, 8.0f, rgba(0x182232), rgba(0xDFAD52, 0.45f), 1.0f);
                D2D1_SIZE_F as = abmp->GetSize();
                float s = std::min(42.0f / std::max(1.0f, as.width), 54.0f / std::max(1.0f, as.height));
                float dw = as.width * s, dh = as.height * s;
                rt->DrawBitmap(abmp.Get(), D2D1::RectF(
                                   med.left + ((med.right - med.left) - dw) * 0.5f,
                                   med.top + ((med.bottom - med.top) - dh) * 0.5f,
                                   med.left + ((med.right - med.left) + dw) * 0.5f,
                                   med.top + ((med.bottom - med.top) + dh) * 0.5f),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
    }

    // ========================================================================
    // PHASE 5 OVERLAY: MINDMAZE TRIVIA QUESTION MODAL (Over Dimmed Chamber!)
    // ========================================================================
    if (mm_phase_ == MindMazePhase::Question && mm_active_q_) {
        rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, rgba(0x070B12, 0.74f)));

        float mw = std::min(740.0f, w - 56.0f);
        float mh = std::min(530.0f, h - 56.0f);
        D2D1_RECT_F modal = D2D1::RectF(x + (w - mw) * 0.5f, y + (h - mh) * 0.5f,
                                        x + (w + mw) * 0.5f, y + (h + mh) * 0.5f);
        draw_rounded_box(rt, modal, 14.0f, rgba(0xFAF4E8));
        add_hit(collect_hits, modal, "mm_q_eat", []() {});

        // Top Obsidian Header Strip inside Trivia Modal (rounded top corners matching modal!)
        D2D1_RECT_F mhdr = D2D1::RectF(modal.left + 1.0f, modal.top + 1.0f, modal.right - 1.0f, modal.top + 56.0f);
        draw_rounded_box(rt, mhdr, 13.0f, rgba(0x141B27));
        rt->FillRectangle(D2D1::RectF(mhdr.left, mhdr.bottom - 14.0f, mhdr.right, mhdr.bottom), brush(rt, rgba(0x141B27)));
        rt->DrawLine(D2D1::Point2F(modal.left + 1.0f, mhdr.bottom), D2D1::Point2F(modal.right - 1.0f, mhdr.bottom), brush(rt, theme_.accent_gold), 1.5f);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(modal, 14.0f, 14.0f), brush(rt, theme_.accent_gold), 2.2f);

        std::wstring qcat = utf8_to_wide(MindMazeEngine::category_name(mm_active_q_->cat_idx));
        std::wstring qdiff = utf8_to_wide(MindMazeEngine::difficulty_name(mm_active_q_->difficulty));
        draw_text(rt, mm_q_target_tower_ ? (L"\u2605 TOWER GUARDIAN RIDDLE  \u00B7  " + qcat) : (L"CASTLE DOOR RIDDLE  \u00B7  " + qcat),
                  fmt_ui_bold_.Get(), D2D1::RectF(mhdr.left + 18, mhdr.top + 8, mhdr.right - 170, mhdr.top + 30), theme_.accent_gold);
        draw_text(rt, qdiff, fmt_ui_small_.Get(), D2D1::RectF(mhdr.left + 18, mhdr.top + 30, mhdr.right - 170, mhdr.bottom - 4), rgba(0x9BAAC0));

        // Live Points Countdown Badge (COUNTDN inspired!)
        D2D1_RECT_F pts_box = D2D1::RectF(mhdr.right - 156, mhdr.top + 10, mhdr.right - 14, mhdr.bottom - 10);
        draw_rounded_box(rt, pts_box, 18.0f, rgba(0x1E293B), theme_.accent_gold, 1.4f);
        wchar_t pbuf[48];
        std::swprintf(pbuf, 48, L"%d Points", mm_q_solved_ ? mm_q_awarded_pts_ : mm_q_points_avail_);
        draw_text(rt, pbuf, fmt_center_.Get(), pts_box, theme_.accent_gold);

        // Question Prompt
        float qx = modal.left + 26.0f;
        float qw = mw - 52.0f;
        float qy = mhdr.bottom + 20.0f;
        std::wstring qtxt = EncartaDatabase::cp1252_to_wide(mm_active_q_->question);
        ComPtr<IDWriteTextLayout> qlay;
        float qh = 72.0f;
        if (SUCCEEDED(dwrite_factory_->CreateTextLayout(qtxt.c_str(), static_cast<UINT32>(qtxt.size()),
                                                        fmt_h2_.Get(), qw, 160.0f, qlay.GetAddressOf()))) {
            qlay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.32f, 1.05f);
            DWRITE_TEXT_METRICS qm{};
            qlay->GetMetrics(&qm);
            rt->DrawTextLayout(D2D1::Point2F(qx, qy), qlay.Get(), brush(rt, rgba(0x18202B)));
            qh = std::max(54.0f, qm.height + 16.0f);
        }
        qy += qh + 6.0f;

        // 4 Shuffled Answer Choice Cards (A, B, C, D — click or press 1-4!)
        const wchar_t* letters[4] = { L"A", L"B", L"C", L"D" };
        for (int i = 0; i < 4; ++i) {
            int raw_idx = mm_q_order_[i];
            bool elim = mm_q_eliminated_[i];
            bool is_correct = (raw_idx == 0);
            bool show_right = (mm_q_solved_ || mm_q_failed_out_) && is_correct;
            std::string cid = "mm_ans_" + std::to_string(i);

            D2D1_RECT_F ar = D2D1::RectF(qx, qy, qx + qw, qy + 44.0f);
            D2D1_COLOR_F bg = show_right ? rgba(0x0F766E)
                            : (elim ? rgba(0xE8D8D8)
                            : (is_hovered(cid) && !mm_q_solved_ && !mm_q_failed_out_ ? rgba(0xEFE4CC) : rgba(0xFFFFFF)));
            D2D1_COLOR_F brd = show_right ? rgba(0x0D9488)
                             : (elim ? rgba(0xDC2626, 0.5f)
                             : (is_hovered(cid) ? theme_.accent_teal : rgba(0xD3C8B2)));
            draw_rounded_box(rt, ar, 8.0f, bg, brd, (show_right || is_hovered(cid)) ? 1.8f : 1.0f);

            D2D1_RECT_F lbadge = D2D1::RectF(ar.left + 10, ar.top + 9, ar.left + 36, ar.bottom - 9);
            draw_rounded_box(rt, lbadge, 6.0f, show_right ? rgba(0xFFFFFF, 0.25f) : (elim ? rgba(0xDC2626, 0.2f) : rgba(0x182230)));
            draw_text(rt, letters[i], fmt_center_.Get(), lbadge, show_right ? rgba(0xFFFFFF) : (elim ? rgba(0x991B1B) : theme_.accent_gold));

            std::wstring atxt = EncartaDatabase::cp1252_to_wide(mm_active_q_->choices[raw_idx].text);
            draw_text(rt, atxt, show_right ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                      D2D1::RectF(lbadge.right + 12, ar.top, ar.right - 14, ar.bottom),
                      show_right ? rgba(0xFFFFFF) : (elim ? rgba(0x991B1B) : rgba(0x1E2530)));

            if (!elim && !mm_q_solved_ && !mm_q_failed_out_) {
                add_hit(collect_hits, ar, cid, [this, i]() { mm_submit_answer(i); });
            }
            qy += 52.0f;
        }

        // Feedback Banner
        if (!mm_q_feedback_.empty()) {
            D2D1_RECT_F fbar = D2D1::RectF(qx, qy + 2.0f, qx + qw, qy + 34.0f);
            draw_rounded_box(rt, fbar, 6.0f,
                             mm_q_solved_ ? rgba(0xD1FAE5) : rgba(0xFEE2E2),
                             mm_q_solved_ ? rgba(0x0F766E) : rgba(0xDC2626), 1.0f);
            draw_text(rt, utf8_to_wide(mm_q_feedback_), fmt_ui_bold_.Get(),
                      D2D1::RectF(fbar.left + 12, fbar.top, fbar.right - 12, fbar.bottom),
                      mm_q_solved_ ? rgba(0x065F46) : rgba(0x991B1B));
        }

        // Modal Footer Action Buttons (Look Up Clue in Encarta + Continue / Step Back)
        float fy = modal.bottom - 52.0f;
        D2D1_RECT_F clue_btn = D2D1::RectF(qx, fy, qx + 236.0f, fy + 36.0f);
        draw_rounded_box(rt, clue_btn, 7.0f, is_hovered("mm_q_clue") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"\U0001F4D6  Look Up Clue in Encarta", fmt_center_.Get(), clue_btn, rgba(0xFFFFFF));
        add_hit(collect_hits, clue_btn, "mm_q_clue", [this]() { mm_lookup_clue(); });

        if (mm_q_solved_ || mm_q_failed_out_) {
            D2D1_RECT_F cont = D2D1::RectF(modal.right - 236.0f, fy, modal.right - 26.0f, fy + 36.0f);
            draw_rounded_box(rt, cont, 7.0f, is_hovered("mm_q_cont") ? rgba(0xECC06A) : theme_.accent_gold);
            draw_text(rt, mm_q_solved_ ? (mm_q_target_tower_ ? L"Ascend Tower Stairs  \u2192" : L"Enter Chamber  \u2192")
                                       : L"Return to Atrium  \u2192",
                      fmt_center_.Get(), cont, rgba(0x11151C));
            add_hit(collect_hits, cont, "mm_q_cont", [this]() { mm_finish_question_and_move(); });
        } else {
            D2D1_RECT_F cancel = D2D1::RectF(modal.right - 142.0f, fy, modal.right - 26.0f, fy + 36.0f);
            draw_rounded_box(rt, cancel, 7.0f, rgba(0xE2D8C4), rgba(0xB8AD97), 1.0f);
            draw_text(rt, L"Step Back", fmt_center_.Get(), cancel, rgba(0x2D3748));
            add_hit(collect_hits, cancel, "mm_q_cancel", [this]() {
                play_ui_click();
                mm_active_q_ = nullptr;
                mm_phase_ = MindMazePhase::Exploring;
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }
    }
}

void EncartaApp::render_anatomy_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    const auto& systems = db_.anatomy_systems();
    if (systems.empty()) {
        draw_text(rt, L"ANATOMY.M12 interactive anatomy plates were not found on this disc.", fmt_h2_.Get(),
                  D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), theme_.text_secondary);
        return;
    }

    if (anatomy_sys_idx_ >= systems.size()) anatomy_sys_idx_ = 0;
    const auto& sys = systems[anatomy_sys_idx_];
    if (anatomy_plate_idx_ < 0 || anatomy_plate_idx_ >= static_cast<int>(sys.plates.size())) {
        anatomy_plate_idx_ = 0;
    }

    float pad = 22.0f;
    float hdr_h = 62.0f;
    draw_text(rt, L"Interactive Human Anatomy Explorer", fmt_title_.Get(),
              D2D1::RectF(x + pad, y + 12, x + w - 260, y + 54), theme_.text_heading);

    if (sys.article_topic_id != 0xFFFFFFFFu) {
        D2D1_RECT_F abtn = D2D1::RectF(x + w - pad - 210, y + 18, x + w - pad, y + 50);
        draw_rounded_box(rt, abtn, 7.0f, is_hovered("anat_open_sys_art") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"Read " + EncartaDatabase::cp1252_to_wide(sys.article_title) + L" \u2192", fmt_center_.Get(), abtn, rgba(0xFFFFFF));
        add_hit(collect_hits, abtn, "anat_open_sys_art", [this, tid = sys.article_topic_id]() {
            play_ui_click();
            navigate_to_article(tid, true);
        });
    }

    float body_y = y + hdr_h + 6.0f;
    float body_h = std::max(160.0f, (y + h) - body_y - 16.0f);

    // 1. Left Body System Selector Column
    float left_w = 216.0f;
    float ly = body_y;
    for (size_t i = 0; i < systems.size(); ++i) {
        bool sel = (i == anatomy_sys_idx_);
        D2D1_RECT_F sr = D2D1::RectF(x + pad, ly, x + pad + left_w, ly + 48.0f);
        std::string sid = "anat_sys_" + std::to_string(i);
        D2D1_COLOR_F fill = sel ? D2D1::ColorF(theme_.accent_teal.r, theme_.accent_teal.g, theme_.accent_teal.b, 0.16f) : theme_.card_bg;
        D2D1_COLOR_F brd  = (sel || is_hovered(sid)) ? theme_.accent_teal : theme_.card_border;
        draw_rounded_box(rt, sr, 8.0f, fill, brd, sel ? 1.8f : 1.0f);
        if (sel) {
            draw_rounded_box(rt, D2D1::RectF(sr.left + 6, sr.top + 10, sr.left + 10, sr.bottom - 10), 2.0f, theme_.accent_teal);
        }
        draw_text(rt, EncartaDatabase::cp1252_to_wide(systems[i].name), fmt_ui_bold_.Get(),
                  D2D1::RectF(sr.left + 18, sr.top + 6, sr.right - 10, sr.top + 26), theme_.text_primary);
        wchar_t sub[48];
        std::swprintf(sub, 48, L"%zu interactive close-up%s", systems[i].plates.size(), systems[i].plates.size() == 1 ? L"" : L"s");
        draw_text(rt, sub, fmt_ui_small_.Get(), D2D1::RectF(sr.left + 18, sr.top + 26, sr.right - 10, sr.bottom - 4), theme_.text_secondary);
        add_hit(collect_hits, sr, sid, [this, i]() {
            play_ui_click();
            select_anatomy_system(i);
        });
        ly += 54.0f;
    }

    // 2. Right Inspector Column (Close-up .DIB Plate + Caption + Plate List)
    float right_w = std::min(356.0f, std::max(260.0f, w * 0.30f));
    float rx = x + w - pad - right_w;
    D2D1_RECT_F right_card = D2D1::RectF(rx, body_y, rx + right_w, body_y + body_h);
    draw_rounded_box(rt, right_card, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);

    // 3. Center Interactive .SHG Stage
    float stage_x = x + pad + left_w + 16.0f;
    float stage_w = std::max(220.0f, rx - stage_x - 16.0f);
    D2D1_RECT_F stage = D2D1::RectF(stage_x, body_y, stage_x + stage_w, body_y + body_h);
    draw_rounded_box(rt, stage, 12.0f, rgba(0x0E131B), theme_.accent_gold, 1.2f);

    // Load & cache system .SHG bitmap
    int scale = remaster_2x_ ? 2 : 1;
    std::string sys_key = "anat_sys:" + std::to_string(anatomy_sys_idx_) + ":" + std::to_string(scale);
    ComPtr<ID2D1Bitmap> sys_bmp;
    auto git = gpu_bitmaps_.find(sys_key);
    if (git != gpu_bitmaps_.end()) {
        sys_bmp = git->second;
    } else {
        ImageBGRA img;
        {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto dit = decoded_images_.find(sys_key);
            if (dit != decoded_images_.end()) img = dit->second;
        }
        if (!img.valid()) {
            std::vector<ShgHotspot> hs;
            if (db_.load_anatomy_system_image(anatomy_sys_idx_, img, hs, remaster_2x_)) {
                std::lock_guard<std::mutex> lock(img_mutex_);
                decoded_images_[sys_key] = img;
            }
        }
        if (img.valid()) {
            sys_bmp = create_d2d_bitmap(rt, img);
            if (sys_bmp) gpu_bitmaps_[sys_key] = sys_bmp;
        }
    }

    // Header inside center stage
    draw_text(rt, EncartaDatabase::cp1252_to_wide(sys.name) + L"  \u00B7  Click any glowing hotspot pin to inspect",
              fmt_ui_small_.Get(), D2D1::RectF(stage.left + 16, stage.top + 10, stage.right - 16, stage.top + 30), theme_.accent_gold);

    if (sys_bmp) {
        D2D1_SIZE_F bs = sys_bmp->GetSize();
        float avail_w = (stage.right - stage.left) - 28.0f;
        float avail_h = (stage.bottom - stage.top) - 52.0f;
        float s = std::min(avail_w / std::max(1.0f, bs.width), avail_h / std::max(1.0f, bs.height));
        float dw = bs.width * s;
        float dh = bs.height * s;
        float ox = stage.left + ((stage.right - stage.left) - dw) * 0.5f;
        float oy = stage.top + 36.0f + (avail_h - dh) * 0.5f;
        D2D1_RECT_F dst = D2D1::RectF(ox, oy, ox + dw, oy + dh);
        rt->DrawBitmap(sys_bmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

        // Render clickable glowing interactive .SHG hotspot pins!
        float sx_hs = dw / std::max(1.0f, static_cast<float>(sys.image_w));
        float sy_hs = dh / std::max(1.0f, static_cast<float>(sys.image_h));
        for (size_t i = 0; i < sys.plates.size(); ++i) {
            const auto& pl = sys.plates[i];
            float hx = ox + (pl.hotspot.x + pl.hotspot.width * 0.5f) * sx_hs;
            float hy = oy + (pl.hotspot.y + pl.hotspot.height * 0.5f) * sy_hs;
            std::string hid = "anat_hs_" + std::to_string(i);
            bool active = (static_cast<int>(i) == anatomy_plate_idx_);
            bool hov = is_hovered(hid);
            float rad = (active || hov) ? 14.0f : 11.5f;

            // Outer glow ring
            D2D1_ELLIPSE halo = D2D1::Ellipse(D2D1::Point2F(hx, hy), rad + 4.0f, rad + 4.0f);
            rt->FillEllipse(halo, brush(rt, active ? rgba(0xDFAD52, 0.34f) : rgba(0x0F766E, 0.32f)));
            // Pin circle
            D2D1_ELLIPSE pin = D2D1::Ellipse(D2D1::Point2F(hx, hy), rad, rad);
            rt->FillEllipse(pin, brush(rt, active ? theme_.accent_gold : (hov ? theme_.accent_teal_hover : theme_.accent_teal)));
            rt->DrawEllipse(pin, brush(rt, rgba(0xFFFFFF, 0.92f)), 1.6f);

            wchar_t num[8];
            std::swprintf(num, 8, L"%zu", i + 1);
            draw_text(rt, num, fmt_center_.Get(), D2D1::RectF(hx - rad, hy - rad, hx + rad, hy + rad),
                      active ? rgba(0x11151C) : rgba(0xFFFFFF));

            D2D1_RECT_F hit_r = D2D1::RectF(hx - 18.0f, hy - 18.0f, hx + 18.0f, hy + 18.0f);
            add_hit(collect_hits, hit_r, hid, [this, i]() {
                play_ui_click();
                anatomy_plate_idx_ = static_cast<int>(i);
                InvalidateRect(hwnd_, nullptr, FALSE);
            });

            if (hov) {
                std::wstring tip = EncartaDatabase::cp1252_to_wide(pl.title);
                float tw = std::min(220.0f, std::max(96.0f, static_cast<float>(tip.size()) * 7.2f + 22.0f));
                float tx = std::clamp(hx + 16.0f, stage.left + 8.0f, stage.right - tw - 8.0f);
                float ty = std::clamp(hy - 14.0f, stage.top + 34.0f, stage.bottom - 34.0f);
                D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 28.0f);
                draw_rounded_box(rt, tr, 6.0f, rgba(0x131822, 0.94f), theme_.accent_gold, 1.0f);
                draw_text(rt, tip, fmt_center_.Get(), tr, rgba(0xFAF7F0));
            }
        }
    }

    // 4. Populate Right Detail Plate Inspector
    rt->PushAxisAlignedClip(right_card, D2D1_ANTIALIAS_MODE_ALIASED);
    float iy = right_card.top + 14.0f - anatomy_plate_scroll_;
    float ipad = 14.0f;
    float iw = right_w - ipad * 2.0f;

    if (!sys.plates.empty()) {
        const auto& pl = sys.plates[anatomy_plate_idx_];
        wchar_t phdr[64];
        std::swprintf(phdr, 64, L"CLOSE-UP PLATE %d OF %zu", anatomy_plate_idx_ + 1, sys.plates.size());
        draw_text(rt, phdr, fmt_ui_small_.Get(), D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 18), theme_.accent_teal);
        iy += 20.0f;

        draw_text(rt, EncartaDatabase::cp1252_to_wide(pl.title), fmt_h2_.Get(),
                  D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 30), theme_.text_heading);
        iy += 34.0f;

        // Load & display close-up .DIB plate
        D2D1_RECT_F pbox = D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 224.0f);
        draw_rounded_box(rt, pbox, 8.0f, rgba(0x0E131B), theme_.accent_gold, 1.0f);

        if (!pl.dib_stream.empty()) {
            std::string pkey = "anat_plate:" + pl.dib_stream + ":" + std::to_string(scale);
            ComPtr<ID2D1Bitmap> pbmp;
            auto pgit = gpu_bitmaps_.find(pkey);
            if (pgit != gpu_bitmaps_.end()) {
                pbmp = pgit->second;
            } else {
                ImageBGRA pimg;
                {
                    std::lock_guard<std::mutex> lock(img_mutex_);
                    auto dit = decoded_images_.find(pkey);
                    if (dit != decoded_images_.end()) pimg = dit->second;
                }
                if (!pimg.valid()) {
                    if (db_.load_anatomy_plate_image(pl.dib_stream, pimg, remaster_2x_)) {
                        std::lock_guard<std::mutex> lock(img_mutex_);
                        decoded_images_[pkey] = pimg;
                    }
                }
                if (pimg.valid()) {
                    pbmp = create_d2d_bitmap(rt, pimg);
                    if (pbmp) gpu_bitmaps_[pkey] = pbmp;
                }
            }
            if (pbmp) {
                D2D1_SIZE_F bs = pbmp->GetSize();
                float bw = (pbox.right - pbox.left) - 12.0f;
                float bh = (pbox.bottom - pbox.top) - 12.0f;
                float s = std::min(bw / std::max(1.0f, bs.width), bh / std::max(1.0f, bs.height));
                float dw = bs.width * s, dh = bs.height * s;
                D2D1_RECT_F pdst = D2D1::RectF(
                    pbox.left + ((pbox.right - pbox.left) - dw) * 0.5f,
                    pbox.top + ((pbox.bottom - pbox.top) - dh) * 0.5f,
                    pbox.left + ((pbox.right - pbox.left) + dw) * 0.5f,
                    pbox.top + ((pbox.bottom - pbox.top) + dh) * 0.5f);
                rt->DrawBitmap(pbmp.Get(), pdst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        iy += 236.0f;

        if (!pl.caption.empty()) {
            draw_text(rt, EncartaDatabase::cp1252_to_wide(pl.caption), fmt_caption_.Get(),
                      D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 96.0f), theme_.text_primary);
            iy += 102.0f;
        }
        if (!pl.credit.empty()) {
            draw_text(rt, L"Credit: " + EncartaDatabase::cp1252_to_wide(pl.credit), fmt_ui_small_.Get(),
                      D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 22.0f), theme_.text_secondary);
            iy += 26.0f;
        }
        if (pl.article_topic_id != 0xFFFFFFFFu) {
            D2D1_RECT_F jbtn = D2D1::RectF(rx + ipad, iy, rx + ipad + 168.0f, iy + 30.0f);
            draw_rounded_box(rt, jbtn, 6.0f, is_hovered("anat_plate_art") ? theme_.accent_teal_hover : theme_.accent_teal);
            draw_text(rt, L"Open Related Article", fmt_center_.Get(), jbtn, rgba(0xFFFFFF));
            add_hit(collect_hits, jbtn, "anat_plate_art", [this, tid = pl.article_topic_id]() {
                play_ui_click();
                navigate_to_article(tid, true);
            });
            iy += 42.0f;
        }

        // List of all detail plates in this system
        draw_text(rt, L"ALL PLATES IN THIS SYSTEM", fmt_ui_small_.Get(),
                  D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 18), theme_.accent_gold);
        iy += 24.0f;
        for (size_t i = 0; i < sys.plates.size(); ++i) {
            D2D1_RECT_F pr = D2D1::RectF(rx + ipad, iy, rx + ipad + iw, iy + 30.0f);
            std::string pid = "anat_plist_" + std::to_string(i);
            bool sel = (static_cast<int>(i) == anatomy_plate_idx_);
            draw_rounded_box(rt, pr, 6.0f, sel ? theme_.sidebar_active : (is_hovered(pid) ? theme_.page_bg : rgba(0, 0)),
                             sel ? theme_.accent_teal : rgba(0, 0), 1.0f);
            wchar_t lbl[160];
            std::swprintf(lbl, 160, L"%zu.  %s", i + 1, EncartaDatabase::cp1252_to_wide(sys.plates[i].title).c_str());
            draw_text(rt, lbl, sel ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                      D2D1::RectF(pr.left + 8, pr.top, pr.right - 8, pr.bottom),
                      sel ? rgba(0xFFFFFF) : theme_.text_primary);
            if (pr.bottom > right_card.top && pr.top < right_card.bottom) {
                add_hit(collect_hits, pr, pid, [this, i]() {
                    play_ui_click();
                    anatomy_plate_idx_ = static_cast<int>(i);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
            }
            iy += 34.0f;
        }
    }

    float max_pscroll = std::max(0.0f, (iy + anatomy_plate_scroll_) - right_card.bottom + 16.0f);
    anatomy_plate_scroll_ = std::clamp(anatomy_plate_scroll_, 0.0f, max_pscroll);
    rt->PopAxisAlignedClip();
}

void EncartaApp::render_highlights_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    const auto& all_slides = db_.highlight_slides();
    if (all_slides.empty()) {
        draw_text(rt, L"HILITE.M12 slides were not found on this disc.", fmt_h2_.Get(),
                  D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), theme_.text_secondary);
        return;
    }
    if (hilite_indices_.empty()) refresh_highlights();
    if (hilite_selected_pos_ >= hilite_indices_.size()) hilite_selected_pos_ = 0;

    float pad = 24.0f;
    float hy = y + 14.0f;
    draw_text(rt, L"Encarta '95 Highlights & Guided Tour", fmt_title_.Get(),
              D2D1::RectF(x + pad, hy, x + w - 420, hy + 44), theme_.text_heading);

    // Authentic 1995 Encarta Theme Music & Voiceover Intros!
    float ax = x + w - pad;
    auto add_audio_btn = [&](const std::string& id, const wchar_t* lbl, float bw, bool gold, const char* wav, const char* title) {
        D2D1_RECT_F r = D2D1::RectF(ax - bw, hy + 6, ax, hy + 38);
        draw_rounded_box(rt, r, 7.0f,
                         gold ? (is_hovered(id) ? rgba(0xE8B960) : theme_.accent_gold)
                              : (is_hovered(id) ? theme_.accent_teal : theme_.card_bg),
                         gold ? theme_.accent_gold : theme_.card_border, 1.0f);
        draw_text(rt, lbl, fmt_center_.Get(), r,
                  gold ? rgba(0x11151C) : (is_hovered(id) ? rgba(0xFFFFFF) : theme_.text_primary));
        add_hit(collect_hits, r, id, [this, wv = std::string(wav), tt = std::string(title)]() {
            play_hilite_audio(wv, tt);
        });
        ax -= (bw + 8.0f);
    };
    add_audio_btn("hil_i3", L"Intro 3", 68.0f, false, "intro3.wav", "Encarta '95 Tour Intro 3");
    add_audio_btn("hil_i2", L"Intro 2", 68.0f, false, "intro2.wav", "Encarta '95 Tour Intro 2");
    add_audio_btn("hil_i1", L"Intro 1", 68.0f, false, "intro1.wav", "Encarta '95 Tour Intro 1");
    add_audio_btn("hil_theme", L"\u266B Play '95 Theme Music", 174.0f, true, "enctheme.wav", "Microsoft Encarta '95 Theme");

    // Category filter pills
    const char* cats[] = { "", "Showcase", "Tour & Features", "Research Tips", "Credits" };
    const wchar_t* clbls[] = { L"All Slides", L"Showcase", L"Tour & Features", L"Research Tips", L"Credits" };
    float px = x + pad;
    float py = hy + 50.0f;
    for (int i = 0; i < 5; ++i) {
        float pw = (i == 2) ? 124.0f : (i == 3 ? 116.0f : 92.0f);
        D2D1_RECT_F pr = D2D1::RectF(px, py, px + pw, py + 28.0f);
        bool on = (hilite_cat_filter_ == cats[i]);
        draw_rounded_box(rt, pr, 14.0f, on ? theme_.accent_teal : theme_.card_bg, theme_.card_border, 1.0f);
        draw_text(rt, clbls[i], fmt_center_.Get(), pr, on ? rgba(0xFFFFFF) : theme_.text_primary);
        add_hit(collect_hits, pr, "hil_cat_" + std::to_string(i), [this, c = std::string(cats[i])]() {
            play_ui_click();
            hilite_cat_filter_ = c;
            hilite_selected_pos_ = 0;
            refresh_highlights();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        px += pw + 8.0f;
    }

    const auto& slide = all_slides[hilite_indices_[hilite_selected_pos_]];
    float strip_h = 112.0f;
    float stage_top = py + 40.0f;
    float stage_bot = (y + h) - strip_h - 18.0f;
    float stage_h = std::max(220.0f, stage_bot - stage_top);

    // Main Museum Slide Showcase Card
    D2D1_RECT_F card = D2D1::RectF(x + pad, stage_top, x + w - pad, stage_top + stage_h);
    draw_rounded_box(rt, card, 14.0f, rgba(0x111620), theme_.accent_gold, 1.3f);

    // Helper to load/cache any HILITE.M12 DIB (upscaled 2x when remaster_2x_ is enabled!)
    auto get_hilite_bmp = [&](const std::string& stream, bool upscale) -> ComPtr<ID2D1Bitmap> {
        std::string key = "hil:" + stream + (upscale ? ":2x" : ":1x");
        auto git = gpu_bitmaps_.find(key);
        if (git != gpu_bitmaps_.end()) return git->second;
        ImageBGRA img;
        {
            std::lock_guard<std::mutex> lock(img_mutex_);
            auto dit = decoded_images_.find(key);
            if (dit != decoded_images_.end()) img = dit->second;
        }
        if (!img.valid()) {
            if (db_.load_hilite_image(stream, img) && img.valid()) {
                if (upscale && img.width <= 540) {
                    img = MediaDecoders::upscale_restore(img, img.width * 2, img.height * 2, 0.22f);
                }
                std::lock_guard<std::mutex> lock(img_mutex_);
                decoded_images_[key] = img;
            }
        }
        if (img.valid()) {
            auto b = create_d2d_bitmap(rt, img);
            if (b) gpu_bitmaps_[key] = b;
            return b;
        }
        return nullptr;
    };

    float footer_h = 74.0f;
    D2D1_RECT_F img_area = D2D1::RectF(card.left + 68.0f, card.top + 16.0f, card.right - 68.0f, card.bottom - footer_h);
    if (auto sbmp = get_hilite_bmp(slide.stream_name, remaster_2x_)) {
        D2D1_SIZE_F bs = sbmp->GetSize();
        float bw = img_area.right - img_area.left;
        float bh = img_area.bottom - img_area.top;
        float s = std::min(bw / std::max(1.0f, bs.width), bh / std::max(1.0f, bs.height));
        float dw = bs.width * s, dh = bs.height * s;
        D2D1_RECT_F dst = D2D1::RectF(
            img_area.left + (bw - dw) * 0.5f, img_area.top + (bh - dh) * 0.5f,
            img_area.left + (bw + dw) * 0.5f, img_area.top + (bh + dh) * 0.5f);
        rt->DrawBitmap(sbmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        rt->DrawRectangle(dst, brush(rt, rgba(0xDFAD52, 0.45f)), 1.0f);
    }

    // Prev / Next Slide Buttons
    float mid_y = (img_area.top + img_area.bottom) * 0.5f;
    D2D1_RECT_F prev_r = D2D1::RectF(card.left + 14.0f, mid_y - 24.0f, card.left + 54.0f, mid_y + 24.0f);
    draw_rounded_box(rt, prev_r, 8.0f, is_hovered("hil_prev") ? theme_.accent_teal : rgba(0x1E2633), theme_.border, 1.0f);
    draw_text(rt, L"\u25C0", fmt_center_.Get(), prev_r, rgba(0xFFFFFF));
    add_hit(collect_hits, prev_r, "hil_prev", [this]() {
        play_ui_click();
        if (!hilite_indices_.empty()) {
            hilite_selected_pos_ = (hilite_selected_pos_ == 0) ? (hilite_indices_.size() - 1) : (hilite_selected_pos_ - 1);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    });

    D2D1_RECT_F next_r = D2D1::RectF(card.right - 54.0f, mid_y - 24.0f, card.right - 14.0f, mid_y + 24.0f);
    draw_rounded_box(rt, next_r, 8.0f, is_hovered("hil_next") ? theme_.accent_teal : rgba(0x1E2633), theme_.border, 1.0f);
    draw_text(rt, L"\u25B6", fmt_center_.Get(), next_r, rgba(0xFFFFFF));
    add_hit(collect_hits, next_r, "hil_next", [this]() {
        play_ui_click();
        if (!hilite_indices_.empty()) {
            hilite_selected_pos_ = (hilite_selected_pos_ + 1) % hilite_indices_.size();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    });

    // Slide Info Footer
    float fy = card.bottom - footer_h + 8.0f;
    rt->DrawLine(D2D1::Point2F(card.left + 18, fy - 4), D2D1::Point2F(card.right - 18, fy - 4), brush(rt, theme_.border), 1.0f);
    wchar_t ctr[64];
    std::swprintf(ctr, 64, L"%s  \u00B7  Slide %zu of %zu  (%s)",
                  utf8_to_wide(slide.category).c_str(), hilite_selected_pos_ + 1, hilite_indices_.size(),
                  utf8_to_wide(slide.stream_name).c_str());
    draw_text(rt, ctr, fmt_ui_small_.Get(), D2D1::RectF(card.left + 22, fy, card.right - 180, fy + 18), theme_.accent_teal);
    draw_text(rt, utf8_to_wide(slide.title), fmt_h2_.Get(), D2D1::RectF(card.left + 22, fy + 18, card.right - 180, fy + 42), rgba(0xFAF7F0));
    draw_text(rt, utf8_to_wide(slide.subtitle), fmt_caption_.Get(), D2D1::RectF(card.left + 22, fy + 42, card.right - 180, card.bottom - 6), rgba(0xB8C4D4));

    if (!slide.paired_wav.empty()) {
        D2D1_RECT_F sbtn = D2D1::RectF(card.right - 166, fy + 14, card.right - 20, fy + 48);
        draw_rounded_box(rt, sbtn, 7.0f, theme_.accent_gold);
        draw_text(rt, L"\u266B Play Slide Audio", fmt_center_.Get(), sbtn, rgba(0x11151C));
        add_hit(collect_hits, sbtn, "hil_slide_aud", [this, wv = slide.paired_wav, tt = slide.title]() {
            play_hilite_audio(wv, tt);
        });
    }

    // Bottom Scrollable Thumbnail Filmstrip
    float sy = card.bottom + 12.0f;
    float tw = 148.0f, th = strip_h - 6.0f, tgap = 10.0f;
    float total_strip_w = static_cast<float>(hilite_indices_.size()) * (tw + tgap);
    float vis_strip_w = w - pad * 2.0f;
    float max_strip = std::max(0.0f, total_strip_w - vis_strip_w);
    hilite_strip_scroll_ = std::clamp(hilite_strip_scroll_, 0.0f, max_strip);

    D2D1_RECT_F strip_clip = D2D1::RectF(x + pad, sy, x + w - pad, sy + th + 2.0f);
    rt->PushAxisAlignedClip(strip_clip, D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = 0; i < hilite_indices_.size(); ++i) {
        float bx = x + pad + static_cast<float>(i) * (tw + tgap) - hilite_strip_scroll_;
        if (bx + tw < strip_clip.left) continue;
        if (bx > strip_clip.right) break;
        const auto& hs = all_slides[hilite_indices_[i]];
        D2D1_RECT_F tr = D2D1::RectF(bx, sy, bx + tw, sy + th);
        bool sel = (i == hilite_selected_pos_);
        std::string tid = "hil_th_" + std::to_string(i);
        draw_rounded_box(rt, tr, 8.0f, theme_.card_bg,
                         sel ? theme_.accent_gold : (is_hovered(tid) ? theme_.accent_teal : theme_.card_border),
                         sel ? 2.0f : 1.0f);
        D2D1_RECT_F timg = D2D1::RectF(tr.left + 5, tr.top + 5, tr.right - 5, tr.bottom - 26);
        draw_rounded_box(rt, timg, 4.0f, rgba(0x0E131B));
        if (auto tb = get_hilite_bmp(hs.stream_name, false)) {
            D2D1_SIZE_F bs = tb->GetSize();
            float s = std::min((timg.right - timg.left) / std::max(1.0f, bs.width),
                               (timg.bottom - timg.top) / std::max(1.0f, bs.height));
            float dw = bs.width * s, dh = bs.height * s;
            D2D1_RECT_F d = D2D1::RectF(
                timg.left + ((timg.right - timg.left) - dw) * 0.5f,
                timg.top + ((timg.bottom - timg.top) - dh) * 0.5f,
                timg.left + ((timg.right - timg.left) + dw) * 0.5f,
                timg.top + ((timg.bottom - timg.top) + dh) * 0.5f);
            rt->DrawBitmap(tb.Get(), d, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        draw_text(rt, utf8_to_wide(hs.title), fmt_ui_small_.Get(),
                  D2D1::RectF(tr.left + 6, tr.bottom - 23, tr.right - 6, tr.bottom - 3), theme_.text_primary);
        D2D1_RECT_F hr = D2D1::RectF(std::max(strip_clip.left, tr.left), tr.top, std::min(strip_clip.right, tr.right), tr.bottom);
        add_hit(collect_hits, hr, tid, [this, i]() {
            play_ui_click();
            hilite_selected_pos_ = i;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    }
    rt->PopAxisAlignedClip();
}

void EncartaApp::render_motion_player(ID2D1RenderTarget* rt, float w, float h, bool collect_hits) {
    D2D1_RECT_F full = D2D1::RectF(0, 0, w, h);
    rt->FillRectangle(full, brush(rt, rgba(0x070A10, 0.86f)));

    float mw = std::min(960.0f, w - 72.0f);
    float mh = std::min(740.0f, h - 64.0f);
    D2D1_RECT_F modal = D2D1::RectF((w - mw) * 0.5f, (h - mh) * 0.5f, (w + mw) * 0.5f, (h + mh) * 0.5f);

    add_hit(collect_hits, full, "mp_backdrop", [this]() { close_motion_player(); });
    add_hit(collect_hits, modal, "mp_modal_eat", []() {});

    draw_rounded_box(rt, modal, 14.0f, rgba(0x131822), theme_.accent_gold, 1.5f);

    // Header
    std::wstring title = EncartaDatabase::cp1252_to_wide(motion_ref_.title.empty() ? motion_ref_.r_id : motion_ref_.title);
    draw_text(rt, title, fmt_h2_.Get(), D2D1::RectF(modal.left + 22, modal.top + 14, modal.right - 290, modal.top + 44), rgba(0xFAF7F0));

    // Codec + 2x Restoration Toggle Badge
    D2D1_RECT_F cbadge = D2D1::RectF(modal.right - 282, modal.top + 14, modal.right - 56, modal.top + 40);
    draw_rounded_box(rt, cbadge, 13.0f, theme_.sidebar_active, theme_.accent_teal, 1.0f);
    std::wstring clbl = motion_is_video_
        ? (remaster_2x_ ? L"Indeo 3.2  \u00B7  2x Restored" : L"Indeo 3.2  \u00B7  1x Original")
        : (remaster_2x_ ? L"Director RMMP  \u00B7  2x Restored" : L"Director RMMP  \u00B7  1x Original");
    draw_text(rt, clbl, fmt_center_.Get(), cbadge, rgba(0xFFFFFF));
    add_hit(collect_hits, cbadge, "mp_toggle_res", [this]() {
        remaster_2x_ = !remaster_2x_;
        render_current_motion_frame();
        InvalidateRect(hwnd_, nullptr, FALSE);
    });

    // Close button
    D2D1_RECT_F cls = D2D1::RectF(modal.right - 46, modal.top + 12, modal.right - 14, modal.top + 42);
    draw_rounded_box(rt, cls, 6.0f, is_hovered("mp_close") ? theme_.accent_crimson : rgba(0x232B3A));
    draw_text(rt, L"\u2715", fmt_center_.Get(), cls, rgba(0xFFFFFF));
    add_hit(collect_hits, cls, "mp_close", [this]() { close_motion_player(); });

    // Video / Animation Viewport Stage
    float footer_h = 166.0f;
    D2D1_RECT_F stage = D2D1::RectF(modal.left + 20, modal.top + 54, modal.right - 20, modal.bottom - footer_h);
    draw_rounded_box(rt, stage, 10.0f, motion_is_video_ ? rgba(0x090C11) : rgba(0xFFFFFF), theme_.border, 1.0f);

    if (motion_bmp_dirty_ && motion_frame_bgra_.valid()) {
        motion_frame_bmp_ = create_d2d_bitmap(rt, motion_frame_bgra_);
        motion_bmp_dirty_ = false;
    }
    if (motion_frame_bmp_) {
        D2D1_SIZE_F bs = motion_frame_bmp_->GetSize();
        float sw = (stage.right - stage.left) - 16.0f;
        float sh = (stage.bottom - stage.top) - 16.0f;
        float s = std::min(sw / std::max(1.0f, bs.width), sh / std::max(1.0f, bs.height));
        float dw = bs.width * s, dh = bs.height * s;
        float ox = stage.left + ((stage.right - stage.left) - dw) * 0.5f;
        float oy = stage.top + ((stage.bottom - stage.top) - dh) * 0.5f;
        rt->DrawBitmap(motion_frame_bmp_.Get(), D2D1::RectF(ox, oy, ox + dw, oy + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    // Transport Controls Bar
    float ty = stage.bottom + 12.0f;
    size_t total_frames = motion_is_video_ ? avi_player_.frame_count() : mmm_player_.frame_count();
    double fps = motion_is_video_ ? avi_player_.fps() : mmm_player_.fps();
    double dur = motion_is_video_ ? avi_player_.duration_seconds() : mmm_player_.duration_seconds();
    bool has_aud = motion_is_video_ ? avi_player_.has_audio() : mmm_player_.has_audio();

    D2D1_RECT_F pp = D2D1::RectF(modal.left + 20, ty, modal.left + 104, ty + 34);
    draw_rounded_box(rt, pp, 7.0f, is_hovered("mp_pp") ? theme_.accent_teal_hover : theme_.accent_teal);
    draw_text(rt, motion_playing_ ? L"\u23F8 Pause" : L"\u25B6 Play", fmt_center_.Get(), pp, rgba(0xFFFFFF));
    add_hit(collect_hits, pp, "mp_pp", [this]() { toggle_motion_play(); });

    D2D1_RECT_F rst = D2D1::RectF(pp.right + 8, ty, pp.right + 50, ty + 34);
    draw_rounded_box(rt, rst, 7.0f, is_hovered("mp_rst") ? theme_.chrome_elevated : rgba(0x1E2633), theme_.border, 1.0f);
    draw_text(rt, L"\u23EE", fmt_center_.Get(), rst, rgba(0xFFFFFF));
    add_hit(collect_hits, rst, "mp_rst", [this]() {
        seek_motion_to(0);
        if (!motion_playing_) toggle_motion_play();
    });

    // Interactive Scrubber Bar
    float sc_l = rst.right + 16.0f;
    float sc_r = modal.right - 210.0f;
    motion_scrubber_rect_ = D2D1::RectF(sc_l, ty + 6, sc_r, ty + 28);
    draw_rounded_box(rt, D2D1::RectF(sc_l, ty + 13, sc_r, ty + 21), 4.0f, rgba(0x283242));
    float frac = (total_frames > 1) ? static_cast<float>(motion_frame_idx_) / static_cast<float>(total_frames - 1) : 0.0f;
    float knob_x = sc_l + (sc_r - sc_l) * std::clamp(frac, 0.0f, 1.0f);
    draw_rounded_box(rt, D2D1::RectF(sc_l, ty + 13, knob_x, ty + 21), 4.0f, theme_.accent_gold);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, ty + 17), 7.5f, 7.5f), brush(rt, rgba(0xFAF7F0)));
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, ty + 17), 7.5f, 7.5f), brush(rt, theme_.accent_gold), 2.0f);
    add_hit(collect_hits, motion_scrubber_rect_, "mp_scrub", [this, sc_l, sc_r, total_frames]() {
        if (total_frames > 1 && sc_r > sc_l) {
            float f = std::clamp((mouse_x_ - sc_l) / (sc_r - sc_l), 0.0f, 1.0f);
            seek_motion_to(static_cast<size_t>(std::lround(f * static_cast<float>(total_frames - 1))));
        }
    });

    // Timecode & Frame Counter
    wchar_t tc[96];
    std::swprintf(tc, 96, L"%s / %s  \u00B7  %zu/%zu (%.0ffps)",
                  format_mmss(motion_elapsed_sec_).c_str(), format_mmss(dur).c_str(),
                  motion_frame_idx_ + 1, total_frames, fps);
    draw_text(rt, tc, fmt_ui_small_.Get(), D2D1::RectF(sc_r + 12, ty + 2, modal.right - 20, ty + 32), rgba(0xCBD5E1));

    // Caption, Credit & Audio Status
    float cy = ty + 44.0f;
    std::wstring cap = EncartaDatabase::cp1252_to_wide(motion_ref_.caption);
    if (cap.empty()) {
        cap = motion_is_video_
            ? L"Authentic 1995 Intel Indeo 3.2 video decoded natively using IR32.DL_ VQ codebooks."
            : L"Authentic 1995 MacroMind Director RIFF RMMP animation decoded natively.";
    }
    draw_text(rt, cap, fmt_caption_.Get(), D2D1::RectF(modal.left + 22, cy, modal.right - 168, modal.bottom - 34), rgba(0xDCE4EF));

    std::wstring footer_meta = has_aud ? L"\U0001F50A Synchronized Audio Track" : L"Silent Motion Sequence";
    if (!motion_ref_.credit.empty()) {
        footer_meta += L"  \u00B7  Credit: " + EncartaDatabase::cp1252_to_wide(motion_ref_.credit);
    }
    draw_text(rt, footer_meta, fmt_ui_small_.Get(),
              D2D1::RectF(modal.left + 22, modal.bottom - 30, modal.right - 168, modal.bottom - 10), theme_.accent_gold);

    if (motion_article_id_ != 0xFFFFFFFFu && (!has_article_ || current_article_.topic_id != motion_article_id_)) {
        D2D1_RECT_F jbtn = D2D1::RectF(modal.right - 154, modal.bottom - 48, modal.right - 20, modal.bottom - 14);
        draw_rounded_box(rt, jbtn, 7.0f, theme_.accent_teal);
        draw_text(rt, L"Open Article", fmt_center_.Get(), jbtn, rgba(0xFFFFFF));
        add_hit(collect_hits, jbtn, "mp_jump_art", [this, tid = motion_article_id_]() {
            close_motion_player();
            navigate_to_article(tid, true);
        });
    }
}

// ============================================================================
// Input Handling & Win32 Message Loop
// ============================================================================

void EncartaApp::on_mouse_move(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;

    // Handle active Timeline drag-panning
    if (timeline_dragging_ && view_mode_ == ViewMode::Timeline && !lightbox_open_ && !motion_open_) {
        float mh = std::max(1.0f, timeline_mural_rect_.bottom - timeline_mural_rect_.top);
        float mscale = mh / static_cast<float>(TimelineEngine::kPanoramaHeight);
        float dx_screen = x - timeline_drag_start_x_;
        if (std::fabs(dx_screen) > 4.0f) timeline_drag_moved_ = true;
        float vis_src_w = (timeline_mural_rect_.right - timeline_mural_rect_.left) / std::max(0.1f, mscale);
        float max_sx = std::max(0.0f, static_cast<float>(TimelineEngine::kPanoramaWidth) - vis_src_w);
        timeline_scroll_x_ = std::clamp(timeline_drag_start_scroll_ - dx_screen / std::max(0.1f, mscale), 0.0f, max_sx);
        SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Reverse scan hit regions (topmost modal/button wins)
    std::string found;
    for (auto it = hit_regions_.rbegin(); it != hit_regions_.rend(); ++it) {
        if (pt_in_rect(x, y, it->rect)) {
            found = it->id;
            break;
        }
    }

    // Check interactive Atlas PLY2 map polygon/city hover
    bool atlas_hover_changed = false;
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Atlas && found.empty() &&
        atlas_map_dst_.right > atlas_map_dst_.left && pt_in_rect(x, y, atlas_map_dst_)) {
        float px = (x - atlas_map_dst_.left) * static_cast<float>(atlas_src_w_) / (atlas_map_dst_.right - atlas_map_dst_.left);
        float py = (y - atlas_map_dst_.top) * static_cast<float>(atlas_src_h_) / (atlas_map_dst_.bottom - atlas_map_dst_.top);
        int hit = -1;
        for (int i = 0; i < static_cast<int>(atlas_hotspots_.size()); ++i) {
            if (atlas_hotspots_[i].geom.hit_test(px, py)) {
                hit = i;
                break;
            }
        }
        if (hit != atlas_hover_hs_) {
            atlas_hover_hs_ = hit;
            atlas_hover_changed = true;
        } else if (hit >= 0) {
            atlas_hover_changed = true; // Keep floating tooltip following mouse smoothly
        }
    } else if (atlas_hover_hs_ != -1) {
        atlas_hover_hs_ = -1;
        atlas_hover_changed = true;
    }

    // Check interactive Timeline TIMESHED.PLY hover
    bool tl_hover_changed = false;
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Timeline && found.empty() &&
        timeline_mural_rect_.right > timeline_mural_rect_.left && pt_in_rect(x, y, timeline_mural_rect_)) {
        float mh = std::max(1.0f, timeline_mural_rect_.bottom - timeline_mural_rect_.top);
        float mscale = mh / static_cast<float>(TimelineEngine::kPanoramaHeight);
        float px = timeline_scroll_x_ + (x - timeline_mural_rect_.left) / std::max(0.1f, mscale);
        float py = (y - timeline_mural_rect_.top) / std::max(0.1f, mscale);
        int hit = db_.timeline().hit_test_hotspot(px, py);
        if (hit != timeline_hover_hs_) {
            timeline_hover_hs_ = hit;
            tl_hover_changed = true;
        } else if (hit >= 0) {
            tl_hover_changed = true;
        }
    } else if (timeline_hover_hs_ != -1) {
        timeline_hover_hs_ = -1;
        tl_hover_changed = true;
    }

    // Check article hyperlink hover via DirectWrite HitTestPoint
    bool on_link = false;
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Article && has_article_ &&
        pt_in_rect(x, y, article_body_viewport_)) {
        float body_pane_w = article_body_viewport_.right - article_body_viewport_.left;
        float margin_x = std::max(28.0f, (body_pane_w - 740.0f) * 0.5f);
        float local_x = x - (article_body_viewport_.left + margin_x);
        float base_y = article_body_viewport_.top + 14.0f - article_scroll_;
        for (const auto& pl : para_layouts_) {
            if (!pl.layout || pl.links.empty()) continue;
            float py = base_y + pl.y_offset;
            if (y >= py && y <= py + pl.height) {
                BOOL trailing = FALSE, inside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                if (SUCCEEDED(pl.layout->HitTestPoint(local_x, y - py, &trailing, &inside, &htm)) && inside) {
                    for (const auto& lk : pl.links) {
                        if (htm.textPosition >= lk.start && htm.textPosition < lk.start + lk.length) {
                            on_link = true;
                            break;
                        }
                    }
                }
                break;
            }
        }
    }

    // Check inline TimelineJump hyperlink hover inside Timeline essay
    if (!on_link && !lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Timeline && has_timeline_essay_ &&
        pt_in_rect(x, y, timeline_essay_rect_)) {
        float local_x = x - timeline_essay_body_x_;
        float base_y = timeline_essay_body_top_ - timeline_essay_scroll_;
        for (const auto& pl : timeline_essay_layouts_) {
            if (!pl.layout || pl.links.empty()) continue;
            float py = base_y + pl.y_offset;
            if (y >= py && y <= py + pl.height) {
                BOOL trailing = FALSE, inside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                if (SUCCEEDED(pl.layout->HitTestPoint(local_x, y - py, &trailing, &inside, &htm)) && inside) {
                    for (const auto& lk : pl.links) {
                        if (htm.textPosition >= lk.start && htm.textPosition < lk.start + lk.length) {
                            on_link = true;
                            break;
                        }
                    }
                }
                break;
            }
        }
    }

    // Check interactive MindMaze Castle Chamber hotspot hover (Doors, Characters, Paintings)
    bool mm_hover_changed = false;
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::MindMaze &&
        mm_phase_ == MindMazePhase::Exploring && found.empty() &&
        mm_stage_dst_.right > mm_stage_dst_.left && pt_in_rect(x, y, mm_stage_dst_)) {
        float px = (x - mm_stage_dst_.left) * static_cast<float>(MindMazeEngine::kRoomWidth) / (mm_stage_dst_.right - mm_stage_dst_.left);
        float py = (y - mm_stage_dst_.top) * static_cast<float>(MindMazeEngine::kRoomHeight) / (mm_stage_dst_.bottom - mm_stage_dst_.top);
        int hit = -1;
        // Reverse scan so characters/paintings in foreground win over wall doors
        for (int i = static_cast<int>(mm_room_hotspots_.size()) - 1; i >= 0; --i) {
            const auto& hs = mm_room_hotspots_[i];
            if (px >= hs.x1 && px <= hs.x2 && py >= hs.y1 && py <= hs.y2) {
                hit = i;
                break;
            }
        }
        if (hit != mm_hover_hotspot_) {
            mm_hover_hotspot_ = hit;
            mm_hover_changed = true;
        } else if (hit >= 0) {
            mm_hover_changed = true;
        }
    } else if (mm_hover_hotspot_ != -1) {
        mm_hover_hotspot_ = -1;
        mm_hover_changed = true;
    }

    bool m5_hand = false, m5_ibeam = false;
    bool m5_hover_changed = m5_on_mouse_move(x, y, m5_hand, m5_ibeam);

    hover_is_link_ = on_link;
    if (found != hovered_id_ || atlas_hover_changed || tl_hover_changed || mm_hover_changed || m5_hover_changed) {
        hovered_id_ = found;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    bool is_ibeam = m5_ibeam || (found == "pin_search_box" || found == "atlas_search_box" || found == "dict_search_box" || found == "diet_search_box");
    bool hand = m5_hand || on_link || (atlas_hover_hs_ >= 0) || (timeline_hover_hs_ >= 0) || (mm_hover_hotspot_ >= 0) ||
                (!found.empty() && found != "lb_modal_eat" && found != "mp_modal_eat" && found != "mm_q_eat" && !is_ibeam);
    SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : (is_ibeam ? IDC_IBEAM : IDC_ARROW)));
}

void EncartaApp::on_lbutton_down(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;
    // 1. Check hit regions (topmost first)
    for (auto it = hit_regions_.rbegin(); it != hit_regions_.rend(); ++it) {
        if (pt_in_rect(x, y, it->rect)) {
            if (it->id != "pin_search_box") search_focused_ = false;
            if (it->id != "atlas_search_box") atlas_search_focused_ = false;
            if (it->id != "dict_search_box") dict_search_focused_ = false;
            if (it->id != "diet_search_box") diet_search_focused_ = false;
            auto cb = it->on_click;
            if (cb) cb();
            return;
        }
    }
    search_focused_ = false;
    atlas_search_focused_ = false;
    dict_search_focused_ = false;
    diet_search_focused_ = false;

    if (!lightbox_open_ && !motion_open_ && m5_on_lbutton_down(x, y)) return;

    // 2. Interactive Atlas PLY2 click (Zoom into region OR select place!)
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Atlas &&
        atlas_map_dst_.right > atlas_map_dst_.left && pt_in_rect(x, y, atlas_map_dst_)) {
        float px = (x - atlas_map_dst_.left) * static_cast<float>(atlas_src_w_) / (atlas_map_dst_.right - atlas_map_dst_.left);
        float py = (y - atlas_map_dst_.top) * static_cast<float>(atlas_src_h_) / (atlas_map_dst_.bottom - atlas_map_dst_.top);
        for (int i = 0; i < static_cast<int>(atlas_hotspots_.size()); ++i) {
            if (atlas_hotspots_[i].geom.hit_test(px, py)) {
                play_ui_click();
                const auto& hs = atlas_hotspots_[i];
                if (hs.zoom_map_idx > 0 && hs.zoom_map_idx != atlas_map_idx_) {
                    atlas_select_map(hs.zoom_map_idx);
                } else {
                    atlas_selected_hs_ = i;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return;
            }
        }
    }

    // 3. Interactive Timeline scrubber click OR mural drag-pan / click!
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Timeline) {
        if (pt_in_rect(x, y, timeline_scrubber_rect_)) {
            float frac = std::clamp((x - timeline_scrubber_rect_.left) /
                                    std::max(1.0f, timeline_scrubber_rect_.right - timeline_scrubber_rect_.left), 0.0f, 1.0f);
            float mh = std::max(1.0f, timeline_mural_rect_.bottom - timeline_mural_rect_.top);
            float mscale = mh / static_cast<float>(TimelineEngine::kPanoramaHeight);
            float vis_src_w = (timeline_mural_rect_.right - timeline_mural_rect_.left) / std::max(0.1f, mscale);
            float max_sx = std::max(0.0f, static_cast<float>(TimelineEngine::kPanoramaWidth) - vis_src_w);
            timeline_scroll_x_ = std::clamp(frac * TimelineEngine::kPanoramaWidth - vis_src_w * 0.5f, 0.0f, max_sx);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (pt_in_rect(x, y, timeline_mural_rect_)) {
            timeline_dragging_ = true;
            timeline_drag_moved_ = false;
            timeline_drag_start_x_ = x;
            timeline_drag_start_scroll_ = timeline_scroll_x_;
            SetCapture(hwnd_);
            return;
        }
        // Check inline TimelineJump hyperlink clicks inside Timeline essay!
        if (has_timeline_essay_ && pt_in_rect(x, y, timeline_essay_rect_)) {
            float local_x = x - timeline_essay_body_x_;
            float base_y = timeline_essay_body_top_ - timeline_essay_scroll_;
            for (const auto& pl : timeline_essay_layouts_) {
                if (!pl.layout || pl.links.empty()) continue;
                float py = base_y + pl.y_offset;
                if (y >= py && y <= py + pl.height) {
                    BOOL trailing = FALSE, inside = FALSE;
                    DWRITE_HIT_TEST_METRICS htm{};
                    if (SUCCEEDED(pl.layout->HitTestPoint(local_x, y - py, &trailing, &inside, &htm)) && inside) {
                        for (const auto& lk : pl.links) {
                            if (htm.textPosition >= lk.start && htm.textPosition < lk.start + lk.length) {
                                play_ui_click();
                                navigate_to_article(lk.target_topic_id, true);
                                return;
                            }
                        }
                    }
                    break;
                }
            }
        }
    }

    // 3B. Interactive MindMaze Castle Chamber click (Doors, Characters, Wall Paintings!)
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::MindMaze &&
        mm_phase_ == MindMazePhase::Exploring &&
        mm_stage_dst_.right > mm_stage_dst_.left && pt_in_rect(x, y, mm_stage_dst_)) {
        float px = (x - mm_stage_dst_.left) * static_cast<float>(MindMazeEngine::kRoomWidth) / (mm_stage_dst_.right - mm_stage_dst_.left);
        float py = (y - mm_stage_dst_.top) * static_cast<float>(MindMazeEngine::kRoomHeight) / (mm_stage_dst_.bottom - mm_stage_dst_.top);
        for (int i = static_cast<int>(mm_room_hotspots_.size()) - 1; i >= 0; --i) {
            const auto& hs = mm_room_hotspots_[i];
            if (px >= hs.x1 && px <= hs.x2 && py >= hs.y1 && py <= hs.y2) {
                switch (hs.kind) {
                    case MindMazeHotspotKind::DoorNorth: mm_try_move(0, -1, false); return;
                    case MindMazeHotspotKind::DoorSouth: mm_try_move(0,  1, false); return;
                    case MindMazeHotspotKind::DoorEast:  mm_try_move(1,  0, false); return;
                    case MindMazeHotspotKind::DoorWest:  mm_try_move(-1, 0, false); return;
                    case MindMazeHotspotKind::DoorTower: mm_try_move(0, -1, true);  return;
                    case MindMazeHotspotKind::Character: {
                        play_ui_click();
                        auto& r = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];
                        if (hs.param >= 0 && hs.param < static_cast<int>(db_.mindmaze().characters().size())) {
                            const auto& ch = db_.mindmaze().characters()[hs.param];
                            if (!ch.dialogues.empty()) {
                                mm_dialogue_open_ = true;
                                mm_dialogue_speaker_ = ch.name;
                                mm_dialogue_text_ = ch.dialogues[r.dialogue_idx % ch.dialogues.size()];
                                r.dialogue_idx = (r.dialogue_idx + 1) % static_cast<int>(ch.dialogues.size());
                                InvalidateRect(hwnd_, nullptr, FALSE);
                            }
                        }
                        return;
                    }
                    case MindMazeHotspotKind::Painting: {
                        play_ui_click();
                        mm_painting_cat_override_ = hs.param;
                        mm_dialogue_open_ = true;
                        mm_dialogue_speaker_ = "Castle Gallery Painting";
                        mm_dialogue_text_ = std::string("You admire the medieval painting of ") +
                            MindMazeEngine::category_name(hs.param) +
                            ". Your next locked door riddle will test this subject!";
                        InvalidateRect(hwnd_, nullptr, FALSE);
                        return;
                    }
                }
            }
        }
    }

    // 4. Check article inline hyperlink click!
    if (!lightbox_open_ && !motion_open_ && view_mode_ == ViewMode::Article && has_article_ &&
        pt_in_rect(x, y, article_body_viewport_)) {
        float body_pane_w = article_body_viewport_.right - article_body_viewport_.left;
        float margin_x = std::max(28.0f, (body_pane_w - 740.0f) * 0.5f);
        float local_x = x - (article_body_viewport_.left + margin_x);
        float base_y = article_body_viewport_.top + 14.0f - article_scroll_;
        for (const auto& pl : para_layouts_) {
            if (!pl.layout || pl.links.empty()) continue;
            float py = base_y + pl.y_offset;
            if (y >= py && y <= py + pl.height) {
                BOOL trailing = FALSE, inside = FALSE;
                DWRITE_HIT_TEST_METRICS htm{};
                if (SUCCEEDED(pl.layout->HitTestPoint(local_x, y - py, &trailing, &inside, &htm)) && inside) {
                    for (const auto& lk : pl.links) {
                        if (htm.textPosition >= lk.start && htm.textPosition < lk.start + lk.length) {
                            play_ui_click();
                            navigate_to_article(lk.target_topic_id, true);
                            return;
                        }
                    }
                }
                break;
            }
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::on_lbutton_up(float x, float y) {
    if (m5_on_lbutton_up(x, y)) return;
    if (!timeline_dragging_) return;
    timeline_dragging_ = false;
    ReleaseCapture();

    // If user clicked (without dragging) on a TIMESHED.PLY hotspot, select & open its essay!
    if (!timeline_drag_moved_ && view_mode_ == ViewMode::Timeline && pt_in_rect(x, y, timeline_mural_rect_)) {
        float mh = std::max(1.0f, timeline_mural_rect_.bottom - timeline_mural_rect_.top);
        float mscale = mh / static_cast<float>(TimelineEngine::kPanoramaHeight);
        float px = timeline_scroll_x_ + (x - timeline_mural_rect_.left) / std::max(0.1f, mscale);
        float py = (y - timeline_mural_rect_.top) / std::max(0.1f, mscale);
        int hit = db_.timeline().hit_test_hotspot(px, py);
        if (hit >= 0) {
            play_ui_click();
            timeline_select_hotspot(hit, false);
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::on_mouse_wheel(float x, float y, int delta) {
    if (lightbox_open_ || motion_open_) return;
    float step = -(delta / 120.0f) * 68.0f;

    if (sidebar_open_ && dip_w_ >= 860.0f && x < kSidebarW && y > kRibbonH) {
        sidebar_scroll_ = std::max(0.0f, sidebar_scroll_ + step);
    } else if (view_mode_ == ViewMode::Article) {
        float main_x = (sidebar_open_ && dip_w_ >= 860.0f) ? kSidebarW : 0.0f;
        float main_w = dip_w_ - main_x;
        if (main_w >= 780.0f && x > dip_w_ - kRailW) {
            rail_scroll_ = std::max(0.0f, rail_scroll_ + step);
        } else {
            article_scroll_ = std::max(0.0f, article_scroll_ + step);
        }
    } else if (view_mode_ == ViewMode::Gallery) {
        gallery_scroll_ = std::max(0.0f, gallery_scroll_ + step);
    } else if (view_mode_ == ViewMode::Atlas) {
        if (pt_in_rect(x, y, atlas_left_rect_)) {
            atlas_search_scroll_ = std::max(0.0f, atlas_search_scroll_ + step);
        } else if (pt_in_rect(x, y, atlas_right_rect_)) {
            atlas_places_scroll_ = std::max(0.0f, atlas_places_scroll_ + step);
        }
    } else if (view_mode_ == ViewMode::Timeline) {
        if (pt_in_rect(x, y, timeline_mural_rect_) || y < timeline_events_rect_.top) {
            timeline_scroll_x_ = std::max(0.0f, timeline_scroll_x_ + step * 3.8f);
        } else if (pt_in_rect(x, y, timeline_events_rect_)) {
            timeline_events_scroll_ = std::max(0.0f, timeline_events_scroll_ + step);
        } else if (pt_in_rect(x, y, timeline_essay_rect_)) {
            timeline_essay_scroll_ = std::max(0.0f, timeline_essay_scroll_ + step);
        }
    } else if (view_mode_ == ViewMode::Anatomy) {
        anatomy_plate_scroll_ = std::max(0.0f, anatomy_plate_scroll_ + step);
    } else if (view_mode_ == ViewMode::Highlights) {
        hilite_strip_scroll_ = std::max(0.0f, hilite_strip_scroll_ + step * 1.6f);
    } else if (m5_on_mouse_wheel(x, y, step)) {
        // handled in Milestone 5 views
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::on_char(wchar_t ch) {
    if (m5_on_char(ch)) return;
    if (atlas_search_focused_) {
        if (ch == L'\b') {
            if (!atlas_search_text_.empty()) {
                atlas_search_text_.pop_back();
                atlas_refresh_search();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        } else if (ch == L'\r') {
            if (!atlas_search_results_.empty()) {
                play_ui_click();
                size_t fi = atlas_search_results_[0];
                const auto& feat = db_.atlas().features()[fi];
                if (feat.map_idx > 0) atlas_select_map(feat.map_idx, static_cast<int>(fi));
            }
        } else if (ch >= 32 && ch != 127) {
            atlas_search_text_.push_back(ch);
            atlas_refresh_search();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    if (!search_focused_) return;
    if (ch == L'\b') {
        if (!search_text_.empty()) {
            search_text_.pop_back();
            refresh_pinpointer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    } else if (ch == L'\r') {
        if (!pinpointer_results_.empty()) {
            play_ui_click();
            navigate_to_article(pinpointer_results_[0], true);
        }
    } else if (ch >= 32 && ch != 127) {
        search_text_.push_back(ch);
        refresh_pinpointer();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void EncartaApp::on_keydown(WPARAM vk) {
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

    if (vk == VK_ESCAPE) {
        if (motion_open_) { close_motion_player(); return; }
        if (lightbox_open_) { close_lightbox(); return; }
        if (search_focused_ || atlas_search_focused_ || dict_search_focused_ || diet_search_focused_) {
            search_focused_ = false;
            atlas_search_focused_ = false;
            dict_search_focused_ = false;
            diet_search_focused_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
    if (m5_on_keydown(vk)) return;
    if (motion_open_) {
        if (vk == VK_SPACE) { toggle_motion_play(); return; }
        if (vk == VK_LEFT && motion_frame_idx_ > 0) { seek_motion_to(motion_frame_idx_ - 1); return; }
        if (vk == VK_RIGHT) { seek_motion_to(motion_frame_idx_ + 1); return; }
        return;
    }
    if (ctrl && vk == 'F') {
        if (view_mode_ == ViewMode::Atlas) {
            atlas_search_focused_ = true;
            search_focused_ = false;
        } else {
            sidebar_open_ = true;
            search_focused_ = true;
            atlas_search_focused_ = false;
        }
        caret_visible_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (alt && vk == VK_LEFT)  { navigate_back(); return; }
    if (alt && vk == VK_RIGHT) { navigate_forward(); return; }

    // Arrow keys spin the 3D Globe on Atlas Level-1 maps!
    if (!search_focused_ && !atlas_search_focused_ && view_mode_ == ViewMode::Atlas && db_.atlas().is_open()) {
        if (const AtlasMap* cm = db_.atlas().get_map(atlas_map_idx_)) {
            if (cm->level == 1) {
                if (vk == VK_UP && cm->compass_n > 0)    { play_ui_click(); atlas_select_map(cm->compass_n); return; }
                if (vk == VK_DOWN && cm->compass_s > 0)  { play_ui_click(); atlas_select_map(cm->compass_s); return; }
                if (vk == VK_LEFT && cm->compass_w > 0)  { play_ui_click(); atlas_select_map(cm->compass_w); return; }
                if (vk == VK_RIGHT && cm->compass_e > 0) { play_ui_click(); atlas_select_map(cm->compass_e); return; }
            } else if (vk == VK_BACK && cm->parent_idx > 0) {
                play_ui_click();
                atlas_select_map(cm->parent_idx);
                return;
            }
        }
    }

    // Arrow keys smoothly pan the 15,840-pixel Timeline panorama!
    if (!search_focused_ && !atlas_search_focused_ && view_mode_ == ViewMode::Timeline) {
        if (vk == VK_LEFT)  { timeline_scroll_x_ = std::max(0.0f, timeline_scroll_x_ - 360.0f); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (vk == VK_RIGHT) { timeline_scroll_x_ += 360.0f; InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (vk == VK_PRIOR) { timeline_scroll_x_ = std::max(0.0f, timeline_scroll_x_ - 900.0f); InvalidateRect(hwnd_, nullptr, FALSE); return; }
        if (vk == VK_NEXT)  { timeline_scroll_x_ += 900.0f; InvalidateRect(hwnd_, nullptr, FALSE); return; }
    }

    // MindMaze keyboard controls (Arrows/WASD move through castle doors; 1-4 answer trivia!)
    if (!search_focused_ && !atlas_search_focused_ && view_mode_ == ViewMode::MindMaze) {
        if (mm_phase_ == MindMazePhase::Exploring) {
            const auto& r = mm_grid_[mm_room_y_ * MindMazeEngine::kGridSize + mm_room_x_];
            if (vk == VK_UP || vk == 'W')    { mm_try_move(0, -1, r.is_tower); return; }
            if (vk == VK_DOWN || vk == 'S')  { mm_try_move(0,  1, false); return; }
            if (vk == VK_LEFT || vk == 'A')  { mm_try_move(-1, 0, false); return; }
            if (vk == VK_RIGHT || vk == 'D') { mm_try_move(1,  0, false); return; }
            if (vk == 'M')                   { mm_strike_match(); return; }
        } else if (mm_phase_ == MindMazePhase::Question) {
            if (!mm_q_solved_ && !mm_q_failed_out_) {
                if (vk == '1' || vk == 'A') { mm_submit_answer(0); return; }
                if (vk == '2' || vk == 'B') { mm_submit_answer(1); return; }
                if (vk == '3' || vk == 'C') { mm_submit_answer(2); return; }
                if (vk == '4' || vk == 'D') { mm_submit_answer(3); return; }
            } else if (vk == VK_RETURN || vk == VK_SPACE) {
                mm_finish_question_and_move();
                return;
            }
        }
    }

    if (!search_focused_ && view_mode_ == ViewMode::Highlights && !hilite_indices_.empty()) {
        if (vk == VK_LEFT) {
            hilite_selected_pos_ = (hilite_selected_pos_ == 0) ? (hilite_indices_.size() - 1) : (hilite_selected_pos_ - 1);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        if (vk == VK_RIGHT) {
            hilite_selected_pos_ = (hilite_selected_pos_ + 1) % hilite_indices_.size();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    if (!search_focused_ && view_mode_ == ViewMode::Article) {
        if (vk == VK_NEXT)  { article_scroll_ += 340.0f; InvalidateRect(hwnd_, nullptr, FALSE); }
        if (vk == VK_PRIOR) { article_scroll_ = std::max(0.0f, article_scroll_ - 340.0f); InvalidateRect(hwnd_, nullptr, FALSE); }
        if (vk == VK_HOME)  { article_scroll_ = 0.0f; InvalidateRect(hwnd_, nullptr, FALSE); }
    }
}

LRESULT CALLBACK EncartaApp::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    EncartaApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<EncartaApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<EncartaApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_msg(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT EncartaApp::handle_msg(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            paint();
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SIZE: {
            UINT w = LOWORD(lp);
            UINT h = HIWORD(lp);
            if (hwnd_rt_ && w > 0 && h > 0) {
                hwnd_rt_->Resize(D2D1::SizeU(w, h));
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_DPICHANGED: {
            dpi_ = static_cast<float>(HIWORD(wp));
            auto* prc = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (hwnd_rt_) hwnd_rt_->SetDpi(dpi_, dpi_);
            last_body_width_ = 0.0f;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            on_mouse_move(x, y);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            on_lbutton_down(x, y);
            return 0;
        }
        case WM_LBUTTONUP: {
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            on_lbutton_up(x, y);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            on_mouse_wheel(pt.x * 96.0f / dpi_, pt.y * 96.0f / dpi_, GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        }
        case WM_CHAR:
            on_char(static_cast<wchar_t>(wp));
            return 0;
        case WM_KEYDOWN:
            on_keydown(wp);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_APP_MEDIA_READY:
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            if (wp == kTimerMotion) {
                if (motion_open_ && motion_playing_) tick_motion_player();
                if (!motion_open_ && !lightbox_open_ && view_mode_ == ViewMode::InterActivities &&
                    ia_app_ == InteractApp::Orbit && orb_running_) {
                    ia_orbit_tick();
                }
            } else if (wp == kTimerAudio) {
                mm_tick_timer();
                if (audio_.is_playing()) InvalidateRect(hwnd_, nullptr, FALSE);
            } else if (wp == kTimerCaret && (search_focused_ || atlas_search_focused_ || dict_search_focused_ || diet_search_focused_)) {
                caret_visible_ = !caret_visible_;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerAudio);
            KillTimer(hwnd_, kTimerCaret);
            KillTimer(hwnd_, kTimerMotion);
            audio_.stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace encarta::ui
