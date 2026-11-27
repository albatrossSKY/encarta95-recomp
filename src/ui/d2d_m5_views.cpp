#include "ui/d2d_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace encarta::ui {

namespace {

std::wstring u8_to_w(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return EncartaDatabase::cp1252_to_wide(s);
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string w_to_u8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

bool in_rect(float x, float y, D2D1_RECT_F r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

// Smooth Mandelbrot escape-time color palettes (BGRA premultiplied)
void mandelbrot_color(int iter, int max_iter, int palette, uint8_t& b, uint8_t& g, uint8_t& r) {
    if (iter >= max_iter) { r = 8; g = 11; b = 18; return; }
    double t = static_cast<double>(iter) / static_cast<double>(max_iter);
    double s = std::pow(t, 0.55);
    if (palette == 0) { // Cobalt & Antique Gold
        r = static_cast<uint8_t>(std::clamp(9.0 * (1 - s) * s * s * s * 255.0 + s * 235.0, 0.0, 255.0));
        g = static_cast<uint8_t>(std::clamp(15.0 * (1 - s) * (1 - s) * s * s * 255.0 + s * 175.0, 0.0, 255.0));
        b = static_cast<uint8_t>(std::clamp(8.5 * (1 - s) * (1 - s) * (1 - s) * s * 255.0 + 38.0, 0.0, 255.0));
    } else if (palette == 1) { // Emerald & Fire
        r = static_cast<uint8_t>(std::clamp(255.0 * std::sin(s * 3.14159 * 1.4), 0.0, 255.0));
        g = static_cast<uint8_t>(std::clamp(230.0 * std::pow(s, 0.7), 0.0, 255.0));
        b = static_cast<uint8_t>(std::clamp(180.0 * (1.0 - s) * std::sin(s * 5.0 + 0.4), 0.0, 255.0));
    } else if (palette == 2) { // Obsidian Brass
        r = static_cast<uint8_t>(std::clamp(20.0 + 235.0 * s, 0.0, 255.0));
        g = static_cast<uint8_t>(std::clamp(25.0 + 185.0 * s * s, 0.0, 255.0));
        b = static_cast<uint8_t>(std::clamp(40.0 + 90.0 * (1.0 - s), 0.0, 255.0));
    } else { // Classic 1995 Art Matrix Neon
        double a = s * 12.566;
        r = static_cast<uint8_t>(127.5 + 127.5 * std::sin(a));
        g = static_cast<uint8_t>(127.5 + 127.5 * std::sin(a + 2.094));
        b = static_cast<uint8_t>(127.5 + 127.5 * std::sin(a + 4.188));
    }
}

void draw_recursive_tree(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br,
                         float x, float y, float len, float dir_rad,
                         float angle_rad, float ratio, float asym_rad, int depth, int max_depth, int hue) {
    if (depth <= 0 || len < 1.8f) return;
    float nx = x + std::cos(dir_rad) * len;
    float ny = y + std::sin(dir_rad) * len;
    float t = 1.0f - static_cast<float>(depth) / static_cast<float>(std::max(1, max_depth));
    // Blend from warm bark brown at trunk to emerald/gold/crimson canopy at tips!
    D2D1_COLOR_F col;
    if (depth <= 2) {
        col = (hue == 1) ? rgba(0xDFAD52, 0.92f)
            : (hue == 2) ? rgba(0xE0607E, 0.90f)
                         : rgba(0x28B89A, 0.92f);
    } else {
        col = D2D1::ColorF(0.38f + 0.14f * (1.0f - t), 0.28f + 0.34f * t, 0.18f + 0.14f * t, 0.95f);
    }
    br->SetColor(col);
    float stroke = std::max(1.0f, static_cast<float>(depth) * 1.15f);
    rt->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(nx, ny), br, stroke);

    draw_recursive_tree(rt, br, nx, ny, len * ratio, dir_rad - angle_rad + asym_rad, angle_rad, ratio, asym_rad, depth - 1, max_depth, hue);
    draw_recursive_tree(rt, br, nx, ny, len * ratio, dir_rad + angle_rad + asym_rad, angle_rad, ratio, asym_rad, depth - 1, max_depth, hue);
}

} // namespace

// ============================================================================
// Milestone 5 Controllers: Dictionary/Thesaurus + All 8 InterActivities
// ============================================================================

void EncartaApp::dict_lookup(const std::string& word, DictBook book) {
    dict_book_ = book;
    dict_query_ = u8_to_w(word);
    dict_body_scroll_ = 0.0f;

    auto& dict = db_.dictionary();
    if (!dict.is_available()) return;

    DictEntry ent;
    std::vector<DictHeadword> near_list;
    if (dict.lookup_word(book, word, ent, &near_list) && ent.valid) {
        dict_entry_ = std::move(ent);
        dict_nearby_ = std::move(near_list);
        std::string hw = word;
        if (!hw.empty()) {
            dict_history_.erase(std::remove(dict_history_.begin(), dict_history_.end(), hw), dict_history_.end());
            dict_history_.insert(dict_history_.begin(), hw);
            if (dict_history_.size() > 14) dict_history_.resize(14);
        }
    } else {
        dict_entry_ = {};
        dict_entry_.book = book;
        dict_entry_.headword = word;
        dict_entry_.plain_text = "No entry found for \"" + word + "\". Try another spelling or switch between Dictionary and Thesaurus.";
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::ia_open_app(InteractApp app) {
    ia_app_ = app;
    auto& ia = db_.interactivities();
    if (!ia.is_open()) return;

    switch (app) {
        case InteractApp::Orbit:
            ia.ensure_orbit();
            if (orb_trail_.empty()) ia_orbit_reset(0);
            break;
        case InteractApp::Languages:
            ia.ensure_languages();
            if (lang_sel_ >= static_cast<int>(ia.languages().size())) lang_sel_ = 0;
            break;
        case InteractApp::EllisIsland:
            ia.ensure_ellis();
            break;
        case InteractApp::WorldMusic:
            ia.ensure_world_music();
            if (wmusic_sel_ >= static_cast<int>(ia.music_instruments().size())) wmusic_sel_ = 0;
            break;
        case InteractApp::PopClim:
            ia.ensure_popclim();
            if (popclim_sel_a_ >= static_cast<int>(ia.pop_regions().size())) popclim_sel_a_ = 0;
            if (popclim_sel_b_ >= static_cast<int>(ia.pop_regions().size())) popclim_sel_b_ = -1;
            break;
        case InteractApp::Diet:
            ia.ensure_diet();
            if (diet_filtered_.empty()) ia_diet_refresh_filter();
            if (diet_meals_.empty() && ia.diet_foods().size() > 200) {
                // Pre-populate a realistic sample breakfast + lunch so the RDA chart is immediately informative!
                auto add_like = [&](const char* sub, float srv) {
                    std::string low = EncartaDatabase::to_lower_ascii(sub);
                    for (const auto& f : ia.diet_foods()) {
                        if (f.name_lower.find(low) != std::string::npos) {
                            diet_meals_.push_back({f.id, srv});
                            return;
                        }
                    }
                };
                add_like("100% bran cereal", 1.0f);
                add_like("milk, lowfat", 1.0f);
                add_like("banana, red", 1.0f);
                add_like("chicken", 1.0f);
                add_like("broccoli, raw", 1.0f);
                add_like("orange juice", 1.0f);
            }
            break;
        case InteractApp::CountryFactBox:
            ia.ensure_country_factbox();
            if (cfact_sel_ >= static_cast<int>(ia.countries().size())) cfact_sel_ = 0;
            cfact_plate_idx_ = 0; // Plate 1 = Nation's own Flag & Header Banner!
            break;
        case InteractApp::Fractals:
            ia.ensure_fractals();
            if (frac_trees_.empty()) ia_fractals_preset(0);
            frac_mand_dirty_ = true;
            break;
        case InteractApp::Hub:
            break;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::ia_orbit_reset(int preset) {
    orb_trail_.clear();
    orb_status_ = 0;
    orb_running_ = true;
    // Gravitational constant GM = 1000.0 in Earth-centered simulation units (Earth radius = 34)
    if (preset == 0) { // Authentic Encarta '95 Elliptical Orbit
        orb_mx_ = 0.0; orb_my_ = -148.0; orb_vx_ = 2.18; orb_vy_ = 0.0;
    } else if (preset == 1) { // Near-Circular Orbit (v = sqrt(1000/135) ≈ 2.72)
        orb_mx_ = 0.0; orb_my_ = -135.0; orb_vx_ = 2.72; orb_vy_ = 0.0;
    } else if (preset == 2) { // High-Eccentricity Comet Orbit
        orb_mx_ = 0.0; orb_my_ = -162.0; orb_vx_ = 1.65; orb_vy_ = 0.0;
    } else { // Hyperbolic Escape Trajectory (v > sqrt(2*1000/125) ≈ 4.0)
        orb_mx_ = -75.0; orb_my_ = -110.0; orb_vx_ = 4.15; orb_vy_ = 0.45;
    }
    // Pre-integrate 35 subtle trail steps when capturing a static frame or resetting? Keep crisp live initial trail!
    for (int i = 0; i < 42; ++i) ia_orbit_tick();
}

void EncartaApp::ia_orbit_tick() {
    if (orb_status_ != 0) return;
    constexpr double kGM = 1000.0;
    constexpr double kEarthR = 34.0;
    constexpr double kEscapeR = 480.0;
    constexpr double dt = 0.45;

    // 4th-Order Runge-Kutta (RK4) Newtonian Gravity Integrator!
    auto accel = [&](double x, double y, double& ax, double& ay) {
        double r2 = x * x + y * y;
        double r = std::sqrt(std::max(1.0, r2));
        double f = -kGM / (r2 * r);
        ax = f * x;
        ay = f * y;
    };

    for (int sub = 0; sub < 2; ++sub) {
        double ax1, ay1, ax2, ay2, ax3, ay3, ax4, ay4;
        accel(orb_mx_, orb_my_, ax1, ay1);
        double x2 = orb_mx_ + 0.5 * dt * orb_vx_, y2 = orb_my_ + 0.5 * dt * orb_vy_;
        double vx2 = orb_vx_ + 0.5 * dt * ax1,    vy2 = orb_vy_ + 0.5 * dt * ay1;
        accel(x2, y2, ax2, ay2);
        double x3 = orb_mx_ + 0.5 * dt * vx2,     y3 = orb_my_ + 0.5 * dt * vy2;
        double vx3 = orb_vx_ + 0.5 * dt * ax2,    vy3 = orb_vy_ + 0.5 * dt * ay2;
        accel(x3, y3, ax3, ay3);
        double x4 = orb_mx_ + dt * vx3,           y4 = orb_my_ + dt * vy3;
        double vx4 = orb_vx_ + dt * ax3,          vy4 = orb_vy_ + dt * ay3;
        accel(x4, y4, ax4, ay4);

        orb_mx_ += (dt / 6.0) * (orb_vx_ + 2.0 * vx2 + 2.0 * vx3 + vx4);
        orb_my_ += (dt / 6.0) * (orb_vy_ + 2.0 * vy2 + 2.0 * vy3 + vy4);
        orb_vx_ += (dt / 6.0) * (ax1 + 2.0 * ax2 + 2.0 * ax3 + ax4);
        orb_vy_ += (dt / 6.0) * (ay1 + 2.0 * ay2 + 2.0 * ay3 + ay4);

        double r = std::sqrt(orb_mx_ * orb_mx_ + orb_my_ * orb_my_);
        if (r <= kEarthR) { orb_status_ = 1; orb_running_ = false; break; }
        if (r >= kEscapeR) { orb_status_ = 2; orb_running_ = false; break; }
    }

    orb_trail_.push_back({static_cast<float>(orb_mx_), static_cast<float>(orb_my_)});
    if (orb_trail_.size() > 260) orb_trail_.erase(orb_trail_.begin());
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void EncartaApp::ia_diet_refresh_filter() {
    diet_filtered_.clear();
    diet_food_scroll_ = 0.0f;
    const auto& ia = db_.interactivities();
    if (diet_cat_sel_ < 0 || diet_cat_sel_ >= static_cast<int>(ia.diet_categories().size())) return;
    std::string q = EncartaDatabase::to_lower_ascii(w_to_u8(diet_search_));
    const auto& idxs = ia.diet_categories()[diet_cat_sel_].food_indices;
    const auto& foods = ia.diet_foods();
    for (uint32_t fi : idxs) {
        if (fi >= foods.size()) continue;
        if (q.empty() || foods[fi].name_lower.find(q) != std::string::npos) {
            diet_filtered_.push_back(fi);
            if (diet_filtered_.size() >= 600) break;
        }
    }
}

void EncartaApp::ia_mandelbrot_rebuild() {
    constexpr int W = 520;
    constexpr int H = 360;
    frac_mand_img_.width = W;
    frac_mand_img_.height = H;
    frac_mand_img_.pixels.resize(static_cast<size_t>(W) * H * 4);

    int max_iter = std::min(320, 96 + static_cast<int>(std::max(0.0, -std::log2(frac_scale_)) * 24.0));
    double aspect = static_cast<double>(W) / static_cast<double>(H);
    double dx = (frac_scale_ * 2.0 * aspect) / static_cast<double>(W);
    double dy = (frac_scale_ * 2.0) / static_cast<double>(H);
    double x0 = frac_cx_ - frac_scale_ * aspect;
    double y0 = frac_cy_ - frac_scale_;

    for (int py = 0; py < H; ++py) {
        double ci = y0 + py * dy;
        uint8_t* row = frac_mand_img_.pixels.data() + static_cast<size_t>(py) * W * 4;
        for (int px = 0; px < W; ++px) {
            double cr = x0 + px * dx;
            double zr = 0.0, zi = 0.0;
            int it = 0;
            while (zr * zr + zi * zi <= 4.0 && it < max_iter) {
                double nr = zr * zr - zi * zi + cr;
                zi = 2.0 * zr * zi + ci;
                zr = nr;
                ++it;
            }
            uint8_t b, g, r;
            mandelbrot_color(it, max_iter, frac_palette_, b, g, r);
            row[px * 4 + 0] = b;
            row[px * 4 + 1] = g;
            row[px * 4 + 2] = r;
            row[px * 4 + 3] = 255;
        }
    }
    frac_mand_bmp_.Reset();
    frac_mand_dirty_ = false;
}

void EncartaApp::ia_fractals_preset(int preset) {
    frac_trees_.clear();
    if (preset == 0) { // Golden Grove
        frac_trees_.push_back({0.50f, 0.92f, 96.0f, 26.0f, 0.72f,  0.0f, 9, 0});
        frac_trees_.push_back({0.22f, 0.92f, 68.0f, 22.0f, 0.70f, -4.0f, 8, 1});
        frac_trees_.push_back({0.78f, 0.92f, 72.0f, 30.0f, 0.71f,  5.0f, 8, 2});
        frac_tree_angle_ = 26.0f; frac_tree_ratio_ = 0.72f; frac_tree_asym_ = 0.0f; frac_tree_depth_ = 9;
    } else if (preset == 1) { // Wind-Swept Willow
        frac_trees_.push_back({0.46f, 0.92f, 102.0f, 34.0f, 0.75f, 10.0f, 9, 0});
        frac_tree_angle_ = 34.0f; frac_tree_ratio_ = 0.75f; frac_tree_asym_ = 10.0f; frac_tree_depth_ = 9;
    } else if (preset == 2) { // Symmetry Crown
        frac_trees_.push_back({0.50f, 0.92f, 105.0f, 42.0f, 0.68f, 0.0f, 10, 1});
        frac_tree_angle_ = 42.0f; frac_tree_ratio_ = 0.68f; frac_tree_asym_ = 0.0f; frac_tree_depth_ = 10;
    } else { // Blossom Bonsai
        frac_trees_.push_back({0.50f, 0.92f, 84.0f, 19.0f, 0.77f, -6.0f, 9, 2});
        frac_tree_angle_ = 19.0f; frac_tree_ratio_ = 0.77f; frac_tree_asym_ = -6.0f; frac_tree_depth_ = 9;
    }
}

// ============================================================================
// VIEW: AMERICAN HERITAGE DICTIONARY & ROGET'S II THESAURUS
// ============================================================================

void EncartaApp::render_dictionary_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, theme_.page_bg));
    auto& dict = db_.dictionary();
    if (!dict.is_available()) {
        draw_text(rt, L"American Heritage Dictionary files (ENCYC95/DICT/) were not found on this disc.",
                  fmt_h2_.Get(), D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), theme_.text_secondary);
        return;
    }
    if (!dict_entry_.valid && dict_entry_.plain_text.empty()) {
        dict_lookup(w_to_u8(dict_query_), dict_book_);
    }

    float pad = 18.0f;
    float left_w = std::min(310.0f, std::max(250.0f, w * 0.28f));
    D2D1_RECT_F lcard = D2D1::RectF(x + pad, y + pad, x + pad + left_w, y + h - pad);
    D2D1_RECT_F rcard = D2D1::RectF(lcard.right + 16.0f, y + pad, x + w - pad, y + h - pad);

    draw_rounded_box(rt, lcard, 12.0f, theme_.card_bg, theme_.card_border, 1.0f);
    draw_rounded_box(rt, rcard, 12.0f, theme_.card_bg, theme_.accent_gold, 1.2f);

    // --- Left Column: Book Toggle + Word Search + Quick Words + History ---
    float lx = lcard.left + 14.0f, ly = lcard.top + 14.0f, lw = (lcard.right - lcard.left) - 28.0f;
    draw_text(rt, L"REFERENCE ENGINE  \u00B7  1995 EDITION", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 18), theme_.accent_gold);
    ly += 22.0f;

    // Book Switcher: Dictionary vs Thesaurus
    float bw2 = (lw - 6.0f) * 0.5f;
    auto book_tab = [&](const std::string& id, const wchar_t* lbl, D2D1_RECT_F r, DictBook bk) {
        bool on = (dict_book_ == bk);
        draw_rounded_box(rt, r, 7.0f, on ? theme_.accent_teal : (is_hovered(id) ? theme_.sidebar_hover : theme_.page_bg),
                         on ? theme_.accent_teal : theme_.card_border, 1.0f);
        draw_text(rt, lbl, fmt_center_.Get(), r, on ? rgba(0xFFFFFF) : theme_.text_primary);
        add_hit(collect_hits, r, id, [this, bk]() {
            play_ui_click();
            dict_lookup(w_to_u8(dict_query_), bk);
        });
    };
    book_tab("dict_bk_d", L"\U0001F4D6 Dictionary", D2D1::RectF(lx, ly, lx + bw2, ly + 32), DictBook::Dictionary);
    book_tab("dict_bk_t", L"\U0001F4DA Thesaurus",  D2D1::RectF(lx + bw2 + 6, ly, lx + lw, ly + 32), DictBook::Thesaurus);
    ly += 42.0f;

    // Word Lookup Input Box + Go Button
    D2D1_RECT_F sbox = D2D1::RectF(lx, ly, lx + lw - 66.0f, ly + 36.0f);
    draw_rounded_box(rt, sbox, 8.0f, dark_reading_ ? rgba(0x0E131B) : rgba(0xFFFFFF),
                     dict_search_focused_ ? theme_.accent_teal : theme_.card_border, dict_search_focused_ ? 1.8f : 1.0f);
    std::wstring disp_q = dict_query_.empty() ? L"Type any English word..." : (dict_query_ + ((dict_search_focused_ && caret_visible_) ? L"|" : L""));
    draw_text(rt, disp_q, fmt_ui_.Get(), D2D1::RectF(sbox.left + 10, sbox.top, sbox.right - 8, sbox.bottom),
              dict_query_.empty() ? theme_.text_secondary : theme_.text_primary);
    add_hit(collect_hits, sbox, "dict_search_box", [this]() {
        dict_search_focused_ = true;
        search_focused_ = false;
        atlas_search_focused_ = false;
        caret_visible_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    });

    D2D1_RECT_F gobtn = D2D1::RectF(sbox.right + 6.0f, ly, lx + lw, ly + 36.0f);
    draw_rounded_box(rt, gobtn, 8.0f, is_hovered("dict_go") ? theme_.accent_teal_hover : theme_.accent_teal);
    draw_text(rt, L"Look Up", fmt_center_.Get(), gobtn, rgba(0xFFFFFF));
    add_hit(collect_hits, gobtn, "dict_go", [this]() {
        play_ui_click();
        dict_lookup(w_to_u8(dict_query_), dict_book_);
    });
    ly += 48.0f;

    // Featured Explorer Words
    draw_text(rt, L"FEATURED WORDS", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 18), theme_.accent_teal);
    ly += 22.0f;
    const char* samples[] = {
        "encyclopedia", "science", "knowledge", "astronomy", "fractal", "symphony",
        "democracy", "gravity", "renaissance", "evolution", "algorithm", "create"
    };
    float sx_p = lx;
    for (int i = 0; i < 12; ++i) {
        std::wstring sw = u8_to_w(samples[i]);
        float pw = std::max(64.0f, static_cast<float>(sw.size()) * 7.4f + 16.0f);
        if (sx_p + pw > lx + lw) { sx_p = lx; ly += 30.0f; }
        D2D1_RECT_F pr = D2D1::RectF(sx_p, ly, sx_p + pw, ly + 25.0f);
        std::string pid = "dict_smp_" + std::to_string(i);
        bool cur = (EncartaDatabase::to_lower_ascii(w_to_u8(dict_query_)) == samples[i]);
        draw_rounded_box(rt, pr, 12.0f, cur ? theme_.accent_gold : (is_hovered(pid) ? theme_.accent_teal : theme_.page_bg),
                         cur ? theme_.accent_gold : theme_.card_border, 1.0f);
        draw_text(rt, sw, fmt_center_.Get(), pr, cur ? rgba(0x11151C) : (is_hovered(pid) ? rgba(0xFFFFFF) : theme_.text_primary));
        add_hit(collect_hits, pr, pid, [this, word = std::string(samples[i])]() {
            play_ui_click();
            dict_lookup(word, dict_book_);
        });
        sx_p = pr.right + 6.0f;
    }
    ly += 42.0f;

    // Recent Lookup History
    if (!dict_history_.empty() && ly + 40.0f < lcard.bottom - 14.0f) {
        draw_text(rt, L"RECENT LOOKUPS", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw, ly + 18), theme_.accent_gold);
        ly += 22.0f;
        for (size_t i = 0; i < dict_history_.size() && ly + 26.0f < lcard.bottom - 12.0f; ++i) {
            D2D1_RECT_F hr = D2D1::RectF(lx, ly, lx + lw, ly + 26.0f);
            std::string hid = "dict_hist_" + std::to_string(i);
            if (is_hovered(hid)) draw_rounded_box(rt, hr, 5.0f, theme_.page_bg);
            draw_text(rt, L"\u2022  " + u8_to_w(dict_history_[i]), fmt_ui_.Get(), D2D1::RectF(hr.left + 6, hr.top, hr.right - 6, hr.bottom), theme_.text_primary);
            add_hit(collect_hits, hr, hid, [this, w_s = dict_history_[i]]() {
                play_ui_click();
                dict_lookup(w_s, dict_book_);
            });
            ly += 27.0f;
        }
    }

    // --- Right Column: Rich Formatted American Heritage Dictionary / Roget's II Entry ---
    float rx = rcard.left + 26.0f, ry = rcard.top + 20.0f, rw = (rcard.right - rcard.left) - 52.0f;
    draw_text(rt, dict_book_ == DictBook::Dictionary
                  ? L"THE AMERICAN HERITAGE DICTIONARY, 3RD EDITION  \u00B7  REN3O410.DAT"
                  : L"ROGET'S II: THE NEW THESAURUS  \u00B7  RENTF330.DAT",
              fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw - 170.0f, ry + 18), theme_.accent_gold);

    // Jump straight to Encyclopedia Article button!
    D2D1_RECT_F jbtn = D2D1::RectF(rcard.right - 186.0f, ry - 4.0f, rcard.right - 22.0f, ry + 26.0f);
    draw_rounded_box(rt, jbtn, 7.0f, is_hovered("dict_jump_enc") ? theme_.accent_teal_hover : theme_.accent_teal);
    draw_text(rt, L"Search in Encarta \u2192", fmt_center_.Get(), jbtn, rgba(0xFFFFFF));
    add_hit(collect_hits, jbtn, "dict_jump_enc", [this]() {
        play_ui_click();
        std::string q = w_to_u8(dict_query_);
        uint32_t tid = db_.find_article_by_title(q);
        if (tid != 0xFFFFFFFFu) {
            navigate_to_article(tid, true);
        } else {
            search_text_ = dict_query_;
            refresh_pinpointer();
            sidebar_open_ = true;
            if (!pinpointer_results_.empty()) navigate_to_article(pinpointer_results_[0], true);
            else { view_mode_ = ViewMode::Home; InvalidateRect(hwnd_, nullptr, FALSE); }
        }
    });
    ry += 24.0f;

    std::wstring hw_title = dict_entry_.headword.empty() ? dict_query_ : u8_to_w(dict_entry_.headword);
    draw_text(rt, hw_title, fmt_title_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 42), theme_.text_heading);
    ry += 46.0f;
    rt->DrawLine(D2D1::Point2F(rx, ry), D2D1::Point2F(rx + rw, ry), brush(rt, theme_.accent_gold), 1.4f);
    ry += 14.0f;

    // Scrollable Rich Entry Body
    dict_body_rect_ = D2D1::RectF(rx, ry, rx + rw, rcard.bottom - 16.0f);
    rt->PushAxisAlignedClip(dict_body_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
    float cy = ry - dict_body_scroll_;

    if (dict_entry_.valid && !dict_entry_.spans.empty()) {
        // Group spans into paragraphs separated by `new_line`, applying rich DirectWrite bold/italic/color ranges!
        struct StyledRange { uint32_t st, len; uint8_t style; bool is_pron, is_head; };
        std::vector<std::pair<std::wstring, std::vector<StyledRange>>> paras;
        std::wstring cur_p;
        std::vector<StyledRange> cur_r;
        for (const auto& sp : dict_entry_.spans) {
            if (sp.new_line && !cur_p.empty()) {
                paras.push_back({std::move(cur_p), std::move(cur_r)});
                cur_p.clear(); cur_r.clear();
            }
            uint32_t st = static_cast<uint32_t>(cur_p.size());
            cur_p += sp.text;
            uint32_t ln = static_cast<uint32_t>(cur_p.size()) - st;
            if (ln > 0) cur_r.push_back({st, ln, sp.style, sp.is_pronunciation, sp.is_headword});
        }
        if (!cur_p.empty()) paras.push_back({std::move(cur_p), std::move(cur_r)});

        ComPtr<ID2D1SolidColorBrush> br_pron, br_head;
        rt->CreateSolidColorBrush(theme_.accent_teal, br_pron.GetAddressOf());
        rt->CreateSolidColorBrush(theme_.text_heading, br_head.GetAddressOf());

        for (const auto& [ptxt, ranges] : paras) {
            ComPtr<IDWriteTextLayout> lay;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(ptxt.c_str(), static_cast<UINT32>(ptxt.size()),
                                                            fmt_body_.Get(), rw - 8.0f, 4000.0f, lay.GetAddressOf()))) {
                lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.42f, 1.08f);
                for (const auto& r : ranges) {
                    DWRITE_TEXT_RANGE tr{r.st, r.len};
                    if (r.is_head || (r.style & 1)) lay->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, tr);
                    if (r.style & 2)                lay->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, tr);
                    if (r.is_pron && br_pron)       lay->SetDrawingEffect(br_pron.Get(), tr);
                    else if (r.is_head && br_head)  lay->SetDrawingEffect(br_head.Get(), tr);
                }
                DWRITE_TEXT_METRICS tm{};
                lay->GetMetrics(&tm);
                if (cy + tm.height > dict_body_rect_.top && cy < dict_body_rect_.bottom) {
                    rt->DrawTextLayout(D2D1::Point2F(rx, cy), lay.Get(), brush(rt, theme_.text_primary));
                }
                cy += tm.height + 10.0f;
            }
        }

        // Clickable Synonym Chips (in Thesaurus mode — click to Define or Cross-reference!)
        if (!dict_entry_.synonyms.empty()) {
            cy += 8.0f;
            draw_text(rt, L"CLICK ANY SYNONYM TO DEFINE IN DICTIONARY", fmt_ui_small_.Get(),
                      D2D1::RectF(rx, cy, rx + rw, cy + 18), theme_.accent_gold);
            cy += 24.0f;
            float cx_s = rx;
            for (size_t i = 0; i < dict_entry_.synonyms.size(); ++i) {
                std::wstring sw = u8_to_w(dict_entry_.synonyms[i]);
                float pw = std::max(72.0f, static_cast<float>(sw.size()) * 7.6f + 22.0f);
                if (cx_s + pw > rx + rw) { cx_s = rx; cy += 34.0f; }
                D2D1_RECT_F sr = D2D1::RectF(cx_s, cy, cx_s + pw, cy + 28.0f);
                std::string sid = "dict_syn_" + std::to_string(i);
                draw_rounded_box(rt, sr, 14.0f, is_hovered(sid) ? theme_.accent_teal : theme_.page_bg, theme_.accent_teal, 1.0f);
                draw_text(rt, sw, fmt_center_.Get(), sr, is_hovered(sid) ? rgba(0xFFFFFF) : theme_.text_link);
                if (sr.bottom > dict_body_rect_.top && sr.top < dict_body_rect_.bottom) {
                    D2D1_RECT_F hr = D2D1::RectF(sr.left, std::max(dict_body_rect_.top, sr.top), sr.right, std::min(dict_body_rect_.bottom, sr.bottom));
                    add_hit(collect_hits, hr, sid, [this, word = dict_entry_.synonyms[i]]() {
                        play_ui_click();
                        dict_lookup(word, DictBook::Dictionary);
                    });
                }
                cx_s = sr.right + 8.0f;
            }
            cy += 42.0f;
        }
    } else {
        draw_text(rt, u8_to_w(dict_entry_.plain_text), fmt_body_.Get(),
                  D2D1::RectF(rx, cy, rx + rw, cy + 120.0f), theme_.text_secondary);
    }

    float max_sc = std::max(0.0f, (cy + dict_body_scroll_) - dict_body_rect_.bottom + 24.0f);
    dict_body_scroll_ = std::clamp(dict_body_scroll_, 0.0f, max_sc);
    rt->PopAxisAlignedClip();
}

// ============================================================================
// VIEW: INTERACTIVITIES STUDIO (HUB + ALL 8 AUTHENTIC 1995 LABS!)
// ============================================================================

void EncartaApp::render_interactivities_view(ID2D1RenderTarget* rt, float x, float y, float w, float h, bool collect_hits) {
    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), brush(rt, rgba(0x0E131C)));
    auto& ia = db_.interactivities();
    if (!ia.is_open()) {
        draw_text(rt, L"Encarta '95 InterActivities (ENCYC95/MM/INTERACT/) were not found on this disc.",
                  fmt_h2_.Get(), D2D1::RectF(x + 32, y + 32, x + w - 32, y + 80), rgba(0xB8C4D4));
        return;
    }

    int scale = remaster_2x_ ? 2 : 1;
    auto get_bmp = [&](const std::string& key, std::function<bool(ImageBGRA&)> loader) -> ComPtr<ID2D1Bitmap> {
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

    // --- Top InterActivities Studio Bar (Instant Switcher across Hub + all 8 Labs!) ---
    float pad = 14.0f;
    float bar_h = 42.0f;
    D2D1_RECT_F sbar = D2D1::RectF(x + pad, y + 10.0f, x + w - pad, y + 10.0f + bar_h);
    draw_rounded_box(rt, sbar, 10.0f, rgba(0x151D2B), rgba(0x2B3950), 1.0f);

    struct TabDef { InteractApp app; const wchar_t* lbl; float tw; };
    const TabDef tabs[9] = {
        {InteractApp::Hub,            L"\u2726 Studio Hub",  92.0f},
        {InteractApp::Orbit,          L"Orbit",              58.0f},
        {InteractApp::Languages,      L"Languages",          84.0f},
        {InteractApp::EllisIsland,    L"Ellis Island",       88.0f},
        {InteractApp::WorldMusic,     L"World Music",        90.0f},
        {InteractApp::PopClim,        L"Pop & Climate",     100.0f},
        {InteractApp::Diet,           L"Nutrition",          76.0f},
        {InteractApp::CountryFactBox, L"Country Facts",     100.0f},
        {InteractApp::Fractals,       L"Fractals",           72.0f}
    };
    float tx = sbar.left + 8.0f;
    for (int i = 0; i < 9; ++i) {
        if (tx + tabs[i].tw > sbar.right - 8.0f) break;
        bool on = (ia_app_ == tabs[i].app);
        D2D1_RECT_F tr = D2D1::RectF(tx, sbar.top + 6.0f, tx + tabs[i].tw, sbar.bottom - 6.0f);
        std::string tid = "ia_tab_" + std::to_string(i);
        draw_rounded_box(rt, tr, 7.0f,
                         on ? (i == 0 ? theme_.accent_gold : theme_.accent_teal)
                            : (is_hovered(tid) ? rgba(0x232F43) : rgba(0x1B2433)),
                         on ? rgba(0, 0) : rgba(0x2E3D54), 1.0f);
        draw_text(rt, tabs[i].lbl, fmt_center_.Get(), tr, on ? (i == 0 ? rgba(0x11151C) : rgba(0xFFFFFF)) : rgba(0xD5DFEC));
        add_hit(collect_hits, tr, tid, [this, ap = tabs[i].app]() {
            play_ui_click();
            ia_open_app(ap);
        });
        tx = tr.right + 5.0f;
    }

    float vy = sbar.bottom + 12.0f;
    float vh = std::max(260.0f, (y + h) - vy - 14.0f);
    float vx = x + pad;
    float vw = w - pad * 2.0f;

    // ========================================================================
    // 0. INTERACTIVITIES STUDIO HUB (4x2 Museum Gallery of All 8 Labs!)
    // ========================================================================
    if (ia_app_ == InteractApp::Hub) {
        draw_text(rt, L"ENCARTA '95 INTERACTIVITIES STUDIO  \u00B7  ALL 8 AUTHENTIC INTERACTIVE LABS",
                  fmt_ui_small_.Get(), D2D1::RectF(vx + 4, vy, vx + vw, vy + 20), theme_.accent_gold);
        draw_text(rt, L"Explore Science, Culture, Music, Geography & Mathematics",
                  fmt_h1_.Get(), D2D1::RectF(vx + 4, vy + 22, vx + vw, vy + 54), rgba(0xFAF7F0));

        struct CardDef { InteractApp app; const wchar_t* title; const wchar_t* badge; const wchar_t* desc; uint32_t col; };
        const CardDef cards[8] = {
            {InteractApp::Orbit,          L"Orbital Simulation",     L"ORBIT.EXE \u00B7 RK4 Physics",
             L"Launch and aim the Moon around Earth! Drag starting position & velocity vector to discover circular, elliptical & escape orbits.", 0x3B82F6},
            {InteractApp::Languages,      L"World Languages",        L"60 Languages \u00B7 1,079 Voices",
             L"Hear 18 authentic spoken phrases in 60 languages from Albanian to Zulu with native-script phrase cards & side-by-side comparison.", 0x14B8A6},
            {InteractApp::EllisIsland,    L"Ellis Island Explorer",  L"23 Origins \u00B7 7 Oral Histories",
             L"Explore interactive Ellis Island immigration maps, historic portraits, and authentic 1995 spoken oral-history interviews.", 0xD97706},
            {InteractApp::WorldMusic,     L"World Music",            L"20 Instruments \u00B7 Map Game",
             L"Listen to solo & ensemble music from 20 global traditions on an interactive world map, or test your ear in the Listening Game!", 0xF43F5E},
            {InteractApp::PopClim,        L"Population & Climate",   L"63 Regions \u00B7 ~125 Cities",
             L"Compare 170 years of US & Canadian census growth (1820\u20131991) and city temperature, rainfall, snow & humidity charts.", 0x06B6D4},
            {InteractApp::Diet,           L"Nutrition & Diet Lab",   L"3,237 USDA Foods \u00B7 NRC RDA",
             L"Build daily meals from 3,237 USDA foods across 10 groups, analyze 25 nutrients against 1989 NRC RDAs & read nutrient essays.", 0x22C55E},
            {InteractApp::CountryFactBox, L"Country Fact Boxes",     L"40 Nations \u00B7 240 Essays",
             L"Inspect 40 world nations with 1:1 POEM fractal photographs, flags, maps, 6 Fact Box sections & side-by-side comparison.", 0xEAB308},
            {InteractApp::Fractals,       L"Exploring Fractals",     L"Mandelbrot \u00B7 Fractal Trees",
             L"Zoom infinitely into the Mandelbrot set in real time, browse 13 Art Matrix & fern plates, and grow recursive fractal trees!", 0xA855F7}
        };

        float gy0 = vy + 68.0f;
        float gh_avail = std::max(280.0f, vh - 76.0f);
        int cols = (vw >= 920.0f) ? 4 : 2;
        int rows = 8 / cols;
        float gap = 14.0f;
        float cw = (vw - gap * (cols - 1)) / static_cast<float>(cols);
        float ch = std::min(275.0f, (gh_avail - gap * (rows - 1)) / static_cast<float>(rows));

        for (int i = 0; i < 8; ++i) {
            int c = i % cols, r = i / cols;
            D2D1_RECT_F cr = D2D1::RectF(vx + c * (cw + gap), gy0 + r * (ch + gap),
                                         vx + c * (cw + gap) + cw, gy0 + r * (ch + gap) + ch);
            std::string cid = "ia_hub_" + std::to_string(i);
            bool hov = is_hovered(cid);
            D2D1_COLOR_F acc = rgba(cards[i].col);
            draw_rounded_box(rt, cr, 12.0f, hov ? rgba(0x1C2739) : rgba(0x141C29), hov ? acc : rgba(0x2B394F), hov ? 1.8f : 1.0f);
            // Top accent strip
            draw_rounded_box(rt, D2D1::RectF(cr.left + 14, cr.top + 14, cr.right - 14, cr.top + 18), 2.0f, acc);

            draw_text(rt, cards[i].badge, fmt_ui_small_.Get(), D2D1::RectF(cr.left + 16, cr.top + 28, cr.right - 16, cr.top + 46), acc);
            draw_text(rt, cards[i].title, fmt_h2_.Get(), D2D1::RectF(cr.left + 16, cr.top + 50, cr.right - 16, cr.top + 80), rgba(0xFAF7F0));
            draw_text(rt, cards[i].desc, fmt_caption_.Get(), D2D1::RectF(cr.left + 16, cr.top + 86, cr.right - 16, cr.bottom - 48), rgba(0xB4C2D6));

            D2D1_RECT_F lbtn = D2D1::RectF(cr.left + 16, cr.bottom - 40, cr.right - 16, cr.bottom - 14);
            draw_rounded_box(rt, lbtn, 7.0f, hov ? acc : rgba(0x1E293B), acc, 1.0f);
            draw_text(rt, L"Launch InterActivity  \u2192", fmt_center_.Get(), lbtn, hov ? rgba(0x0E131C) : rgba(0xE8EEF8));
            add_hit(collect_hits, cr, cid, [this, ap = cards[i].app]() {
                play_ui_click();
                ia_open_app(ap);
            });
        }
        return;
    }

    // ========================================================================
    // 1. ORBITAL SIMULATION (ORBIT.EXE + Live RK4 Gravity Physics)
    // ========================================================================
    if (ia_app_ == InteractApp::Orbit) {
        ia.ensure_orbit();
        float side_w = 326.0f;
        D2D1_RECT_F stage = D2D1::RectF(vx, vy, vx + vw - side_w - 14.0f, vy + vh);
        D2D1_RECT_F panel = D2D1::RectF(stage.right + 14.0f, vy, vx + vw, vy + vh);
        draw_rounded_box(rt, stage, 12.0f, rgba(0x090D16), theme_.accent_gold, 1.2f);
        draw_rounded_box(rt, panel, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);

        ComPtr<ID2D1Bitmap> bg = get_bmp("ia_orb_bg:" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_orbit_backdrop(out, remaster_2x_);
        });
        float sw = (stage.right - stage.left) - 24.0f, sh = (stage.bottom - stage.top) - 62.0f;
        float sc = std::min(sw / 592.0f, sh / 384.0f);
        float dw = 592.0f * sc, dh = 384.0f * sc;
        float ox = stage.left + ((stage.right - stage.left) - dw) * 0.5f;
        float oy = stage.top + 14.0f + (sh - dh) * 0.5f;
        orb_stage_dst_ = D2D1::RectF(ox, oy, ox + dw, oy + dh);

        if (bg) {
            rt->DrawBitmap(bg.Get(), orb_stage_dst_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        rt->DrawRectangle(orb_stage_dst_, brush(rt, rgba(0x3B82F6, 0.55f)), 1.4f);

        // Earth center sits at center of 592x384 space stage
        float ecx = ox + dw * 0.5f;
        float ecy = oy + dh * 0.5f;
        float mscale = dh / 384.0f;

        // Draw Earth glowing halo & sphere right over the backdrop center
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ecx, ecy), 36.0f * mscale, 36.0f * mscale), brush(rt, rgba(0x38BDF8, 0.20f)));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ecx, ecy), 28.0f * mscale, 28.0f * mscale), brush(rt, rgba(0x1D6FA5)));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(ecx, ecy), 28.0f * mscale, 28.0f * mscale), brush(rt, rgba(0x7DD3FC, 0.85f)), 1.6f);

        // Draw Orbital Trail (fading sapphire -> antique gold!)
        rt->PushAxisAlignedClip(orb_stage_dst_, D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t i = 1; i < orb_trail_.size(); ++i) {
            float alpha = 0.15f + 0.85f * (static_cast<float>(i) / static_cast<float>(orb_trail_.size()));
            D2D1_POINT_2F p1 = D2D1::Point2F(ecx + orb_trail_[i - 1].first * mscale, ecy + orb_trail_[i - 1].second * mscale);
            D2D1_POINT_2F p2 = D2D1::Point2F(ecx + orb_trail_[i].first * mscale,     ecy + orb_trail_[i].second * mscale);
            rt->DrawLine(p1, p2, brush(rt, rgba(0xDFAD52, alpha)), 2.2f);
        }

        // Draw Moon & Interactive Velocity Vector Arrow!
        float mpx = ecx + static_cast<float>(orb_mx_) * mscale;
        float mpy = ecy + static_cast<float>(orb_my_) * mscale;
        float vtip_x = mpx + static_cast<float>(orb_vx_) * 24.0f * mscale;
        float vtip_y = mpy + static_cast<float>(orb_vy_) * 24.0f * mscale;
        rt->DrawLine(D2D1::Point2F(mpx, mpy), D2D1::Point2F(vtip_x, vtip_y), brush(rt, rgba(0x2DD4BF)), 2.4f);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(vtip_x, vtip_y), 5.0f, 5.0f), brush(rt, rgba(0x2DD4BF)));

        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mpx, mpy), 11.0f * mscale, 11.0f * mscale), brush(rt, rgba(0xE2E8F0)));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(mpx, mpy), 11.0f * mscale, 11.0f * mscale), brush(rt, theme_.accent_gold), 1.6f);
        rt->PopAxisAlignedClip();

        // Bottom hint strip
        const wchar_t* st_msg = (orb_status_ == 1) ? L"IMPACT! The Moon collided with Earth — click Reset or drag Moon to relaunch."
                              : (orb_status_ == 2) ? L"ESCAPE VELOCITY ACHIEVED! The Moon escaped Earth's gravity on a hyperbolic trajectory!"
                              : L"Drag the Moon to reposition, or drag the teal velocity tip to aim speed & direction!";
        draw_text(rt, st_msg, fmt_caption_.Get(),
                  D2D1::RectF(stage.left + 16, stage.bottom - 38, stage.right - 16, stage.bottom - 10),
                  orb_status_ == 1 ? rgba(0xF87171) : (orb_status_ == 2 ? theme_.accent_gold : rgba(0xA4B3C7)));

        // Right Control & Telemetry Panel
        float px = panel.left + 14.0f, py = panel.top + 14.0f, pw = (panel.right - panel.left) - 28.0f;
        draw_text(rt, L"ORBITAL SIMULATION  \u00B7  ORBIT.EXE", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_gold);
        py += 24.0f;

        // Play / Pause + Reset buttons
        float hb = (pw - 8.0f) * 0.5f;
        D2D1_RECT_F bplay = D2D1::RectF(px, py, px + hb, py + 34);
        draw_rounded_box(rt, bplay, 7.0f, orb_running_ ? theme_.accent_gold : theme_.accent_teal);
        draw_text(rt, orb_running_ ? L"\u23F8 Pause" : L"\u25B6 Launch", fmt_center_.Get(), bplay,
                  orb_running_ ? rgba(0x11151C) : rgba(0xFFFFFF));
        add_hit(collect_hits, bplay, "orb_play", [this]() {
            play_ui_click();
            if (orb_status_ != 0) ia_orbit_reset(0);
            else orb_running_ = !orb_running_;
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        D2D1_RECT_F brst = D2D1::RectF(px + hb + 8, py, px + pw, py + 34);
        draw_rounded_box(rt, brst, 7.0f, is_hovered("orb_rst") ? rgba(0x283549) : rgba(0x1D2636), rgba(0x394B66), 1.0f);
        draw_text(rt, L"\u21BB Reset", fmt_center_.Get(), brst, rgba(0xE2EBF6));
        add_hit(collect_hits, brst, "orb_rst", [this]() { play_ui_click(); ia_orbit_reset(0); });
        py += 44.0f;

        // 4 Orbital Presets
        draw_text(rt, L"ORBIT PRESETS", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 16), theme_.accent_teal);
        py += 20.0f;
        const wchar_t* plbls[4] = { L"Elliptical", L"Circular", L"High Comet", L"Hyperbolic Escape" };
        for (int i = 0; i < 4; ++i) {
            int col = i % 2, row = i / 2;
            D2D1_RECT_F pr = D2D1::RectF(px + col * (hb + 8), py + row * 32, px + col * (hb + 8) + hb, py + row * 32 + 27);
            std::string pid = "orb_pre_" + std::to_string(i);
            draw_rounded_box(rt, pr, 6.0f, is_hovered(pid) ? theme_.accent_teal : rgba(0x1C2535), rgba(0x31415A), 1.0f);
            draw_text(rt, plbls[i], fmt_center_.Get(), pr, rgba(0xE8EEF8));
            add_hit(collect_hits, pr, pid, [this, i]() { play_ui_click(); ia_orbit_reset(i); });
        }
        py += 74.0f;

        // Live Orbital Physics Telemetry
        double r = std::sqrt(orb_mx_ * orb_mx_ + orb_my_ * orb_my_);
        double v = std::sqrt(orb_vx_ * orb_vx_ + orb_vy_ * orb_vy_);
        double v_esc = std::sqrt(2000.0 / std::max(1.0, r));
        double energy = 0.5 * v * v - 1000.0 / std::max(1.0, r);
        D2D1_RECT_F tbox = D2D1::RectF(px, py, px + pw, py + 94);
        draw_rounded_box(rt, tbox, 8.0f, rgba(0x0E141E), rgba(0x2D3C53), 1.0f);
        wchar_t tbuf[256];
        std::swprintf(tbuf, 256,
                      L"Distance:   %.1f units\nSpeed:      %.2f  (Escape: %.2f)\nOrbit Type: %s\nStatus:     %s",
                      r, v, v_esc, energy >= 0.0 ? L"Hyperbolic (Open)" : L"Elliptical (Bound)",
                      orb_status_ == 1 ? L"Collision" : (orb_status_ == 2 ? L"Escaped" : L"Stable Motion"));
        draw_text(rt, tbuf, fmt_caption_.Get(), D2D1::RectF(tbox.left + 12, tbox.top + 8, tbox.right - 10, tbox.bottom - 6), rgba(0xD8E3F2));
        py += 106.0f;

        // Authentic ORBIT.EXE Tabs: Instructions / Challenges / Caveats
        const wchar_t* itabs[3] = { L"Guide", L"Challenges", L"Caveats" };
        float tw3 = (pw - 8.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            D2D1_RECT_F tr = D2D1::RectF(px + i * (tw3 + 4), py, px + i * (tw3 + 4) + tw3, py + 26);
            bool on = (orb_info_tab_ == i);
            draw_rounded_box(rt, tr, 6.0f, on ? theme_.accent_gold : rgba(0x1B2434));
            draw_text(rt, itabs[i], fmt_center_.Get(), tr, on ? rgba(0x11151C) : rgba(0xC9D5E6));
            add_hit(collect_hits, tr, "orb_it_" + std::to_string(i), [this, i]() { orb_info_tab_ = i; InvalidateRect(hwnd_, nullptr, FALSE); });
        }
        py += 34.0f;
        const std::string& body = (orb_info_tab_ == 0) ? ia.orbit().instructions
                                : (orb_info_tab_ == 1) ? ia.orbit().challenges : ia.orbit().caveats;
        draw_text(rt, EncartaDatabase::cp1252_to_wide(body), fmt_caption_.Get(),
                  D2D1::RectF(px, py, px + pw, panel.bottom - 12), rgba(0xB8C6D9));
        return;
    }

    // ========================================================================
    // 2. WORLD LANGUAGES (LANG.EXE + LANGBAG.M12 — 60 Languages × 18 Voices)
    // ========================================================================
    if (ia_app_ == InteractApp::Languages) {
        ia.ensure_languages();
        const auto& langs = ia.languages();
        if (langs.empty()) return;
        lang_sel_ = std::clamp(lang_sel_, 0, static_cast<int>(langs.size()) - 1);

        float lw = 232.0f;
        D2D1_RECT_F lcard = D2D1::RectF(vx, vy, vx + lw, vy + vh);
        D2D1_RECT_F rcard = D2D1::RectF(lcard.right + 14.0f, vy, vx + vw, vy + vh);
        lang_list_rect_ = lcard;
        draw_rounded_box(rt, lcard, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_teal, 1.1f);

        // Left: 60 World Languages Scroll List
        draw_text(rt, L"60 WORLD LANGUAGES", fmt_ui_small_.Get(), D2D1::RectF(lcard.left + 12, lcard.top + 10, lcard.right - 12, lcard.top + 28), theme_.accent_gold);
        float ly0 = lcard.top + 34.0f, lh = lcard.bottom - ly0 - 8.0f;
        const float row_h = 27.0f;
        lang_list_scroll_ = std::clamp(lang_list_scroll_, 0.0f, std::max(0.0f, langs.size() * row_h - lh + 6.0f));
        rt->PushAxisAlignedClip(D2D1::RectF(lcard.left + 4, ly0, lcard.right - 4, lcard.bottom - 6), D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t i = 0; i < langs.size(); ++i) {
            float ry = ly0 + i * row_h - lang_list_scroll_;
            if (ry + row_h < ly0 || ry > lcard.bottom) continue;
            D2D1_RECT_F rr = D2D1::RectF(lcard.left + 8, ry + 1, lcard.right - 8, ry + row_h - 1);
            bool sel = (static_cast<int>(i) == lang_sel_);
            bool cmp = (static_cast<int>(i) == lang_compare_sel_);
            std::string id = "ia_lg_" + std::to_string(i);
            draw_rounded_box(rt, rr, 6.0f, sel ? theme_.accent_teal : (cmp ? rgba(0x3B2E1A) : (is_hovered(id) ? rgba(0x222D40) : rgba(0, 0))),
                             cmp ? theme_.accent_gold : rgba(0, 0), 1.0f);
            draw_text(rt, EncartaDatabase::cp1252_to_wide(langs[i].display_name), sel ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                      D2D1::RectF(rr.left + 8, rr.top, rr.right - 6, rr.bottom), sel ? rgba(0xFFFFFF) : rgba(0xD5DFEC));
            if (rr.bottom > ly0 && rr.top < lcard.bottom - 6) {
                add_hit(collect_hits, D2D1::RectF(rr.left, std::max(ly0, rr.top), rr.right, std::min(lcard.bottom - 6, rr.bottom)), id, [this, i]() {
                    play_ui_click();
                    lang_sel_ = static_cast<int>(i);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
            }
        }
        rt->PopAxisAlignedClip();

        // Right: Native Script .DI$ Phrase Card + 18 Spoken Phrase Buttons!
        const auto& wl = langs[lang_sel_];
        float rx = rcard.left + 18.0f, ry = rcard.top + 14.0f, rw = (rcard.right - rcard.left) - 36.0f;
        draw_text(rt, EncartaDatabase::cp1252_to_wide(wl.display_name), fmt_h1_.Get(), D2D1::RectF(rx, ry, rx + rw - 280, ry + 34), rgba(0xFAF7F0));

        // Compare Toggle + Encarta Article Link
        D2D1_RECT_F cbtn = D2D1::RectF(rcard.right - 290, ry + 2, rcard.right - 156, ry + 30);
        draw_rounded_box(rt, cbtn, 6.0f, lang_compare_sel_ >= 0 ? theme_.accent_gold : rgba(0x1E293B), theme_.accent_gold, 1.0f);
        draw_text(rt, lang_compare_sel_ >= 0 ? L"Compare: ON" : L"Compare 2nd", fmt_center_.Get(), cbtn,
                  lang_compare_sel_ >= 0 ? rgba(0x11151C) : theme_.accent_gold);
        add_hit(collect_hits, cbtn, "ia_lg_cmp", [this, n = static_cast<int>(langs.size())]() {
            play_ui_click();
            if (lang_compare_sel_ >= 0) lang_compare_sel_ = -1;
            else lang_compare_sel_ = (lang_sel_ + 1) % std::max(1, n);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        D2D1_RECT_F abtn = D2D1::RectF(rcard.right - 148, ry + 2, rcard.right - 18, ry + 30);
        draw_rounded_box(rt, abtn, 6.0f, is_hovered("ia_lg_art") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"Read Article \u2192", fmt_center_.Get(), abtn, rgba(0xFFFFFF));
        add_hit(collect_hits, abtn, "ia_lg_art", [this, wl]() {
            play_ui_click();
            uint32_t tid = db_.find_article_by_title(wl.display_name + " Language");
            if (tid == 0xFFFFFFFFu) tid = db_.find_article_by_title(wl.display_name);
            if (tid != 0xFFFFFFFFu) navigate_to_article(tid, true);
        });
        ry += 40.0f;

        // Top Half: Native-Script Calligraphy Card (.DI$) — or 2 cards side-by-side in Compare Mode!
        float card_h = std::min(320.0f, (rcard.bottom - ry) * 0.56f);
        ComPtr<ID2D1Bitmap> cbmp = get_bmp("ia_lg:" + wl.file_stem + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_language_card(wl.file_stem, out, remaster_2x_);
        });
        D2D1_RECT_F img_box = D2D1::RectF(rx, ry, rx + rw, ry + card_h);
        draw_rounded_box(rt, img_box, 10.0f, rgba(0x0B1018), rgba(0x2B384E), 1.0f);
        if (cbmp) {
            D2D1_SIZE_F bs = cbmp->GetSize();
            float aw = (img_box.right - img_box.left) - 16, ah = card_h - 14;
            float s = std::min(aw / std::max(1.0f, bs.width), ah / std::max(1.0f, bs.height));
            float dw = bs.width * s, dh = bs.height * s;
            D2D1_RECT_F dst = D2D1::RectF(img_box.left + ((img_box.right - img_box.left) - dw) * 0.5f,
                                          img_box.top + (card_h - dh) * 0.5f,
                                          img_box.left + ((img_box.right - img_box.left) + dw) * 0.5f,
                                          img_box.top + (card_h + dh) * 0.5f);
            rt->DrawBitmap(cbmp.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        ry += card_h + 14.0f;

        // Bottom Half: 18 Clickable Native-Speaker Audio Phrase Buttons!
        draw_text(rt, L"CLICK ANY PHRASE TO HEAR AUTHENTIC 1995 NATIVE SPEAKER AUDIO (LANGBAG.M12)",
                  fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 18), theme_.accent_gold);
        ry += 22.0f;
        const auto& plbls = InterActivitiesEngine::language_phrase_labels();
        int pcols = (rw >= 720.0f) ? 6 : 3;
        int prows = 18 / pcols;
        float pg = 8.0f;
        float pbw = (rw - pg * (pcols - 1)) / static_cast<float>(pcols);
        float pbh = std::min(44.0f, ((rcard.bottom - 14.0f) - ry - pg * (prows - 1)) / static_cast<float>(prows));
        for (int p = 0; p < 18; ++p) {
            int col = p % pcols, row = p / pcols;
            D2D1_RECT_F br = D2D1::RectF(rx + col * (pbw + pg), ry + row * (pbh + pg),
                                         rx + col * (pbw + pg) + pbw, ry + row * (pbh + pg) + pbh);
            bool has_wav = !wl.phrase_wavs[p].empty();
            std::string pid = "ia_lg_p_" + std::to_string(p);
            draw_rounded_box(rt, br, 7.0f,
                             has_wav ? (is_hovered(pid) ? theme_.accent_teal : rgba(0x1C2739)) : rgba(0x141A24),
                             has_wav ? rgba(0x324663) : rgba(0x212A38), 1.0f);
            draw_text(rt, (has_wav ? L"\U0001F50A " : L"") + u8_to_w(plbls[p]), fmt_center_.Get(), br,
                      has_wav ? rgba(0xF0F5FC) : rgba(0x526077));
            if (has_wav) {
                add_hit(collect_hits, br, pid, [this, wav = wl.phrase_wavs[p], title = wl.display_name + " - " + plbls[p]]() {
                    std::vector<uint8_t> bytes;
                    if (db_.interactivities().load_language_wav(wav, bytes)) {
                        audio_.play_wav(bytes.data(), bytes.size(), title);
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    }
                });
            }
        }
        return;
    }

    // ========================================================================
    // 3. ELLIS ISLAND & IMMIGRATION EXPLORER (ELLIS.EXE + ELLISBAG.M12)
    // ========================================================================
    if (ia_app_ == InteractApp::EllisIsland) {
        ia.ensure_ellis();
        // Top 3 Section Tabs matching ELLIS.EXE!
        float tab_h = 34.0f;
        const wchar_t* etabs[3] = { L"1. What Is Ellis Island?", L"2. Points of Origin (23 Regions)", L"3. The Immigrant Experience (Oral Histories)" };
        float tw = (vw - 16.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            D2D1_RECT_F tr = D2D1::RectF(vx + i * (tw + 8), vy, vx + i * (tw + 8) + tw, vy + tab_h);
            bool on = (ellis_tab_ == i);
            draw_rounded_box(rt, tr, 8.0f, on ? theme_.accent_gold : rgba(0x182130), on ? theme_.accent_gold : rgba(0x2C3B52), 1.0f);
            draw_text(rt, etabs[i], fmt_center_.Get(), tr, on ? rgba(0x11151C) : rgba(0xD8E3F2));
            add_hit(collect_hits, tr, "ia_el_t_" + std::to_string(i), [this, i]() {
                play_ui_click(); ellis_tab_ = i; ellis_hover_ply_ = -1; ellis_text_scroll_ = 0.0f;
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }

        float by = vy + tab_h + 12.0f, bh = vh - tab_h - 12.0f;
        float right_w = std::min(400.0f, vw * 0.37f);
        D2D1_RECT_F stage = D2D1::RectF(vx, by, vx + vw - right_w - 14.0f, by + bh);
        D2D1_RECT_F rcard = D2D1::RectF(stage.right + 14.0f, by, vx + vw, by + bh);
        draw_rounded_box(rt, stage, 12.0f, rgba(0x131924), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_gold, 1.1f);

        // Left Interactive PLY2 Artwork Stage
        const char* bg_stream = (ellis_tab_ == 0) ? "T042207A.DI$" : (ellis_tab_ == 1 ? "T042208A.DI$" : "T042209A.DI$");
        const Ply2File& ply   = (ellis_tab_ == 0) ? ia.ellis_what_ply() : (ellis_tab_ == 1 ? ia.ellis_pointof_ply() : ia.ellis_immexp_ply());
        ComPtr<ID2D1Bitmap> mbmp = get_bmp(std::string("ia_el:") + bg_stream + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_ellis_image(bg_stream, out, remaster_2x_);
        });
        if (mbmp) {
            D2D1_SIZE_F ms = mbmp->GetSize();
            float aw = (stage.right - stage.left) - 24, ah = (stage.bottom - stage.top) - 48;
            float s = std::min(aw / std::max(1.0f, ms.width), ah / std::max(1.0f, ms.height));
            float dw = ms.width * s, dh = ms.height * s;
            ellis_stage_dst_ = D2D1::RectF(stage.left + ((stage.right - stage.left) - dw) * 0.5f,
                                           stage.top + 14.0f + (ah - dh) * 0.5f,
                                           stage.left + ((stage.right - stage.left) + dw) * 0.5f,
                                           stage.top + 14.0f + (ah + dh) * 0.5f);
            rt->DrawBitmap(mbmp.Get(), ellis_stage_dst_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(ellis_stage_dst_, brush(rt, rgba(0xDFAD52, 0.55f)), 1.2f);
            int pw = ply.width > 0 ? static_cast<int>(ply.width) : static_cast<int>(ms.width / scale);
            int ph = ply.height > 0 ? static_cast<int>(ply.height) : static_cast<int>(ms.height / scale);
            if (ellis_hover_ply_ >= 0 && ellis_hover_ply_ < static_cast<int>(ply.objects.size())) {
                draw_ply2_overlay(rt, ply.objects[ellis_hover_ply_], ellis_stage_dst_, pw, ph, rgba(0xDFAD52, 0.25f), theme_.accent_gold, 2.2f);
            }
        }
        draw_text(rt, L"Click any highlighted region on the Ellis Island artwork, or choose from the panel on the right.",
                  fmt_caption_.Get(), D2D1::RectF(stage.left + 14, stage.bottom - 30, stage.right - 14, stage.bottom - 8), rgba(0x9BAAC0));

        // Right Detail Inspector + Audio Narration / Oral History Transcript!
        float rx = rcard.left + 16.0f, ry = rcard.top + 14.0f, rw = (rcard.right - rcard.left) - 32.0f;
        if (ellis_tab_ == 0 && !ia.ellis_what_hotspots().empty()) {
            ellis_what_sel_ = std::clamp(ellis_what_sel_, 0, static_cast<int>(ia.ellis_what_hotspots().size()) - 1);
            const auto& wh = ia.ellis_what_hotspots()[ellis_what_sel_];
            draw_text(rt, L"WHAT IS ELLIS ISLAND?", fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 18), theme_.accent_gold);
            ry += 22.0f;
            for (size_t i = 0; i < ia.ellis_what_hotspots().size(); ++i) {
                D2D1_RECT_F br = D2D1::RectF(rx, ry, rx + rw, ry + 28);
                bool on = (static_cast<int>(i) == ellis_what_sel_);
                draw_rounded_box(rt, br, 6.0f, on ? theme_.accent_teal : rgba(0x1B2434));
                draw_text(rt, L"\U0001F50A  " + u8_to_w(ia.ellis_what_hotspots()[i].title), fmt_ui_.Get(), D2D1::RectF(br.left + 10, br.top, br.right - 8, br.bottom), rgba(0xFFFFFF));
                add_hit(collect_hits, br, "ia_el_w_" + std::to_string(i), [this, i, wav = ia.ellis_what_hotspots()[i].wav_stream, ttl = ia.ellis_what_hotspots()[i].title]() {
                    ellis_what_sel_ = static_cast<int>(i);
                    std::vector<uint8_t> b;
                    if (db_.interactivities().load_ellis_wav(wav, b)) audio_.play_wav(b.data(), b.size(), "Ellis Island: " + ttl);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
                ry += 32.0f;
            }
            ry += 8.0f;
            ComPtr<ID2D1Bitmap> dbmp = get_bmp("ia_el:" + wh.detail_di + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_ellis_image(wh.detail_di, out, remaster_2x_);
            });
            if (dbmp) {
                D2D1_SIZE_F ds = dbmp->GetSize();
                float ah = std::max(100.0f, rcard.bottom - ry - 14.0f);
                float s = std::min(rw / std::max(1.0f, ds.width), ah / std::max(1.0f, ds.height));
                float dw = ds.width * s, dh = ds.height * s;
                rt->DrawBitmap(dbmp.Get(), D2D1::RectF(rx + (rw - dw) * 0.5f, ry + (ah - dh) * 0.5f, rx + (rw + dw) * 0.5f, ry + (ah + dh) * 0.5f),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        } else if (ellis_tab_ == 1 && !ia.ellis_origins().empty()) {
            ellis_origin_sel_ = std::clamp(ellis_origin_sel_, 0, static_cast<int>(ia.ellis_origins().size()) - 1);
            const auto& orig = ia.ellis_origins()[ellis_origin_sel_];
            draw_text(rt, L"POINT OF ORIGIN: " + u8_to_w(orig.display_name), fmt_h2_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 28), theme_.accent_gold);
            ry += 32.0f;
            // Origin photo + stats card
            float ph_h = std::min(220.0f, (rcard.bottom - ry) * 0.45f);
            ComPtr<ID2D1Bitmap> pbmp = get_bmp("ia_el:" + orig.photo_di + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_ellis_image(orig.photo_di, out, remaster_2x_);
            });
            if (pbmp) {
                D2D1_SIZE_F ps = pbmp->GetSize();
                float s = std::min(rw / std::max(1.0f, ps.width), ph_h / std::max(1.0f, ps.height));
                float dw = ps.width * s, dh = ps.height * s;
                rt->DrawBitmap(pbmp.Get(), D2D1::RectF(rx + (rw - dw) * 0.5f, ry, rx + (rw + dw) * 0.5f, ry + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                ry += dh + 10.0f;
            }
            // Region selector chips
            float cx_o = rx;
            for (size_t i = 0; i < ia.ellis_origins().size() && ry + 24.0f < rcard.bottom - 10.0f; ++i) {
                std::wstring nm = u8_to_w(ia.ellis_origins()[i].display_name);
                float pw = std::max(58.0f, static_cast<float>(nm.size()) * 7.0f + 14.0f);
                if (cx_o + pw > rx + rw) { cx_o = rx; ry += 28.0f; if (ry + 24.0f >= rcard.bottom - 10.0f) break; }
                D2D1_RECT_F pr = D2D1::RectF(cx_o, ry, cx_o + pw, ry + 23.0f);
                bool on = (static_cast<int>(i) == ellis_origin_sel_);
                draw_rounded_box(rt, pr, 11.0f, on ? theme_.accent_teal : rgba(0x1C2536));
                draw_text(rt, nm, fmt_center_.Get(), pr, rgba(0xFFFFFF));
                add_hit(collect_hits, pr, "ia_el_o_" + std::to_string(i), [this, i]() { play_ui_click(); ellis_origin_sel_ = static_cast<int>(i); InvalidateRect(hwnd_, nullptr, FALSE); });
                cx_o = pr.right + 5.0f;
            }
        } else if (!ia.ellis_stages().empty()) {
            ellis_stage_sel_ = std::clamp(ellis_stage_sel_, 0, static_cast<int>(ia.ellis_stages().size()) - 1);
            const auto& st = ia.ellis_stages()[ellis_stage_sel_];
            draw_text(rt, L"IMMIGRANT ORAL HISTORIES (7 STAGES)", fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 18), theme_.accent_gold);
            ry += 22.0f;
            // Compact 7-stage chips
            float cx_s = rx;
            for (size_t i = 0; i < ia.ellis_stages().size(); ++i) {
                std::wstring nm = u8_to_w(ia.ellis_stages()[i].title);
                float pw = std::max(96.0f, static_cast<float>(nm.size()) * 6.8f + 16.0f);
                if (cx_s + pw > rx + rw) { cx_s = rx; ry += 28.0f; }
                D2D1_RECT_F sr = D2D1::RectF(cx_s, ry, cx_s + pw, ry + 24.0f);
                bool on = (static_cast<int>(i) == ellis_stage_sel_);
                draw_rounded_box(rt, sr, 6.0f, on ? theme_.accent_teal : rgba(0x1C2536));
                draw_text(rt, nm, fmt_center_.Get(), sr, rgba(0xFFFFFF));
                add_hit(collect_hits, sr, "ia_el_s_" + std::to_string(i), [this, i]() { play_ui_click(); ellis_stage_sel_ = static_cast<int>(i); ellis_text_scroll_ = 0.0f; InvalidateRect(hwnd_, nullptr, FALSE); });
                cx_s = sr.right + 5.0f;
            }
            ry += 34.0f;
            // Play Oral History Audio Button
            D2D1_RECT_F pbtn = D2D1::RectF(rx, ry, rx + rw, ry + 34.0f);
            draw_rounded_box(rt, pbtn, 8.0f, is_hovered("ia_el_play") ? rgba(0xECC06A) : theme_.accent_gold);
            draw_text(rt, L"\U0001F50A  Play Authentic Oral History Interview", fmt_center_.Get(), pbtn, rgba(0x11151C));
            add_hit(collect_hits, pbtn, "ia_el_play", [this, wav = st.wav_stream, ttl = st.title]() {
                std::vector<uint8_t> b;
                if (db_.interactivities().load_ellis_wav(wav, b)) audio_.play_wav(b.data(), b.size(), "Ellis Island Oral History: " + ttl);
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
            ry += 42.0f;
            // Historical photo + Verbatim Transcript from ELLIS.EXE CUSTOM!
            ComPtr<ID2D1Bitmap> sbmp = get_bmp("ia_el:" + st.photo_di + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_ellis_image(st.photo_di, out, remaster_2x_);
            });
            if (sbmp) {
                D2D1_SIZE_F ss = sbmp->GetSize();
                float ph = 138.0f;
                float s = std::min(rw / std::max(1.0f, ss.width), ph / std::max(1.0f, ss.height));
                float dw = ss.width * s, dh = ss.height * s;
                rt->DrawBitmap(sbmp.Get(), D2D1::RectF(rx + (rw - dw) * 0.5f, ry, rx + (rw + dw) * 0.5f, ry + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                ry += dh + 10.0f;
            }
            ellis_text_rect_ = D2D1::RectF(rx, ry, rx + rw, rcard.bottom - 12.0f);
            draw_rounded_box(rt, ellis_text_rect_, 8.0f, rgba(0x0E141E), rgba(0x28364C), 1.0f);
            rt->PushAxisAlignedClip(ellis_text_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
            draw_text(rt, EncartaDatabase::cp1252_to_wide(st.transcript), fmt_caption_.Get(),
                      D2D1::RectF(rx + 10, ry + 8 - ellis_text_scroll_, rx + rw - 10, ry + 900.0f), rgba(0xD5DFEC));
            rt->PopAxisAlignedClip();
        }
        return;
    }

    // ========================================================================
    // 4. WORLD MUSIC EXPLORER & LISTENING GAME (WMUSIC.EXE + MUSEBAG.M12)
    // ========================================================================
    if (ia_app_ == InteractApp::WorldMusic) {
        ia.ensure_world_music();
        const auto& insts = ia.music_instruments();
        if (insts.empty()) return;
        wmusic_sel_ = std::clamp(wmusic_sel_, 0, static_cast<int>(insts.size()) - 1);

        float right_w = std::min(380.0f, vw * 0.36f);
        D2D1_RECT_F stage = D2D1::RectF(vx, vy, vx + vw - right_w - 14.0f, vy + vh);
        D2D1_RECT_F rcard = D2D1::RectF(stage.right + 14.0f, vy, vx + vw, vy + vh);
        draw_rounded_box(rt, stage, 12.0f, rgba(0x131924), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_gold, 1.1f);

        // Top Mode Bar inside Left Stage: Explore World Map vs Guess-the-Region Game!
        D2D1_RECT_F m_exp = D2D1::RectF(stage.left + 14, stage.top + 12, stage.left + 188, stage.top + 42);
        D2D1_RECT_F m_gam = D2D1::RectF(m_exp.right + 8, stage.top + 12, m_exp.right + 206, stage.top + 42);
        draw_rounded_box(rt, m_exp, 7.0f, !wmusic_game_mode_ ? theme_.accent_teal : rgba(0x1D2636));
        draw_text(rt, L"\U0001F30D Explore World Music", fmt_center_.Get(), m_exp, rgba(0xFFFFFF));
        add_hit(collect_hits, m_exp, "ia_wm_exp", [this]() { play_ui_click(); wmusic_game_mode_ = false; InvalidateRect(hwnd_, nullptr, FALSE); });

        draw_rounded_box(rt, m_gam, 7.0f, wmusic_game_mode_ ? theme_.accent_gold : rgba(0x1D2636));
        draw_text(rt, L"\U0001F3B5 Music Listening Game", fmt_center_.Get(), m_gam, wmusic_game_mode_ ? rgba(0x11151C) : rgba(0xFFFFFF));
        add_hit(collect_hits, m_gam, "ia_wm_gam", [this, n = static_cast<int>(insts.size())]() {
            play_ui_click();
            wmusic_game_mode_ = true;
            wmusic_game_target_ = (wmusic_game_target_ + 7) % std::max(1, n);
            wmusic_game_msg_ = "Listen to the solo instrument and click its home region on the world map!";
            std::vector<uint8_t> b;
            if (db_.interactivities().load_music_solo_wav(db_.interactivities().music_instruments()[wmusic_game_target_].solo_wav, b)) {
                audio_.play_wav(b.data(), b.size(), "Mystery World Music Instrument");
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        });

        // Interactive World Music Map (`T042200A.DI$` authentic full-width World Music map matching EXPLORE.PLY & MAPO.PLY!)
        const char* map_st = "T042200A.DI$";
        ComPtr<ID2D1Bitmap> mbmp = get_bmp(std::string("ia_wm:") + map_st + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_music_image(map_st, out, remaster_2x_);
        });
        const Ply2File& ply = wmusic_game_mode_ ? ia.music_mapo_ply() : ia.music_explore_ply();
        float map_y0 = stage.top + 52.0f;
        float map_h = std::max(180.0f, (stage.bottom - map_y0) - 122.0f);
        if (mbmp) {
            D2D1_SIZE_F ms = mbmp->GetSize();
            float aw = (stage.right - stage.left) - 24.0f;
            float s = std::min(aw / std::max(1.0f, ms.width), map_h / std::max(1.0f, ms.height));
            float dw = ms.width * s, dh = ms.height * s;
            wmusic_stage_dst_ = D2D1::RectF(stage.left + ((stage.right - stage.left) - dw) * 0.5f,
                                            map_y0 + (map_h - dh) * 0.5f,
                                            stage.left + ((stage.right - stage.left) + dw) * 0.5f,
                                            map_y0 + (map_h + dh) * 0.5f);
            rt->DrawBitmap(mbmp.Get(), wmusic_stage_dst_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            rt->DrawRectangle(wmusic_stage_dst_, brush(rt, rgba(0xDFAD52, 0.5f)), 1.2f);
            int pw = ply.width > 0 ? static_cast<int>(ply.width) : 592;
            int ph = ply.height > 0 ? static_cast<int>(ply.height) : 340;
            // Draw crisp interactive region/instrument pins & highlight selected instrument on the map!
            if (!wmusic_game_mode_) {
                const std::string& sel_tag = insts[wmusic_sel_].explore_tag;
                for (size_t oi = 0; oi < ply.objects.size(); ++oi) {
                    const auto& obj = ply.objects[oi];
                    if (obj.points.empty()) continue;
                    bool is_sel = (EncartaDatabase::to_lower_ascii(obj.label) == sel_tag);
                    if (is_sel) {
                        draw_ply2_overlay(rt, obj, wmusic_stage_dst_, pw, ph, rgba(0x14B8A6, 0.28f), theme_.accent_gold, 2.4f);
                    }
                    float cx = 0.0f, cy = 0.0f;
                    for (const auto& pt : obj.points) { cx += pt.x; cy += pt.y; }
                    cx = wmusic_stage_dst_.left + (cx / static_cast<float>(obj.points.size()) / static_cast<float>(pw)) * (wmusic_stage_dst_.right - wmusic_stage_dst_.left);
                    cy = wmusic_stage_dst_.top  + (cy / static_cast<float>(obj.points.size()) / static_cast<float>(ph)) * (wmusic_stage_dst_.bottom - wmusic_stage_dst_.top);
                    if (cx >= wmusic_stage_dst_.left && cx <= wmusic_stage_dst_.right && cy >= wmusic_stage_dst_.top && cy <= wmusic_stage_dst_.bottom) {
                        D2D1_ELLIPSE dot = D2D1::Ellipse(D2D1::Point2F(cx, cy), is_sel ? 7.5f : 4.5f, is_sel ? 7.5f : 4.5f);
                        rt->FillEllipse(dot, brush(rt, is_sel ? theme_.accent_gold : rgba(0x14B8A6, 0.90f)));
                        rt->DrawEllipse(dot, brush(rt, is_sel ? rgba(0xFFFFFF) : rgba(0x0B1018)), is_sel ? 2.0f : 1.2f);
                    }
                }
            }
            if (wmusic_hover_ply_ >= 0 && wmusic_hover_ply_ < static_cast<int>(ply.objects.size())) {
                draw_ply2_overlay(rt, ply.objects[wmusic_hover_ply_], wmusic_stage_dst_, pw, ph, rgba(0xDFAD52, 0.28f), theme_.accent_gold, 2.2f);
            }
        }

        // Bottom 20-Instrument Quick Selector Strip (2 rows of 10!)
        float iy0 = stage.bottom - 108.0f;
        float iw_tot = (stage.right - stage.left) - 24.0f;
        float ibw = (iw_tot - 45.0f) / 10.0f;
        for (size_t i = 0; i < insts.size() && i < 20; ++i) {
            int col = static_cast<int>(i % 10), row = static_cast<int>(i / 10);
            D2D1_RECT_F ir = D2D1::RectF(stage.left + 12 + col * (ibw + 5), iy0 + row * 34,
                                         stage.left + 12 + col * (ibw + 5) + ibw, iy0 + row * 34 + 29);
            bool on = (!wmusic_game_mode_ && static_cast<int>(i) == wmusic_sel_);
            std::string iid = "ia_wm_i_" + std::to_string(i);
            draw_rounded_box(rt, ir, 6.0f, on ? theme_.accent_teal : (is_hovered(iid) ? rgba(0x283549) : rgba(0x1A2333)),
                             on ? theme_.accent_teal : rgba(0x2D3C53), 1.0f);
            std::string short_nm = insts[i].display_name;
            if (short_nm == "Jazz Saxophone") short_nm = "Sax";
            else if (short_nm == "Harpsichord") short_nm = "Harpsich.";
            else if (short_nm == "Veracruz Harp") short_nm = "Harp";
            else if (short_nm == "Blues Guitar") short_nm = "Guitar";
            else if (short_nm == "Conga Drums") short_nm = "Congas";
            else if (short_nm == "Steel Drums") short_nm = "Steel Dr.";
            else if (short_nm == "Odaiko Drum") short_nm = "Odaiko";
            else if (short_nm == "Hurdy-Gurdy") short_nm = "Hurdy-G.";
            else if (short_nm == "Ney Flute") short_nm = "Ney";
            else if (short_nm == "Oud (Ud)") short_nm = "Oud";
            draw_text(rt, u8_to_w(short_nm), fmt_center_.Get(), ir, rgba(0xFFFFFF));
            add_hit(collect_hits, ir, iid, [this, i]() {
                if (wmusic_game_mode_) {
                    ++wmusic_game_rounds_;
                    const auto& all = db_.interactivities().music_instruments();
                    if (static_cast<int>(i) == wmusic_game_target_) {
                        ++wmusic_game_score_;
                        wmusic_game_msg_ = "CORRECT! That was the " + all[i].display_name + " from " + all[i].region_name + "!";
                        wmusic_sel_ = static_cast<int>(i);
                    } else {
                        wmusic_game_msg_ = "Not quite — try again! (That was " + all[i].display_name + ")";
                    }
                } else {
                    wmusic_sel_ = static_cast<int>(i);
                    wmusic_ensemble_ = false;
                    std::vector<uint8_t> b;
                    const auto& ins = db_.interactivities().music_instruments()[i];
                    if (db_.interactivities().load_music_solo_wav(ins.solo_wav, b)) {
                        audio_.play_wav(b.data(), b.size(), ins.display_name + " Solo (" + ins.region_name + ")");
                    }
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }
        draw_text(rt, wmusic_game_mode_
                      ? (u8_to_w(wmusic_game_msg_) + L"   (Score: " + std::to_wstring(wmusic_game_score_) + L"/" + std::to_wstring(wmusic_game_rounds_) + L")")
                      : L"Click any instrument on the world map or buttons above to hear authentic solo & ensemble world music!",
                  fmt_caption_.Get(), D2D1::RectF(stage.left + 14, stage.bottom - 30, stage.right - 14, stage.bottom - 8), theme_.accent_gold);

        // Right Instrument Card (Solo Photo / Ensemble Photo + Info Card + Solo & Ensemble Audio Players!)
        const auto& ins = insts[wmusic_sel_];
        float rx = rcard.left + 16.0f, ry = rcard.top + 14.0f, rw = (rcard.right - rcard.left) - 32.0f;
        draw_text(rt, u8_to_w(ins.region_name), fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 18), theme_.accent_gold);
        ry += 20.0f;
        draw_text(rt, u8_to_w(ins.display_name), fmt_h1_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 34), rgba(0xFAF7F0));
        ry += 40.0f;

        // Play Solo vs Play Ensemble Buttons!
        float bw2 = (rw - 8.0f) * 0.5f;
        D2D1_RECT_F bsolo = D2D1::RectF(rx, ry, rx + bw2, ry + 34);
        draw_rounded_box(rt, bsolo, 7.0f, !wmusic_ensemble_ ? theme_.accent_teal : rgba(0x1E293B), theme_.accent_teal, 1.0f);
        draw_text(rt, L"\U0001F50A Play Solo", fmt_center_.Get(), bsolo, rgba(0xFFFFFF));
        add_hit(collect_hits, bsolo, "ia_wm_psolo", [this, ins]() {
            wmusic_ensemble_ = false;
            std::vector<uint8_t> b;
            if (db_.interactivities().load_music_solo_wav(ins.solo_wav, b)) {
                audio_.play_wav(b.data(), b.size(), ins.display_name + " Solo (" + ins.region_name + ")");
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        D2D1_RECT_F bens = D2D1::RectF(rx + bw2 + 8, ry, rx + rw, ry + 34);
        draw_rounded_box(rt, bens, 7.0f, wmusic_ensemble_ ? theme_.accent_gold : rgba(0x1E293B), theme_.accent_gold, 1.0f);
        draw_text(rt, L"\U0001F3BC Play Ensemble", fmt_center_.Get(), bens, wmusic_ensemble_ ? rgba(0x11151C) : theme_.accent_gold);
        add_hit(collect_hits, bens, "ia_wm_pens", [this, ins]() {
            wmusic_ensemble_ = true;
            std::vector<uint8_t> b;
            if (db_.interactivities().load_music_ensemble_wav(ins.ensemble_wav, b)) {
                audio_.play_wav(b.data(), b.size(), ins.display_name + " Ensemble (" + ins.region_name + ")");
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
        ry += 44.0f;

        // Solo or Ensemble Photograph
        const std::string& pstream = (wmusic_ensemble_ && !ins.ensemble_di.empty()) ? ins.ensemble_di : ins.solo_di;
        ComPtr<ID2D1Bitmap> pbmp = get_bmp("ia_wm:" + pstream + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_music_image(pstream, out, remaster_2x_);
        });
        if (pbmp) {
            D2D1_SIZE_F ps = pbmp->GetSize();
            float ph = 186.0f;
            float s = std::min(rw / std::max(1.0f, ps.width), ph / std::max(1.0f, ps.height));
            float dw = ps.width * s, dh = ps.height * s;
            rt->DrawBitmap(pbmp.Get(), D2D1::RectF(rx + (rw - dw) * 0.5f, ry, rx + (rw + dw) * 0.5f, ry + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            ry += dh + 12.0f;
        }
        // Authentic Instrument Info Plate (.DI$)
        ComPtr<ID2D1Bitmap> ibmp = get_bmp("ia_wm:" + ins.info_di + ":" + std::to_string(scale), [&](ImageBGRA& out) {
            return ia.load_music_image(ins.info_di, out, remaster_2x_);
        });
        if (ibmp && ry + 40.0f < rcard.bottom - 12.0f) {
            D2D1_SIZE_F is = ibmp->GetSize();
            float ah = rcard.bottom - 14.0f - ry;
            float s = std::min(rw / std::max(1.0f, is.width), ah / std::max(1.0f, is.height));
            float dw = is.width * s, dh = is.height * s;
            rt->DrawBitmap(ibmp.Get(), D2D1::RectF(rx + (rw - dw) * 0.5f, ry, rx + (rw + dw) * 0.5f, ry + dh), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        return;
    }

    // ========================================================================
    // 5. CLIMATE & POPULATION EXPLORER (POPCLIM.EXE — 63 US/Canada Regions)
    // ========================================================================
    if (ia_app_ == InteractApp::PopClim) {
        ia.ensure_popclim();
        const auto& pops  = ia.pop_regions();
        const auto& clims = ia.clim_regions();
        if (pops.empty() || clims.empty()) return;
        popclim_sel_a_ = std::clamp(popclim_sel_a_, 0, static_cast<int>(pops.size()) - 1);

        float lw = 236.0f;
        D2D1_RECT_F lcard = D2D1::RectF(vx, vy, vx + lw, vy + vh);
        D2D1_RECT_F rcard = D2D1::RectF(lcard.right + 14.0f, vy, vx + vw, vy + vh);
        popclim_list_rect_ = lcard;
        draw_rounded_box(rt, lcard, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_teal, 1.1f);

        // Left: 63 US States & Canadian Provinces list
        draw_text(rt, L"63 US & CANADA REGIONS", fmt_ui_small_.Get(), D2D1::RectF(lcard.left + 12, lcard.top + 10, lcard.right - 12, lcard.top + 28), theme_.accent_gold);
        float ly0 = lcard.top + 34.0f, lh = lcard.bottom - ly0 - 8.0f;
        const float row_h = 27.0f;
        popclim_list_scroll_ = std::clamp(popclim_list_scroll_, 0.0f, std::max(0.0f, pops.size() * row_h - lh + 6.0f));
        rt->PushAxisAlignedClip(D2D1::RectF(lcard.left + 4, ly0, lcard.right - 4, lcard.bottom - 6), D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t i = 0; i < pops.size(); ++i) {
            float ry = ly0 + i * row_h - popclim_list_scroll_;
            if (ry + row_h < ly0 || ry > lcard.bottom) continue;
            D2D1_RECT_F rr = D2D1::RectF(lcard.left + 8, ry + 1, lcard.right - 8, ry + row_h - 1);
            bool sa = (static_cast<int>(i) == popclim_sel_a_);
            bool sb = (static_cast<int>(i) == popclim_sel_b_);
            std::string id = "ia_pc_" + std::to_string(i);
            draw_rounded_box(rt, rr, 6.0f, sa ? theme_.accent_teal : (sb ? rgba(0x3B2B16) : (is_hovered(id) ? rgba(0x222D40) : rgba(0, 0))),
                             sb ? theme_.accent_gold : rgba(0, 0), 1.0f);
            draw_text(rt, (sb ? L"[B] " : (sa ? L"[A] " : L"")) + u8_to_w(pops[i].name), sa ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                      D2D1::RectF(rr.left + 8, rr.top, rr.right - 6, rr.bottom), sa ? rgba(0xFFFFFF) : (sb ? theme_.accent_gold : rgba(0xD5DFEC)));
            if (rr.bottom > ly0 && rr.top < lcard.bottom - 6) {
                add_hit(collect_hits, D2D1::RectF(rr.left, std::max(ly0, rr.top), rr.right, std::min(lcard.bottom - 6, rr.bottom)), id, [this, i]() {
                    play_ui_click();
                    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) popclim_sel_b_ = static_cast<int>(i);
                    else popclim_sel_a_ = static_cast<int>(i);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
            }
        }
        rt->PopAxisAlignedClip();

        // Right: Top Mode & Chart Controls + High-DPI Interactive Charts!
        float rx = rcard.left + 18.0f, ry = rcard.top + 14.0f, rw = (rcard.right - rcard.left) - 36.0f;
        D2D1_RECT_F bp = D2D1::RectF(rx, ry, rx + 146, ry + 32);
        D2D1_RECT_F bc = D2D1::RectF(bp.right + 8, ry, bp.right + 154, ry + 32);
        draw_rounded_box(rt, bp, 7.0f, !popclim_is_clim_ ? theme_.accent_teal : rgba(0x1D2636));
        draw_text(rt, L"\U0001F4C8 Population", fmt_center_.Get(), bp, rgba(0xFFFFFF));
        add_hit(collect_hits, bp, "ia_pc_mp", [this]() { play_ui_click(); popclim_is_clim_ = false; InvalidateRect(hwnd_, nullptr, FALSE); });

        draw_rounded_box(rt, bc, 7.0f, popclim_is_clim_ ? theme_.accent_gold : rgba(0x1D2636));
        draw_text(rt, L"\u2600 Climate", fmt_center_.Get(), bc, popclim_is_clim_ ? rgba(0x11151C) : rgba(0xFFFFFF));
        add_hit(collect_hits, bc, "ia_pc_mc", [this]() { play_ui_click(); popclim_is_clim_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });

        if (!popclim_is_clim_) {
            const wchar_t* cmodes[3] = { L"Line", L"Bar", L"Urban/Rural" };
            float cx_m = bc.right + 16.0f;
            for (int m = 0; m < 3; ++m) {
                D2D1_RECT_F mr = D2D1::RectF(cx_m, ry + 2, cx_m + 86.0f, ry + 30);
                draw_rounded_box(rt, mr, 6.0f, popclim_chart_mode_ == m ? rgba(0x283A52) : rgba(0x1A2333),
                                 popclim_chart_mode_ == m ? theme_.accent_gold : rgba(0x2D3C52), 1.0f);
                draw_text(rt, cmodes[m], fmt_center_.Get(), mr, rgba(0xE8EEF8));
                add_hit(collect_hits, mr, "ia_pc_cm_" + std::to_string(m), [this, m]() { popclim_chart_mode_ = m; InvalidateRect(hwnd_, nullptr, FALSE); });
                cx_m = mr.right + 6.0f;
            }
        } else {
            D2D1_RECT_F um = D2D1::RectF(bc.right + 16.0f, ry + 2, bc.right + 136.0f, ry + 30);
            draw_rounded_box(rt, um, 6.0f, rgba(0x1F2B3D), theme_.accent_teal, 1.0f);
            draw_text(rt, popclim_metric_ ? L"Units: \u00B0C / mm" : L"Units: \u00B0F / in", fmt_center_.Get(), um, rgba(0xFFFFFF));
            add_hit(collect_hits, um, "ia_pc_unit", [this]() { popclim_metric_ = !popclim_metric_; InvalidateRect(hwnd_, nullptr, FALSE); });
        }
        ry += 44.0f;

        if (!popclim_is_clim_) {
            const auto& ra = pops[popclim_sel_a_];
            const PopRegion* rb = (popclim_sel_b_ >= 0 && popclim_sel_b_ < static_cast<int>(pops.size()) && popclim_sel_b_ != popclim_sel_a_) ? &pops[popclim_sel_b_] : nullptr;
            std::wstring hdr = u8_to_w(ra.name) + L" Population History" + (rb ? (L"  vs.  " + u8_to_w(rb->name)) : L"");
            draw_text(rt, hdr, fmt_h2_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 28), rgba(0xFAF7F0));
            ry += 32.0f;

            // Main Anti-Aliased Census Chart Canvas
            D2D1_RECT_F ch = D2D1::RectF(rx, ry, rx + rw, rcard.bottom - 94.0f);
            draw_rounded_box(rt, ch, 10.0f, rgba(0x0C111A), rgba(0x28364C), 1.0f);
            float gx0 = ch.left + 64.0f, gx1 = ch.right - 22.0f, gy0 = ch.top + 22.0f, gy1 = ch.bottom - 34.0f;

            uint32_t max_pop = 100;
            for (const auto& pt : ra.points) max_pop = std::max<uint32_t>(max_pop, pt.total_k);
            if (rb && popclim_chart_mode_ != 2) for (const auto& pt : rb->points) max_pop = std::max<uint32_t>(max_pop, pt.total_k);

            // Gridlines + Y-axis labels (in thousands/millions)
            for (int g = 0; g <= 4; ++g) {
                float gy = gy1 - (gy1 - gy0) * (g / 4.0f);
                rt->DrawLine(D2D1::Point2F(gx0, gy), D2D1::Point2F(gx1, gy), brush(rt, rgba(0x243146)), 1.0f);
                uint32_t val = max_pop * g / 4;
                wchar_t ybuf[32];
                if (val >= 1000) std::swprintf(ybuf, 32, L"%.1fM", val / 1000.0);
                else std::swprintf(ybuf, 32, L"%uk", val);
                draw_text(rt, ybuf, fmt_ui_small_.Get(), D2D1::RectF(ch.left + 8, gy - 8, gx0 - 6, gy + 10), rgba(0x8E9BAE));
            }

            size_t npts = ra.points.size();
            if (npts >= 2) {
                float dx = (gx1 - gx0) / static_cast<float>(npts - 1);
                for (size_t i = 0; i < npts; ++i) {
                    float px = gx0 + i * dx;
                    if (i == 0 || i == npts - 1 || i % 3 == 0) {
                        draw_text(rt, std::to_wstring(ra.points[i].year), fmt_center_.Get(),
                                  D2D1::RectF(px - 22, gy1 + 6, px + 22, gy1 + 24), rgba(0x8E9BAE));
                    }
                    if (popclim_chart_mode_ == 2) { // Stacked Urban (Teal) + Rural (Gold)
                        float bw = std::max(6.0f, dx * 0.62f);
                        float h_tot = (gy1 - gy0) * (ra.points[i].total_k / static_cast<float>(max_pop));
                        float h_urb = (gy1 - gy0) * (ra.points[i].urban_k / static_cast<float>(max_pop));
                        rt->FillRectangle(D2D1::RectF(px - bw * 0.5f, gy1 - h_tot, px + bw * 0.5f, gy1 - h_urb), brush(rt, theme_.accent_gold));
                        rt->FillRectangle(D2D1::RectF(px - bw * 0.5f, gy1 - h_urb, px + bw * 0.5f, gy1), brush(rt, theme_.accent_teal));
                    } else if (popclim_chart_mode_ == 1) { // Grouped Bar
                        float bw = std::max(4.0f, dx * (rb ? 0.34f : 0.56f));
                        float ha = (gy1 - gy0) * (ra.points[i].total_k / static_cast<float>(max_pop));
                        rt->FillRectangle(D2D1::RectF(px - bw, gy1 - ha, px - 1, gy1), brush(rt, theme_.accent_teal));
                        if (rb && i < rb->points.size()) {
                            float hb = (gy1 - gy0) * (rb->points[i].total_k / static_cast<float>(max_pop));
                            rt->FillRectangle(D2D1::RectF(px + 1, gy1 - hb, px + bw, gy1), brush(rt, theme_.accent_gold));
                        }
                    } else if (i > 0) { // Smooth Line
                        float x0 = gx0 + (i - 1) * dx;
                        float ya0 = gy1 - (gy1 - gy0) * (ra.points[i - 1].total_k / static_cast<float>(max_pop));
                        float ya1 = gy1 - (gy1 - gy0) * (ra.points[i].total_k / static_cast<float>(max_pop));
                        rt->DrawLine(D2D1::Point2F(x0, ya0), D2D1::Point2F(px, ya1), brush(rt, theme_.accent_teal), 2.8f);
                        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, ya1), 3.6f, 3.6f), brush(rt, theme_.accent_teal));
                        if (rb && i < rb->points.size()) {
                            float yb0 = gy1 - (gy1 - gy0) * (rb->points[i - 1].total_k / static_cast<float>(max_pop));
                            float yb1 = gy1 - (gy1 - gy0) * (rb->points[i].total_k / static_cast<float>(max_pop));
                            rt->DrawLine(D2D1::Point2F(x0, yb0), D2D1::Point2F(px, yb1), brush(rt, theme_.accent_gold), 2.6f);
                            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, yb1), 3.4f, 3.4f), brush(rt, theme_.accent_gold));
                        }
                    }
                }
            }

            // Legend + Authentic Census Summary Footer
            float fy = ch.bottom + 10.0f;
            const auto& last = ra.points.back();
            wchar_t fbuf[220];
            std::swprintf(fbuf, 220, L"[A] %s (%u Census):  Total %u,000  \u00B7  Urban %u,000  \u00B7  Rural %u,000  \u00B7  Male %u,000 / Female %u,000\nTip: Hold Shift + Click any region on the left to compare [B] side-by-side!",
                          u8_to_w(ra.name).c_str(), last.year, last.total_k, last.urban_k, last.rural_k, last.male_k, last.female_k);
            draw_text(rt, fbuf, fmt_caption_.Get(), D2D1::RectF(rx, fy, rx + rw, rcard.bottom - 10), rgba(0xC5D2E4));
        } else {
            // Climate Comparison View for selected state's cities (1 or 2 cities)!
            const auto& cr = clims[std::min<size_t>(popclim_sel_a_, clims.size() - 1)];
            draw_text(rt, u8_to_w(cr.state_name) + L" — Authentic City Climate Profiles (POPCLIM.EXE)", fmt_h2_.Get(),
                      D2D1::RectF(rx, ry, rx + rw, ry + 28), rgba(0xFAF7F0));
            ry += 36.0f;
            float cw_c = cr.cities.size() > 1 ? (rw - 14.0f) * 0.5f : rw;
            for (size_t ci = 0; ci < cr.cities.size(); ++ci) {
                const auto& ct = cr.cities[ci];
                D2D1_RECT_F cc = D2D1::RectF(rx + ci * (cw_c + 14.0f), ry, rx + ci * (cw_c + 14.0f) + cw_c, rcard.bottom - 18.0f);
                draw_rounded_box(rt, cc, 10.0f, rgba(0x0E141E), ci == 0 ? theme_.accent_teal : theme_.accent_gold, 1.2f);
                float cx0 = cc.left + 16, cy0 = cc.top + 14, cw0 = (cc.right - cc.left) - 32;
                draw_text(rt, u8_to_w(ct.name), fmt_h1_.Get(), D2D1::RectF(cx0, cy0, cx0 + cw0, cy0 + 32), rgba(0xFAF7F0));
                cy0 += 40.0f;

                auto temp_bar = [&](const wchar_t* lbl, int lo, int hi, D2D1_COLOR_F col) {
                    wchar_t lb[64];
                    std::swprintf(lb, 64, L"%s:  %d\u00B0 to %d\u00B0%s", lbl, lo, hi, popclim_metric_ ? L"C" : L"F");
                    draw_text(rt, lb, fmt_ui_.Get(), D2D1::RectF(cx0, cy0, cx0 + cw0, cy0 + 20), rgba(0xDCE5F2));
                    cy0 += 22.0f;
                    D2D1_RECT_F tr = D2D1::RectF(cx0, cy0, cx0 + cw0, cy0 + 14);
                    draw_rounded_box(rt, tr, 7.0f, rgba(0x1A2333));
                    float mn = popclim_metric_ ? -35.0f : -30.0f, mx = popclim_metric_ ? 45.0f : 115.0f;
                    float f0 = std::clamp((lo - mn) / (mx - mn), 0.0f, 1.0f);
                    float f1 = std::clamp((hi - mn) / (mx - mn), f0 + 0.03f, 1.0f);
                    draw_rounded_box(rt, D2D1::RectF(cx0 + cw0 * f0, cy0, cx0 + cw0 * f1, cy0 + 14), 7.0f, col);
                    cy0 += 26.0f;
                };
                temp_bar(L"January Temp", popclim_metric_ ? ct.jan_low_c : ct.jan_low_f, popclim_metric_ ? ct.jan_high_c : ct.jan_high_f, rgba(0x38BDF8));
                temp_bar(L"July Temp",    popclim_metric_ ? ct.jul_low_c : ct.jul_low_f, popclim_metric_ ? ct.jul_high_c : ct.jul_high_f, rgba(0xF97316));

                wchar_t stats[260];
                std::swprintf(stats, 260,
                              L"Annual Mean Temp:    %d\u00B0%s\nAnnual Precipitation: %d %s\nAnnual Snowfall:      %d %s\nPrecipitation Days:   %d days/yr\nRelative Humidity:    %d%% AM  /  %d%% PM",
                              popclim_metric_ ? ct.ann_mean_c : ct.ann_mean_f, popclim_metric_ ? L"C" : L"F",
                              popclim_metric_ ? ct.precip_mm : ct.precip_in,   popclim_metric_ ? L"mm" : L"in",
                              popclim_metric_ ? ct.snow_cm : ct.snow_in,       popclim_metric_ ? L"cm" : L"in",
                              ct.wet_days, ct.hum_am, ct.hum_pm);
                draw_text(rt, stats, fmt_body_.Get(), D2D1::RectF(cx0, cy0 + 10, cx0 + cw0, cc.bottom - 14), rgba(0xC5D2E4));
            }
        }
        return;
    }

    // ========================================================================
    // 6. PERSONAL NUTRITION / DIET ANALYZER (DIET.EXE + BIGFOOD.FDB)
    // ========================================================================
    if (ia_app_ == InteractApp::Diet) {
        ia.ensure_diet();
        const auto& foods = ia.diet_foods();
        const auto& cats  = ia.diet_categories();
        if (foods.empty()) return;

        float lw = std::min(365.0f, vw * 0.36f);
        D2D1_RECT_F lcard = D2D1::RectF(vx, vy, vx + lw, vy + vh);
        D2D1_RECT_F rcard = D2D1::RectF(lcard.right + 14.0f, vy, vx + vw, vy + vh);
        draw_rounded_box(rt, lcard, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_gold, 1.1f);

        // Left: 3,237 USDA Food Search + 10 Food Group Filter Pills + Scrollable Food Catalog
        float lx = lcard.left + 12.0f, ly = lcard.top + 12.0f, lw_in = (lcard.right - lcard.left) - 24.0f;
        draw_text(rt, L"USDA FOOD DATABASE (3,237 FOODS)", fmt_ui_small_.Get(), D2D1::RectF(lx, ly, lx + lw_in, ly + 18), theme_.accent_gold);
        ly += 22.0f;
        D2D1_RECT_F sbox = D2D1::RectF(lx, ly, lx + lw_in, ly + 32);
        draw_rounded_box(rt, sbox, 7.0f, rgba(0x0C1018), diet_search_focused_ ? theme_.accent_teal : rgba(0x2E3D54), diet_search_focused_ ? 1.6f : 1.0f);
        std::wstring dsq = diet_search_.empty() ? L"Search foods (e.g. apple, salmon, oat)..." : (diet_search_ + ((diet_search_focused_ && caret_visible_) ? L"|" : L""));
        draw_text(rt, dsq, fmt_ui_.Get(), D2D1::RectF(sbox.left + 10, sbox.top, sbox.right - 8, sbox.bottom),
                  diet_search_.empty() ? rgba(0x6C7A90) : rgba(0xF0F5FC));
        add_hit(collect_hits, sbox, "diet_search_box", [this]() { diet_search_focused_ = true; caret_visible_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });
        ly += 38.0f;

        // 10 Food Group Pills (2 rows of 5)
        float cw5 = (lw_in - 16.0f) / 5.0f;
        const wchar_t* short_c[10] = { L"All", L"Grains", L"Fruits", L"Veg", L"Meat", L"Dairy", L"Eggs", L"Beans", L"Fats", L"Sugar" };
        for (int c = 0; c < 10 && c < static_cast<int>(cats.size()); ++c) {
            int col = c % 5, row = c / 5;
            D2D1_RECT_F cr = D2D1::RectF(lx + col * (cw5 + 4), ly + row * 26, lx + col * (cw5 + 4) + cw5, ly + row * 26 + 22);
            bool on = (diet_cat_sel_ == c);
            draw_rounded_box(rt, cr, 5.0f, on ? theme_.accent_teal : rgba(0x1C2536));
            draw_text(rt, short_c[c], fmt_center_.Get(), cr, rgba(0xFFFFFF));
            add_hit(collect_hits, cr, "ia_dt_c_" + std::to_string(c), [this, c]() { play_ui_click(); diet_cat_sel_ = c; ia_diet_refresh_filter(); InvalidateRect(hwnd_, nullptr, FALSE); });
        }
        ly += 58.0f;

        diet_food_rect_ = D2D1::RectF(lcard.left + 6, ly, lcard.right - 6, lcard.bottom - 8);
        const float frow_h = 30.0f;
        diet_food_scroll_ = std::clamp(diet_food_scroll_, 0.0f, std::max(0.0f, diet_filtered_.size() * frow_h - (diet_food_rect_.bottom - diet_food_rect_.top) + 8.0f));
        rt->PushAxisAlignedClip(diet_food_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t i = 0; i < diet_filtered_.size(); ++i) {
            float ry = ly + i * frow_h - diet_food_scroll_;
            if (ry + frow_h < ly || ry > diet_food_rect_.bottom) continue;
            const auto& f = foods[diet_filtered_[i]];
            D2D1_RECT_F fr = D2D1::RectF(lx, ry + 1, lx + lw_in, ry + frow_h - 1);
            std::string fid = "ia_dt_f_" + std::to_string(i);
            if (is_hovered(fid)) draw_rounded_box(rt, fr, 5.0f, rgba(0x212D40));
            draw_text(rt, EncartaDatabase::cp1252_to_wide(f.name), fmt_ui_small_.Get(), D2D1::RectF(fr.left + 4, fr.top, fr.right - 88, fr.bottom), rgba(0xDCE5F2));
            wchar_t kc[24]; std::swprintf(kc, 24, L"%.0f cal", f.n[1]);
            draw_text(rt, kc, fmt_ui_small_.Get(), D2D1::RectF(fr.right - 84, fr.top, fr.right - 34, fr.bottom), theme_.accent_gold);
            D2D1_RECT_F addb = D2D1::RectF(fr.right - 30, fr.top + 3, fr.right - 2, fr.bottom - 3);
            draw_rounded_box(rt, addb, 5.0f, theme_.accent_teal);
            draw_text(rt, L"+", fmt_center_.Get(), addb, rgba(0xFFFFFF));
            if (fr.bottom > ly && fr.top < diet_food_rect_.bottom) {
                add_hit(collect_hits, D2D1::RectF(fr.left, std::max(ly, fr.top), fr.right, std::min(diet_food_rect_.bottom, fr.bottom)), fid, [this, id = f.id]() {
                    play_ui_click();
                    for (auto& m : diet_meals_) { if (m.food_idx == id) { m.servings += 1.0f; InvalidateRect(hwnd_, nullptr, FALSE); return; } }
                    diet_meals_.push_back({id, 1.0f});
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
            }
        }
        rt->PopAxisAlignedClip();

        // Right: Profile + Daily Meal Basket + Live 1989 NRC RDA Nutrient Bars!
        float rx = rcard.left + 16.0f, ry = rcard.top + 12.0f, rw = (rcard.right - rcard.left) - 32.0f;
        const wchar_t* ages[7] = { L"4-6", L"7-10", L"11-14", L"15-18", L"19-24", L"25-50", L"51+" };
        const wchar_t* acts[3] = { L"Light", L"Moderate", L"Active" };
        draw_text(rt, L"PERSONAL RDA PROFILE (1989 NRC)", fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + 260, ry + 18), theme_.accent_gold);
        // Sex + Age + Activity toggles
        D2D1_RECT_F bsex = D2D1::RectF(rx + rw - 290, ry - 2, rx + rw - 206, ry + 24);
        draw_rounded_box(rt, bsex, 6.0f, rgba(0x1D283A), theme_.accent_teal, 1.0f);
        draw_text(rt, diet_female_ ? L"Female" : L"Male", fmt_center_.Get(), bsex, rgba(0xFFFFFF));
        add_hit(collect_hits, bsex, "ia_dt_sex", [this]() { diet_female_ = !diet_female_; InvalidateRect(hwnd_, nullptr, FALSE); });

        D2D1_RECT_F bage = D2D1::RectF(bsex.right + 6, ry - 2, bsex.right + 96, ry + 24);
        draw_rounded_box(rt, bage, 6.0f, rgba(0x1D283A), theme_.accent_gold, 1.0f);
        draw_text(rt, std::wstring(L"Age: ") + ages[diet_age_group_], fmt_center_.Get(), bage, rgba(0xFFFFFF));
        add_hit(collect_hits, bage, "ia_dt_age", [this]() { diet_age_group_ = (diet_age_group_ + 1) % 7; InvalidateRect(hwnd_, nullptr, FALSE); });

        D2D1_RECT_F bact = D2D1::RectF(bage.right + 6, ry - 2, rx + rw, ry + 24);
        draw_rounded_box(rt, bact, 6.0f, rgba(0x1D283A), rgba(0x455875), 1.0f);
        draw_text(rt, acts[diet_activity_], fmt_center_.Get(), bact, rgba(0xFFFFFF));
        add_hit(collect_hits, bact, "ia_dt_act", [this]() { diet_activity_ = (diet_activity_ + 1) % 3; InvalidateRect(hwnd_, nullptr, FALSE); });
        ry += 32.0f;

        // Compute Totals across Daily Meals
        std::array<float, 25> tot{};
        for (const auto& m : diet_meals_) {
            if (m.food_idx < foods.size()) {
                for (int k = 0; k < 25; ++k) tot[k] += foods[m.food_idx].n[k] * m.servings;
            }
        }
        auto rda = InterActivitiesEngine::compute_nrc_rda(diet_age_group_, diet_female_, diet_activity_);

        // Top Box: Active Daily Meals Basket (removable items)
        float mbox_h = 128.0f;
        diet_meal_rect_ = D2D1::RectF(rx, ry, rx + rw, ry + mbox_h);
        draw_rounded_box(rt, diet_meal_rect_, 8.0f, rgba(0x0D131D), rgba(0x28364C), 1.0f);
        wchar_t mhdr[96];
        std::swprintf(mhdr, 96, L"DAILY MEALS (%zu items  \u00B7  %.0f / %.0f kcal)", diet_meals_.size(), tot[1], rda[1]);
        draw_text(rt, mhdr, fmt_ui_small_.Get(), D2D1::RectF(rx + 10, ry + 6, rx + rw - 74, ry + 22), theme_.accent_teal);
        D2D1_RECT_F clrb = D2D1::RectF(rx + rw - 64, ry + 4, rx + rw - 8, ry + 22);
        draw_rounded_box(rt, clrb, 4.0f, rgba(0x2C1E22));
        draw_text(rt, L"Clear", fmt_center_.Get(), clrb, rgba(0xF87171));
        add_hit(collect_hits, clrb, "ia_dt_clr", [this]() { diet_meals_.clear(); InvalidateRect(hwnd_, nullptr, FALSE); });

        float my = ry + 26.0f;
        for (size_t i = 0; i < diet_meals_.size() && my + 22.0f < diet_meal_rect_.bottom - 4.0f; ++i) {
            const auto& m = diet_meals_[i];
            if (m.food_idx >= foods.size()) continue;
            const auto& f = foods[m.food_idx];
            wchar_t ml[140];
            std::swprintf(ml, 140, L"%.1fx  %s  (%.0f kcal)", m.servings, EncartaDatabase::cp1252_to_wide(f.name).c_str(), f.n[1] * m.servings);
            draw_text(rt, ml, fmt_ui_small_.Get(), D2D1::RectF(rx + 10, my, rx + rw - 36, my + 20), rgba(0xDCE5F2));
            D2D1_RECT_F rm = D2D1::RectF(rx + rw - 28, my + 1, rx + rw - 8, my + 19);
            draw_rounded_box(rt, rm, 4.0f, rgba(0x253042));
            draw_text(rt, L"\u2715", fmt_center_.Get(), rm, rgba(0xF87171));
            add_hit(collect_hits, rm, "ia_dt_rm_" + std::to_string(i), [this, i]() {
                if (i < diet_meals_.size()) diet_meals_.erase(diet_meals_.begin() + static_cast<ptrdiff_t>(i));
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
            my += 20.0f;
        }
        ry += mbox_h + 12.0f;

        // Bottom Area: 14 Key Nutrient % RDA Horizontal Bars (2 clean columns of 7!)
        draw_text(rt, L"NUTRIENT ANALYSIS (% OF RECOMMENDED DAILY ALLOWANCE)", fmt_ui_small_.Get(), D2D1::RectF(rx, ry, rx + rw, ry + 18), theme_.accent_gold);
        ry += 22.0f;
        const int key_n[14] = { 1, 2, 7, 8, 3, 4, 6, 9, 10, 18, 21, 20, 23, 24 };
        const auto& nnames = InterActivitiesEngine::diet_nutrient_names();
        const auto& nunits = InterActivitiesEngine::diet_nutrient_units();
        float cw2 = (rw - 18.0f) * 0.5f;
        float bar_step = std::min(42.0f, (rcard.bottom - 16.0f - ry) / 7.0f);
        for (int idx = 0; idx < 14; ++idx) {
            int k = key_n[idx];
            int col = idx / 7, row = idx % 7;
            float bx = rx + col * (cw2 + 18.0f);
            float by = ry + row * bar_step;
            float pct = (rda[k] > 0.01f) ? (tot[k] / rda[k]) : 0.0f;
            bool is_limit = (k == 3 || k == 4 || k == 6 || k == 23);
            D2D1_COLOR_F bcol = (is_limit && pct > 1.0f) ? rgba(0xEF4444) : (pct >= 0.85f ? rgba(0x22C55E) : (pct >= 0.45f ? theme_.accent_teal : theme_.accent_gold));
            wchar_t lbl[96];
            std::swprintf(lbl, 96, L"%s: %.0f / %.0f %s (%.0f%%)", u8_to_w(nnames[k]).c_str(), tot[k], rda[k], u8_to_w(nunits[k]).c_str(), pct * 100.0f);
            draw_text(rt, lbl, fmt_ui_small_.Get(), D2D1::RectF(bx, by, bx + cw2, by + 16), rgba(0xDCE5F2));
            D2D1_RECT_F trk = D2D1::RectF(bx, by + 18, bx + cw2, by + 28);
            draw_rounded_box(rt, trk, 5.0f, rgba(0x1B2433));
            float fw = cw2 * std::clamp(pct, 0.0f, 1.0f);
            if (fw > 2.0f) draw_rounded_box(rt, D2D1::RectF(bx, by + 18, bx + fw, by + 28), 5.0f, bcol);
        }
        return;
    }

    // ========================================================================
    // 7. COUNTRY FACT BOXES (CFACTBOX.EXE + CFACTDIB.M12 — 40 Nations)
    // ========================================================================
    if (ia_app_ == InteractApp::CountryFactBox) {
        ia.ensure_country_factbox();
        const auto& cts = ia.countries();
        if (cts.empty()) return;
        cfact_sel_ = std::clamp(cfact_sel_, 0, static_cast<int>(cts.size()) - 1);
        const auto& cf = cts[cfact_sel_];

        if (cfact_cached_a_ != cfact_sel_ || cfact_cached_sec_ != cfact_sec_) {
            ia.load_country_section_text(cfact_sel_, cfact_sec_, cfact_paras_a_);
            cfact_cached_a_ = cfact_sel_;
            cfact_cached_sec_ = cfact_sec_;
            cfact_text_scroll_ = 0.0f;
        }

        float lw = 232.0f;
        D2D1_RECT_F lcard = D2D1::RectF(vx, vy, vx + lw, vy + vh);
        D2D1_RECT_F rcard = D2D1::RectF(lcard.right + 14.0f, vy, vx + vw, vy + vh);
        cfact_list_rect_ = lcard;
        draw_rounded_box(rt, lcard, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);
        draw_rounded_box(rt, rcard, 12.0f, rgba(0x141B27), theme_.accent_gold, 1.1f);

        // Left: 40 World Nations
        draw_text(rt, L"40 WORLD NATIONS", fmt_ui_small_.Get(), D2D1::RectF(lcard.left + 12, lcard.top + 10, lcard.right - 12, lcard.top + 28), theme_.accent_gold);
        float ly0 = lcard.top + 34.0f, lh = lcard.bottom - ly0 - 8.0f;
        const float row_h = 27.0f;
        cfact_list_scroll_ = std::clamp(cfact_list_scroll_, 0.0f, std::max(0.0f, cts.size() * row_h - lh + 6.0f));
        rt->PushAxisAlignedClip(D2D1::RectF(lcard.left + 4, ly0, lcard.right - 4, lcard.bottom - 6), D2D1_ANTIALIAS_MODE_ALIASED);
        for (size_t i = 0; i < cts.size(); ++i) {
            float ry = ly0 + i * row_h - cfact_list_scroll_;
            if (ry + row_h < ly0 || ry > lcard.bottom) continue;
            D2D1_RECT_F rr = D2D1::RectF(lcard.left + 8, ry + 1, lcard.right - 8, ry + row_h - 1);
            bool on = (static_cast<int>(i) == cfact_sel_);
            std::string id = "ia_cf_" + std::to_string(i);
            draw_rounded_box(rt, rr, 6.0f, on ? theme_.accent_teal : (is_hovered(id) ? rgba(0x222D40) : rgba(0, 0)));
            draw_text(rt, u8_to_w(cts[i].name), on ? fmt_ui_bold_.Get() : fmt_ui_.Get(),
                      D2D1::RectF(rr.left + 8, rr.top, rr.right - 6, rr.bottom), on ? rgba(0xFFFFFF) : rgba(0xD5DFEC));
            if (rr.bottom > ly0 && rr.top < lcard.bottom - 6) {
                add_hit(collect_hits, D2D1::RectF(rr.left, std::max(ly0, rr.top), rr.right, std::min(lcard.bottom - 6, rr.bottom)), id, [this, i]() {
                    play_ui_click(); cfact_sel_ = static_cast<int>(i);
                    cfact_plate_idx_ = 0; // Plate 1 = Nation's own Flag & Header Banner!
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
            }
        }
        rt->PopAxisAlignedClip();

        // Right: Country Header + 6 Section Tabs + Left Visual Column (.FSM Fractal + .DI$ Flag/Charts) + Right Essay Text!
        float rx = rcard.left + 18.0f, ry = rcard.top + 14.0f, rw = (rcard.right - rcard.left) - 36.0f;
        draw_text(rt, u8_to_w(cf.name), fmt_h1_.Get(), D2D1::RectF(rx, ry, rx + rw - 170, ry + 34), rgba(0xFAF7F0));
        D2D1_RECT_F abtn = D2D1::RectF(rcard.right - 178, ry + 2, rcard.right - 18, ry + 30);
        draw_rounded_box(rt, abtn, 7.0f, is_hovered("ia_cf_art") ? theme_.accent_teal_hover : theme_.accent_teal);
        draw_text(rt, L"Full Encarta Article \u2192", fmt_center_.Get(), abtn, rgba(0xFFFFFF));
        add_hit(collect_hits, abtn, "ia_cf_art", [this, nm = cf.name]() {
            play_ui_click();
            uint32_t tid = db_.find_article_by_title(nm);
            if (tid != 0xFFFFFFFFu) navigate_to_article(tid, true);
        });
        ry += 40.0f;

        // 6 Fact Box Section Tabs
        const auto& snames = InterActivitiesEngine::country_section_names();
        const wchar_t* sshort[6] = { L"General", L"Land & Climate", L"Population", L"Economy", L"Government", L"History" };
        float sw6 = (rw - 25.0f) / 6.0f;
        for (int s = 0; s < 6; ++s) {
            D2D1_RECT_F sr = D2D1::RectF(rx + s * (sw6 + 5), ry, rx + s * (sw6 + 5) + sw6, ry + 28);
            bool on = (cfact_sec_ == s);
            draw_rounded_box(rt, sr, 6.0f, on ? theme_.accent_gold : rgba(0x1C2536));
            draw_text(rt, sshort[s], fmt_center_.Get(), sr, on ? rgba(0x11151C) : rgba(0xDCE5F2));
            add_hit(collect_hits, sr, "ia_cf_s_" + std::to_string(s), [this, s]() { play_ui_click(); cfact_sec_ = s; InvalidateRect(hwnd_, nullptr, FALSE); });
        }
        ry += 38.0f;

        // Split: Left Visual Showcase (1:1 POEM Fractal .FSM Photo + .DI$ Flag/Map/Chart Carousel) | Right Fact Box Essay!
        float vis_w = std::min(300.0f, rw * 0.38f);
        D2D1_RECT_F vbox = D2D1::RectF(rx, ry, rx + vis_w, rcard.bottom - 16.0f);
        cfact_text_rect_ = D2D1::RectF(vbox.right + 16.0f, ry, rx + rw, rcard.bottom - 16.0f);
        draw_rounded_box(rt, vbox, 10.0f, rgba(0x0D131D), rgba(0x28364C), 1.0f);
        draw_rounded_box(rt, cfact_text_rect_, 10.0f, rgba(0x0E141E), rgba(0x28364C), 1.0f);

        // 1:1 POEM Fractal .FSM Country Photo
        float vy_in = vbox.top + 10.0f;
        if (!cf.photo_fsm.empty()) {
            ComPtr<ID2D1Bitmap> fbmp = get_bmp("ia_cf:" + cf.photo_fsm + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_country_image(cf.photo_fsm, out, remaster_2x_);
            });
            if (fbmp) {
                D2D1_SIZE_F fs = fbmp->GetSize();
                float aw = vis_w - 20.0f, ah = 186.0f;
                float s = std::min(aw / std::max(1.0f, fs.width), ah / std::max(1.0f, fs.height));
                float dw = fs.width * s, dh = fs.height * s;
                rt->DrawBitmap(fbmp.Get(), D2D1::RectF(vbox.left + (vis_w - dw) * 0.5f, vy_in, vbox.left + (vis_w + dw) * 0.5f, vy_in + dh),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                vy_in += dh + 10.0f;
            }
        }
        // Interactive .DI$ Flag / Map / Chart Plate Carousel (cycle all 9-10 plates per nation!)
        if (!cf.di_streams.empty()) {
            cfact_plate_idx_ = std::clamp(cfact_plate_idx_, 0, static_cast<int>(cf.di_streams.size()) - 1);
            const std::string& dst_st = cf.di_streams[cfact_plate_idx_];
            ComPtr<ID2D1Bitmap> pbmp = get_bmp("ia_cf:" + dst_st + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_country_image(dst_st, out, remaster_2x_);
            });
            float ph_rem = std::max(80.0f, vbox.bottom - vy_in - 38.0f);
            if (pbmp) {
                D2D1_SIZE_F ps = pbmp->GetSize();
                float aw = vis_w - 20.0f;
                float s = std::min(aw / std::max(1.0f, ps.width), ph_rem / std::max(1.0f, ps.height));
                float dw = ps.width * s, dh = ps.height * s;
                rt->DrawBitmap(pbmp.Get(), D2D1::RectF(vbox.left + (vis_w - dw) * 0.5f, vy_in + (ph_rem - dh) * 0.5f,
                                                       vbox.left + (vis_w + dw) * 0.5f, vy_in + (ph_rem + dh) * 0.5f),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            D2D1_RECT_F bpr = D2D1::RectF(vbox.left + 10, vbox.bottom - 32, vbox.left + 64, vbox.bottom - 8);
            D2D1_RECT_F bnx = D2D1::RectF(vbox.right - 64, vbox.bottom - 32, vbox.right - 10, vbox.bottom - 8);
            draw_rounded_box(rt, bpr, 5.0f, rgba(0x1E293B)); draw_text(rt, L"\u2190", fmt_center_.Get(), bpr, rgba(0xFFFFFF));
            draw_rounded_box(rt, bnx, 5.0f, rgba(0x1E293B)); draw_text(rt, L"\u2192", fmt_center_.Get(), bnx, rgba(0xFFFFFF));
            wchar_t pind[48]; std::swprintf(pind, 48, L"Plate %d / %zu", cfact_plate_idx_ + 1, cf.di_streams.size());
            draw_text(rt, pind, fmt_center_.Get(), D2D1::RectF(bpr.right, vbox.bottom - 32, bnx.left, vbox.bottom - 8), theme_.accent_gold);
            add_hit(collect_hits, bpr, "ia_cf_pp", [this, n = static_cast<int>(cf.di_streams.size())]() { cfact_plate_idx_ = (cfact_plate_idx_ + n - 1) % n; InvalidateRect(hwnd_, nullptr, FALSE); });
            add_hit(collect_hits, bnx, "ia_cf_pn", [this, n = static_cast<int>(cf.di_streams.size())]() { cfact_plate_idx_ = (cfact_plate_idx_ + 1) % n; InvalidateRect(hwnd_, nullptr, FALSE); });
        }

        // Scrollable Fact Box Essay Text
        rt->PushAxisAlignedClip(cfact_text_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
        float tx0 = cfact_text_rect_.left + 16.0f, tw0 = (cfact_text_rect_.right - cfact_text_rect_.left) - 32.0f;
        float ty0 = cfact_text_rect_.top + 14.0f - cfact_text_scroll_;
        draw_text(rt, u8_to_w(snames[cfact_sec_]), fmt_h2_.Get(), D2D1::RectF(tx0, ty0, tx0 + tw0, ty0 + 28), theme_.accent_gold);
        ty0 += 34.0f;
        for (const auto& para : cfact_paras_a_) {
            std::wstring wp = EncartaDatabase::cp1252_to_wide(para);
            ComPtr<IDWriteTextLayout> lay;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(wp.c_str(), static_cast<UINT32>(wp.size()),
                                                            fmt_body_.Get(), tw0, 3000.0f, lay.GetAddressOf()))) {
                lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, 1.38f, 1.05f);
                DWRITE_TEXT_METRICS tm{}; lay->GetMetrics(&tm);
                if (ty0 + tm.height > cfact_text_rect_.top && ty0 < cfact_text_rect_.bottom) {
                    rt->DrawTextLayout(D2D1::Point2F(tx0, ty0), lay.Get(), brush(rt, rgba(0xE2EAF5)));
                }
                ty0 += tm.height + 10.0f;
            }
        }
        float max_cf_sc = std::max(0.0f, (ty0 + cfact_text_scroll_) - cfact_text_rect_.bottom + 24.0f);
        cfact_text_scroll_ = std::clamp(cfact_text_scroll_, 0.0f, max_cf_sc);
        rt->PopAxisAlignedClip();
        return;
    }

    // ========================================================================
    // 8. EXPLORING FRACTALS (WINTREE.EXE + TREEBAG.M12)
    // ========================================================================
    ia.ensure_fractals();
    float ftab_h = 34.0f;
    const wchar_t* ftabs[4] = { L"1. Fractals in Nature (Ferns)", L"2. Mandelbrot Deep-Zoom Lab", L"3. Infinite Complexity (10 Plates)", L"4. Draw Fractal Trees Studio" };
    float ftw = (vw - 24.0f) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        D2D1_RECT_F tr = D2D1::RectF(vx + i * (ftw + 8), vy, vx + i * (ftw + 8) + ftw, vy + ftab_h);
        bool on = (frac_tab_ == i);
        draw_rounded_box(rt, tr, 8.0f, on ? theme_.accent_gold : rgba(0x182130), on ? theme_.accent_gold : rgba(0x2C3B52), 1.0f);
        draw_text(rt, ftabs[i], fmt_center_.Get(), tr, on ? rgba(0x11151C) : rgba(0xD8E3F2));
        add_hit(collect_hits, tr, "ia_fr_t_" + std::to_string(i), [this, i]() { play_ui_click(); frac_tab_ = i; InvalidateRect(hwnd_, nullptr, FALSE); });
    }

    float fby = vy + ftab_h + 12.0f, fbh = vh - ftab_h - 12.0f;

    if (frac_tab_ == 2) {
        // Tab 3: All 10 Authentic 1995 Art Matrix Mandelbrot Magnification Plates Side-by-Side (5x2)!
        D2D1_RECT_F gcard = D2D1::RectF(vx, fby, vx + vw, fby + fbh);
        draw_rounded_box(rt, gcard, 12.0f, rgba(0x131924), rgba(0x2B384E), 1.0f);
        float gx0 = gcard.left + 16, gy0 = gcard.top + 16, gw = (gcard.right - gcard.left) - 32, gh = (gcard.bottom - gcard.top) - 32;
        float cw = (gw - 40.0f) / 5.0f, ch = (gh - 14.0f) / 2.0f;
        const auto& ms = ia.fractals().mand_streams;
        for (size_t i = 0; i < ms.size() && i < 10; ++i) {
            int col = static_cast<int>(i % 5), row = static_cast<int>(i / 5);
            D2D1_RECT_F cr = D2D1::RectF(gx0 + col * (cw + 10), gy0 + row * (ch + 14),
                                         gx0 + col * (cw + 10) + cw, gy0 + row * (ch + 14) + ch);
            draw_rounded_box(rt, cr, 8.0f, rgba(0x0B1018), theme_.accent_gold, 1.0f);
            ComPtr<ID2D1Bitmap> bmp = get_bmp("ia_fr:" + ms[i] + ":1", [&](ImageBGRA& out) {
                return ia.load_fractal_plate(ms[i], out, false);
            });
            if (bmp) {
                rt->DrawBitmap(bmp.Get(), D2D1::RectF(cr.left + 6, cr.top + 6, cr.right - 6, cr.bottom - 26), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            wchar_t ml[32]; std::swprintf(ml, 32, L"Zoom Level %zu / 10", i + 1);
            draw_text(rt, ml, fmt_center_.Get(), D2D1::RectF(cr.left, cr.bottom - 24, cr.right, cr.bottom - 4), theme_.accent_gold);
            add_hit(collect_hits, cr, "ia_fr_g_" + std::to_string(i), [this, i]() {
                play_ui_click(); frac_mand_plate_ = static_cast<int>(i); frac_mand_live_ = false; frac_tab_ = 1; InvalidateRect(hwnd_, nullptr, FALSE);
            });
        }
        return;
    }

    float side_w = 324.0f;
    D2D1_RECT_F stage = D2D1::RectF(vx, fby, vx + vw - side_w - 14.0f, fby + fbh);
    D2D1_RECT_F panel = D2D1::RectF(stage.right + 14.0f, fby, vx + vw, fby + fbh);
    draw_rounded_box(rt, stage, 12.0f, rgba(0x0B1018), theme_.accent_gold, 1.2f);
    draw_rounded_box(rt, panel, 12.0f, rgba(0x141B27), rgba(0x2B384E), 1.0f);
    float px = panel.left + 14.0f, py = panel.top + 14.0f, pw = (panel.right - panel.left) - 28.0f;

    if (frac_tab_ == 0) {
        // Tab 1: Fractals in Nature — 3 Fern Magnifications
        const auto& fs = ia.fractals().fern_streams;
        if (!fs.empty()) {
            frac_fern_lvl_ = std::clamp(frac_fern_lvl_, 0, static_cast<int>(fs.size()) - 1);
            ComPtr<ID2D1Bitmap> fbmp = get_bmp("ia_fr:" + fs[frac_fern_lvl_] + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                return ia.load_fractal_plate(fs[frac_fern_lvl_], out, remaster_2x_);
            });
            if (fbmp) {
                D2D1_SIZE_F sz = fbmp->GetSize();
                float aw = (stage.right - stage.left) - 28, ah = (stage.bottom - stage.top) - 28;
                float s = std::min(aw / std::max(1.0f, sz.width), ah / std::max(1.0f, sz.height));
                float dw = sz.width * s, dh = sz.height * s;
                rt->DrawBitmap(fbmp.Get(), D2D1::RectF(stage.left + ((stage.right - stage.left) - dw) * 0.5f,
                                                       stage.top + ((stage.bottom - stage.top) - dh) * 0.5f,
                                                       stage.left + ((stage.right - stage.left) + dw) * 0.5f,
                                                       stage.top + ((stage.bottom - stage.top) + dh) * 0.5f),
                               1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        draw_text(rt, L"FERN SELF-SIMILARITY", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_gold);
        py += 24.0f;
        const wchar_t* flbls[3] = { L"1x Whole Fern", L"2x Frond Close-up", L"3x Leaflet Detail" };
        for (int i = 0; i < 3; ++i) {
            D2D1_RECT_F br = D2D1::RectF(px, py, px + pw, py + 30);
            draw_rounded_box(rt, br, 6.0f, frac_fern_lvl_ == i ? theme_.accent_teal : rgba(0x1D2636));
            draw_text(rt, flbls[i], fmt_center_.Get(), br, rgba(0xFFFFFF));
            add_hit(collect_hits, br, "ia_fr_fn_" + std::to_string(i), [this, i]() { play_ui_click(); frac_fern_lvl_ = i; InvalidateRect(hwnd_, nullptr, FALSE); });
            py += 36.0f;
        }
        draw_text(rt, EncartaDatabase::cp1252_to_wide(ia.fractals().fern_learn), fmt_caption_.Get(),
                  D2D1::RectF(px, py + 8, px + pw, panel.bottom - 12), rgba(0xC2CFE0));
    } else if (frac_tab_ == 1) {
        // Tab 2: Live Real-Time Mandelbrot Deep-Zoom Renderer OR Authentic 1995 Art Matrix Plates!
        frac_canvas_rect_ = D2D1::RectF(stage.left + 14, stage.top + 14, stage.right - 14, stage.bottom - 42);
        if (frac_mand_live_) {
            if (frac_mand_dirty_ || !frac_mand_img_.valid()) ia_mandelbrot_rebuild();
            if (!frac_mand_bmp_ && frac_mand_img_.valid()) frac_mand_bmp_ = create_d2d_bitmap(rt, frac_mand_img_);
            if (frac_mand_bmp_) {
                rt->DrawBitmap(frac_mand_bmp_.Get(), frac_canvas_rect_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            rt->DrawRectangle(frac_canvas_rect_, brush(rt, theme_.accent_gold), 1.2f);
            wchar_t mmsg[128];
            std::swprintf(mmsg, 128, L"Click anywhere on the Mandelbrot set to zoom 2.5x deeper!  Center: (%.6f, %.6fi)  Zoom: %.1fx",
                          frac_cx_, frac_cy_, 1.45 / std::max(1e-12, frac_scale_));
            draw_text(rt, mmsg, fmt_caption_.Get(), D2D1::RectF(stage.left + 14, stage.bottom - 34, stage.right - 14, stage.bottom - 8), theme_.accent_gold);
        } else {
            const auto& ms = ia.fractals().mand_streams;
            if (!ms.empty()) {
                frac_mand_plate_ = std::clamp(frac_mand_plate_, 0, static_cast<int>(ms.size()) - 1);
                ComPtr<ID2D1Bitmap> pbmp = get_bmp("ia_fr:" + ms[frac_mand_plate_] + ":" + std::to_string(scale), [&](ImageBGRA& out) {
                    return ia.load_fractal_plate(ms[frac_mand_plate_], out, remaster_2x_);
                });
                if (pbmp) {
                    D2D1_SIZE_F ps = pbmp->GetSize();
                    float aw = frac_canvas_rect_.right - frac_canvas_rect_.left, ah = frac_canvas_rect_.bottom - frac_canvas_rect_.top;
                    float s = std::min(aw / std::max(1.0f, ps.width), ah / std::max(1.0f, ps.height));
                    float dw = ps.width * s, dh = ps.height * s;
                    rt->DrawBitmap(pbmp.Get(), D2D1::RectF(frac_canvas_rect_.left + (aw - dw) * 0.5f, frac_canvas_rect_.top + (ah - dh) * 0.5f,
                                                           frac_canvas_rect_.left + (aw + dw) * 0.5f, frac_canvas_rect_.top + (ah + dh) * 0.5f),
                                   1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            }
            draw_text(rt, L"Authentic 1995 Art Matrix Mandelbrot Magnification Plate (TREEBAG.M12)",
                      fmt_caption_.Get(), D2D1::RectF(stage.left + 14, stage.bottom - 34, stage.right - 14, stage.bottom - 8), rgba(0xA4B3C7));
        }

        // Right Controls: Live vs 1995 Plates + Palettes + Zoom Out/Reset + Essay
        draw_text(rt, L"MANDELBROT SET LAB", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_gold);
        py += 22.0f;
        float hb = (pw - 6.0f) * 0.5f;
        D2D1_RECT_F ml = D2D1::RectF(px, py, px + hb, py + 30);
        D2D1_RECT_F mp = D2D1::RectF(px + hb + 6, py, px + pw, py + 30);
        draw_rounded_box(rt, ml, 6.0f, frac_mand_live_ ? theme_.accent_teal : rgba(0x1D2636));
        draw_text(rt, L"Live Deep Zoom", fmt_center_.Get(), ml, rgba(0xFFFFFF));
        add_hit(collect_hits, ml, "ia_fr_ml", [this]() { frac_mand_live_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });
        draw_rounded_box(rt, mp, 6.0f, !frac_mand_live_ ? theme_.accent_gold : rgba(0x1D2636));
        draw_text(rt, L"1995 Plates (10)", fmt_center_.Get(), mp, !frac_mand_live_ ? rgba(0x11151C) : rgba(0xFFFFFF));
        add_hit(collect_hits, mp, "ia_fr_mp", [this]() { frac_mand_live_ = false; InvalidateRect(hwnd_, nullptr, FALSE); });
        py += 38.0f;

        if (frac_mand_live_) {
            D2D1_RECT_F bzo = D2D1::RectF(px, py, px + hb, py + 28);
            D2D1_RECT_F brs = D2D1::RectF(px + hb + 6, py, px + pw, py + 28);
            draw_rounded_box(rt, bzo, 6.0f, rgba(0x1E293B), rgba(0x384B66), 1.0f); draw_text(rt, L"Zoom Out (0.4x)", fmt_center_.Get(), bzo, rgba(0xFFFFFF));
            draw_rounded_box(rt, brs, 6.0f, rgba(0x1E293B), rgba(0x384B66), 1.0f); draw_text(rt, L"Reset View", fmt_center_.Get(), brs, rgba(0xFFFFFF));
            add_hit(collect_hits, bzo, "ia_fr_zo", [this]() { frac_scale_ = std::min(2.2, frac_scale_ * 2.5); frac_mand_dirty_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });
            add_hit(collect_hits, brs, "ia_fr_rs", [this]() { frac_cx_ = -0.55; frac_cy_ = 0.0; frac_scale_ = 1.45; frac_mand_dirty_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });
            py += 36.0f;
            const wchar_t* pals[4] = { L"Cobalt Gold", L"Emerald Fire", L"Obsidian Brass", L"Art Matrix '95" };
            for (int i = 0; i < 4; ++i) {
                int c = i % 2, r = i / 2;
                D2D1_RECT_F pr = D2D1::RectF(px + c * (hb + 6), py + r * 30, px + c * (hb + 6) + hb, py + r * 30 + 25);
                draw_rounded_box(rt, pr, 6.0f, frac_palette_ == i ? theme_.accent_gold : rgba(0x1C2536));
                draw_text(rt, pals[i], fmt_center_.Get(), pr, frac_palette_ == i ? rgba(0x11151C) : rgba(0xDCE5F2));
                add_hit(collect_hits, pr, "ia_fr_pal_" + std::to_string(i), [this, i]() { frac_palette_ = i; frac_mand_dirty_ = true; InvalidateRect(hwnd_, nullptr, FALSE); });
            }
            py += 68.0f;
        } else {
            // 1..10 Art Matrix Plate Buttons
            float bw5 = (pw - 16.0f) / 5.0f;
            for (int i = 0; i < 10; ++i) {
                int c = i % 5, r = i / 5;
                D2D1_RECT_F pr = D2D1::RectF(px + c * (bw5 + 4), py + r * 30, px + c * (bw5 + 4) + bw5, py + r * 30 + 26);
                draw_rounded_box(rt, pr, 5.0f, frac_mand_plate_ == i ? theme_.accent_teal : rgba(0x1C2536));
                draw_text(rt, std::to_wstring(i + 1), fmt_center_.Get(), pr, rgba(0xFFFFFF));
                add_hit(collect_hits, pr, "ia_fr_pl_" + std::to_string(i), [this, i]() { frac_mand_plate_ = i; InvalidateRect(hwnd_, nullptr, FALSE); });
            }
            py += 68.0f;
        }
        draw_text(rt, EncartaDatabase::cp1252_to_wide(ia.fractals().unend_learn), fmt_caption_.Get(),
                  D2D1::RectF(px, py + 4, px + pw, panel.bottom - 12), rgba(0xB8C6D9));
    } else {
        // Tab 4: Interactive Recursive Fractal Tree Studio (`DrawTreesWnd`!)
        frac_canvas_rect_ = D2D1::RectF(stage.left + 14, stage.top + 14, stage.right - 14, stage.bottom - 40);
        draw_rounded_box(rt, frac_canvas_rect_, 10.0f, rgba(0x0D141F), rgba(0x28364C), 1.0f);
        // Subtle horizon floor
        float floor_y = frac_canvas_rect_.bottom - 26.0f;
        rt->DrawLine(D2D1::Point2F(frac_canvas_rect_.left + 16, floor_y), D2D1::Point2F(frac_canvas_rect_.right - 16, floor_y),
                     brush(rt, rgba(0x28384D)), 1.5f);

        rt->PushAxisAlignedClip(frac_canvas_rect_, D2D1_ANTIALIAS_MODE_ALIASED);
        ID2D1SolidColorBrush* tbr = brush(rt, theme_.accent_teal);
        float cw_f = frac_canvas_rect_.right - frac_canvas_rect_.left;
        float ch_f = frac_canvas_rect_.bottom - frac_canvas_rect_.top;
        for (const auto& tr : frac_trees_) {
            draw_recursive_tree(rt, tbr,
                                frac_canvas_rect_.left + tr.x_norm * cw_f,
                                frac_canvas_rect_.top + tr.y_norm * ch_f,
                                tr.len, -1.5707963f,
                                tr.angle_deg * 0.01745329f, tr.ratio, tr.asym * 0.01745329f,
                                tr.depth, tr.depth, tr.hue);
        }
        rt->PopAxisAlignedClip();
        draw_text(rt, L"Click anywhere on the canvas to plant a new recursive fractal tree using your current parameters!",
                  fmt_caption_.Get(), D2D1::RectF(stage.left + 14, stage.bottom - 32, stage.right - 14, stage.bottom - 8), theme_.accent_gold);

        // Right Controls: Parameters + Presets + Clear + TREELERN Essay
        draw_text(rt, L"FRACTAL TREE PARAMETERS", fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw, py + 18), theme_.accent_gold);
        py += 24.0f;
        auto param_row = [&](const std::string& id, const wchar_t* lbl, std::function<void()> dec, std::function<void()> inc) {
            draw_text(rt, lbl, fmt_ui_small_.Get(), D2D1::RectF(px, py, px + pw - 68, py + 24), rgba(0xDCE5F2));
            D2D1_RECT_F bm = D2D1::RectF(px + pw - 64, py, px + pw - 34, py + 24);
            D2D1_RECT_F bp = D2D1::RectF(px + pw - 30, py, px + pw, py + 24);
            draw_rounded_box(rt, bm, 5.0f, rgba(0x1E293B)); draw_text(rt, L"\u2212", fmt_center_.Get(), bm, rgba(0xFFFFFF));
            draw_rounded_box(rt, bp, 5.0f, rgba(0x1E293B)); draw_text(rt, L"+",      fmt_center_.Get(), bp, rgba(0xFFFFFF));
            add_hit(collect_hits, bm, id + "_m", std::move(dec));
            add_hit(collect_hits, bp, id + "_p", std::move(inc));
            py += 30.0f;
        };
        wchar_t buf[64];
        std::swprintf(buf, 64, L"Branch Angle:  %.0f\u00B0", frac_tree_angle_);
        param_row("ft_ang", buf,
                  [this]() { frac_tree_angle_ = std::max(8.0f, frac_tree_angle_ - 4.0f); if (!frac_trees_.empty()) frac_trees_.back().angle_deg = frac_tree_angle_; InvalidateRect(hwnd_, nullptr, FALSE); },
                  [this]() { frac_tree_angle_ = std::min(65.0f, frac_tree_angle_ + 4.0f); if (!frac_trees_.empty()) frac_trees_.back().angle_deg = frac_tree_angle_; InvalidateRect(hwnd_, nullptr, FALSE); });
        std::swprintf(buf, 64, L"Scale Ratio:   %.2f", frac_tree_ratio_);
        param_row("ft_rat", buf,
                  [this]() { frac_tree_ratio_ = std::max(0.50f, frac_tree_ratio_ - 0.03f); if (!frac_trees_.empty()) frac_trees_.back().ratio = frac_tree_ratio_; InvalidateRect(hwnd_, nullptr, FALSE); },
                  [this]() { frac_tree_ratio_ = std::min(0.82f, frac_tree_ratio_ + 0.03f); if (!frac_trees_.empty()) frac_trees_.back().ratio = frac_tree_ratio_; InvalidateRect(hwnd_, nullptr, FALSE); });
        std::swprintf(buf, 64, L"Recursion:     %d levels", frac_tree_depth_);
        param_row("ft_dep", buf,
                  [this]() { frac_tree_depth_ = std::max(3, frac_tree_depth_ - 1); if (!frac_trees_.empty()) frac_trees_.back().depth = frac_tree_depth_; InvalidateRect(hwnd_, nullptr, FALSE); },
                  [this]() { frac_tree_depth_ = std::min(11, frac_tree_depth_ + 1); if (!frac_trees_.empty()) frac_trees_.back().depth = frac_tree_depth_; InvalidateRect(hwnd_, nullptr, FALSE); });
        std::swprintf(buf, 64, L"Wind Lean:     %.0f\u00B0", frac_tree_asym_);
        param_row("ft_asy", buf,
                  [this]() { frac_tree_asym_ = std::max(-20.0f, frac_tree_asym_ - 3.0f); if (!frac_trees_.empty()) frac_trees_.back().asym = frac_tree_asym_; InvalidateRect(hwnd_, nullptr, FALSE); },
                  [this]() { frac_tree_asym_ = std::min(20.0f, frac_tree_asym_ + 3.0f); if (!frac_trees_.empty()) frac_trees_.back().asym = frac_tree_asym_; InvalidateRect(hwnd_, nullptr, FALSE); });

        py += 6.0f;
        float hb = (pw - 6.0f) * 0.5f;
        const wchar_t* tpre[4] = { L"Golden Grove", L"Wind Willow", L"Crown", L"Bonsai" };
        for (int i = 0; i < 4; ++i) {
            int c = i % 2, r = i / 2;
            D2D1_RECT_F pr = D2D1::RectF(px + c * (hb + 6), py + r * 30, px + c * (hb + 6) + hb, py + r * 30 + 25);
            draw_rounded_box(rt, pr, 6.0f, rgba(0x1D283A), theme_.accent_teal, 1.0f);
            draw_text(rt, tpre[i], fmt_center_.Get(), pr, rgba(0xFFFFFF));
            add_hit(collect_hits, pr, "ia_ft_pr_" + std::to_string(i), [this, i]() { play_ui_click(); ia_fractals_preset(i); InvalidateRect(hwnd_, nullptr, FALSE); });
        }
        py += 68.0f;
        D2D1_RECT_F clr = D2D1::RectF(px, py, px + pw, py + 26);
        draw_rounded_box(rt, clr, 6.0f, rgba(0x2B1E22));
        draw_text(rt, L"Clear Forest Canvas", fmt_center_.Get(), clr, rgba(0xF87171));
        add_hit(collect_hits, clr, "ia_ft_clr", [this]() { frac_trees_.clear(); InvalidateRect(hwnd_, nullptr, FALSE); });
        py += 34.0f;

        draw_text(rt, EncartaDatabase::cp1252_to_wide(ia.fractals().tree_learn), fmt_caption_.Get(),
                  D2D1::RectF(px, py, px + pw, panel.bottom - 12), rgba(0xB8C6D9));
    }
}

// ============================================================================
// Milestone 5 Input Handlers (Orbit Drag, PLY2 Hover/Click, Mandelbrot Zoom, Search)
// ============================================================================

bool EncartaApp::m5_on_mouse_move(float x, float y, bool& want_hand, bool& want_ibeam) {
    (void)want_ibeam;
    if (view_mode_ != ViewMode::InterActivities) return false;

    // 1. Orbit drag (Moon position or Velocity Arrow tip!)
    if (ia_app_ == InteractApp::Orbit && orb_drag_mode_ != 0 && orb_stage_dst_.right > orb_stage_dst_.left) {
        float dw = orb_stage_dst_.right - orb_stage_dst_.left;
        float dh = orb_stage_dst_.bottom - orb_stage_dst_.top;
        float ecx = orb_stage_dst_.left + dw * 0.5f, ecy = orb_stage_dst_.top + dh * 0.5f;
        float mscale = std::max(0.1f, dh / 384.0f);
        if (orb_drag_mode_ == 1) {
            orb_mx_ = (x - ecx) / mscale;
            orb_my_ = (y - ecy) / mscale;
            orb_trail_.clear();
            orb_status_ = 0;
        } else if (orb_drag_mode_ == 2) {
            float mpx = ecx + static_cast<float>(orb_mx_) * mscale;
            float mpy = ecy + static_cast<float>(orb_my_) * mscale;
            orb_vx_ = std::clamp(static_cast<double>(x - mpx) / (24.0 * mscale), -6.0, 6.0);
            orb_vy_ = std::clamp(static_cast<double>(y - mpy) / (24.0 * mscale), -6.0, 6.0);
        }
        want_hand = true;
        return true;
    }

    // 2. Ellis Island PLY2 hover
    if (ia_app_ == InteractApp::EllisIsland && ellis_stage_dst_.right > ellis_stage_dst_.left && in_rect(x, y, ellis_stage_dst_)) {
        const auto& ia = db_.interactivities();
        const Ply2File& ply = (ellis_tab_ == 0) ? ia.ellis_what_ply() : (ellis_tab_ == 1 ? ia.ellis_pointof_ply() : ia.ellis_immexp_ply());
        int pw = ply.width > 0 ? static_cast<int>(ply.width) : 592;
        int ph = ply.height > 0 ? static_cast<int>(ply.height) : 340;
        float px = (x - ellis_stage_dst_.left) * pw / (ellis_stage_dst_.right - ellis_stage_dst_.left);
        float py = (y - ellis_stage_dst_.top)  * ph / (ellis_stage_dst_.bottom - ellis_stage_dst_.top);
        int hit = -1;
        for (int i = 0; i < static_cast<int>(ply.objects.size()); ++i) {
            if (ply.objects[i].hit_test(px, py)) { hit = i; break; }
        }
        if (hit >= 0) want_hand = true;
        if (hit != ellis_hover_ply_) { ellis_hover_ply_ = hit; return true; }
    }

    // 3. World Music PLY2 hover
    if (ia_app_ == InteractApp::WorldMusic && wmusic_stage_dst_.right > wmusic_stage_dst_.left && in_rect(x, y, wmusic_stage_dst_)) {
        const auto& ia = db_.interactivities();
        const Ply2File& ply = wmusic_game_mode_ ? ia.music_mapo_ply() : ia.music_explore_ply();
        int pw = ply.width > 0 ? static_cast<int>(ply.width) : 592;
        int ph = ply.height > 0 ? static_cast<int>(ply.height) : 340;
        float px = (x - wmusic_stage_dst_.left) * pw / (wmusic_stage_dst_.right - wmusic_stage_dst_.left);
        float py = (y - wmusic_stage_dst_.top)  * ph / (wmusic_stage_dst_.bottom - wmusic_stage_dst_.top);
        int hit = -1;
        for (int i = 0; i < static_cast<int>(ply.objects.size()); ++i) {
            if (ply.objects[i].hit_test(px, py)) { hit = i; break; }
        }
        if (hit >= 0) want_hand = true;
        if (hit != wmusic_hover_ply_) { wmusic_hover_ply_ = hit; return true; }
    }

    return false;
}

bool EncartaApp::m5_on_lbutton_down(float x, float y) {
    if (view_mode_ != ViewMode::InterActivities) return false;

    // 1. Orbit: drag Moon or Velocity Arrow tip!
    if (ia_app_ == InteractApp::Orbit && orb_stage_dst_.right > orb_stage_dst_.left && in_rect(x, y, orb_stage_dst_)) {
        float dw = orb_stage_dst_.right - orb_stage_dst_.left;
        float dh = orb_stage_dst_.bottom - orb_stage_dst_.top;
        float ecx = orb_stage_dst_.left + dw * 0.5f, ecy = orb_stage_dst_.top + dh * 0.5f;
        float mscale = std::max(0.1f, dh / 384.0f);
        float mpx = ecx + static_cast<float>(orb_mx_) * mscale;
        float mpy = ecy + static_cast<float>(orb_my_) * mscale;
        float vtx = mpx + static_cast<float>(orb_vx_) * 24.0f * mscale;
        float vty = mpy + static_cast<float>(orb_vy_) * 24.0f * mscale;
        float d_tip  = std::hypot(x - vtx, y - vty);
        float d_moon = std::hypot(x - mpx, y - mpy);
        if (d_tip <= 18.0f) {
            orb_drag_mode_ = 2; orb_running_ = false; SetCapture(hwnd_); return true;
        } else if (d_moon <= 24.0f) {
            orb_drag_mode_ = 1; orb_running_ = false; SetCapture(hwnd_); return true;
        }
    }

    // 2. Ellis Island PLY2 click
    if (ia_app_ == InteractApp::EllisIsland && ellis_hover_ply_ >= 0) {
        const auto& ia = db_.interactivities();
        const Ply2File& ply = (ellis_tab_ == 0) ? ia.ellis_what_ply() : (ellis_tab_ == 1 ? ia.ellis_pointof_ply() : ia.ellis_immexp_ply());
        if (ellis_hover_ply_ < static_cast<int>(ply.objects.size())) {
            std::string tag = EncartaDatabase::to_lower_ascii(ply.objects[ellis_hover_ply_].label);
            play_ui_click();
            if (ellis_tab_ == 0) {
                for (size_t i = 0; i < ia.ellis_what_hotspots().size(); ++i) {
                    if (ia.ellis_what_hotspots()[i].ply_tag == tag) {
                        ellis_what_sel_ = static_cast<int>(i);
                        std::vector<uint8_t> b;
                        if (ia.load_ellis_wav(ia.ellis_what_hotspots()[i].wav_stream, b)) audio_.play_wav(b.data(), b.size(), ia.ellis_what_hotspots()[i].title);
                        break;
                    }
                }
            } else if (ellis_tab_ == 1) {
                for (size_t i = 0; i < ia.ellis_origins().size(); ++i) {
                    if (ia.ellis_origins()[i].ply_tag == tag) { ellis_origin_sel_ = static_cast<int>(i); break; }
                }
            } else {
                for (size_t i = 0; i < ia.ellis_stages().size(); ++i) {
                    if (ia.ellis_stages()[i].ply_tag == tag) {
                        ellis_stage_sel_ = static_cast<int>(i);
                        std::vector<uint8_t> b;
                        if (ia.load_ellis_wav(ia.ellis_stages()[i].wav_stream, b)) audio_.play_wav(b.data(), b.size(), ia.ellis_stages()[i].title);
                        break;
                    }
                }
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
    }

    // 3. World Music PLY2 click
    if (ia_app_ == InteractApp::WorldMusic && wmusic_hover_ply_ >= 0) {
        const auto& ia = db_.interactivities();
        const Ply2File& ply = wmusic_game_mode_ ? ia.music_mapo_ply() : ia.music_explore_ply();
        if (wmusic_hover_ply_ < static_cast<int>(ply.objects.size())) {
            std::string tag = EncartaDatabase::to_lower_ascii(ply.objects[wmusic_hover_ply_].label);
            const auto& insts = ia.music_instruments();
            for (size_t i = 0; i < insts.size(); ++i) {
                if ((wmusic_game_mode_ && insts[i].mapo_tag == tag) || (!wmusic_game_mode_ && insts[i].explore_tag == tag)) {
                    if (wmusic_game_mode_) {
                        ++wmusic_game_rounds_;
                        if (static_cast<int>(i) == wmusic_game_target_) {
                            ++wmusic_game_score_;
                            wmusic_game_msg_ = "BULLSEYE! " + insts[i].display_name + " (" + insts[i].region_name + ")!";
                            wmusic_sel_ = static_cast<int>(i);
                        } else {
                            wmusic_game_msg_ = "That's " + insts[i].region_name + " — try another region!";
                        }
                    } else {
                        wmusic_sel_ = static_cast<int>(i);
                        wmusic_ensemble_ = false;
                        std::vector<uint8_t> b;
                        if (ia.load_music_solo_wav(insts[i].solo_wav, b)) audio_.play_wav(b.data(), b.size(), insts[i].display_name + " Solo");
                    }
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return true;
                }
            }
        }
    }

    // 4. Fractals: Mandelbrot click-to-zoom OR Fractal Tree click-to-plant!
    if (ia_app_ == InteractApp::Fractals && frac_canvas_rect_.right > frac_canvas_rect_.left && in_rect(x, y, frac_canvas_rect_)) {
        float fx = (x - frac_canvas_rect_.left) / (frac_canvas_rect_.right - frac_canvas_rect_.left);
        float fy = (y - frac_canvas_rect_.top)  / (frac_canvas_rect_.bottom - frac_canvas_rect_.top);
        if (frac_tab_ == 1 && frac_mand_live_) {
            play_ui_click();
            double aspect = 520.0 / 360.0;
            frac_cx_ = (frac_cx_ - frac_scale_ * aspect) + fx * (frac_scale_ * 2.0 * aspect);
            frac_cy_ = (frac_cy_ - frac_scale_) + fy * (frac_scale_ * 2.0);
            frac_scale_ *= 0.4;
            frac_mand_dirty_ = true;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        } else if (frac_tab_ == 3) {
            play_ui_click();
            FracTreeSpec sp;
            sp.x_norm = fx;
            sp.y_norm = std::clamp(fy, 0.55f, 0.94f);
            sp.len = 66.0f + (1.0f - sp.y_norm) * 60.0f;
            sp.angle_deg = frac_tree_angle_;
            sp.ratio = frac_tree_ratio_;
            sp.asym = frac_tree_asym_;
            sp.depth = frac_tree_depth_;
            sp.hue = static_cast<int>(frac_trees_.size() % 3);
            if (frac_trees_.size() >= 10) frac_trees_.erase(frac_trees_.begin());
            frac_trees_.push_back(sp);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
    }
    return false;
}

bool EncartaApp::m5_on_lbutton_up(float x, float y) {
    (void)x; (void)y;
    if (orb_drag_mode_ != 0) {
        orb_drag_mode_ = 0;
        orb_running_ = true;
        ReleaseCapture();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    return false;
}

bool EncartaApp::m5_on_mouse_wheel(float x, float y, float step) {
    if (view_mode_ == ViewMode::Dictionary && in_rect(x, y, dict_body_rect_)) {
        dict_body_scroll_ = std::max(0.0f, dict_body_scroll_ + step);
        return true;
    }
    if (view_mode_ == ViewMode::InterActivities) {
        if (ia_app_ == InteractApp::Languages && in_rect(x, y, lang_list_rect_)) {
            lang_list_scroll_ = std::max(0.0f, lang_list_scroll_ + step); return true;
        }
        if (ia_app_ == InteractApp::PopClim && in_rect(x, y, popclim_list_rect_)) {
            popclim_list_scroll_ = std::max(0.0f, popclim_list_scroll_ + step); return true;
        }
        if (ia_app_ == InteractApp::Diet && in_rect(x, y, diet_food_rect_)) {
            diet_food_scroll_ = std::max(0.0f, diet_food_scroll_ + step); return true;
        }
        if (ia_app_ == InteractApp::CountryFactBox) {
            if (in_rect(x, y, cfact_list_rect_)) { cfact_list_scroll_ = std::max(0.0f, cfact_list_scroll_ + step); return true; }
            if (in_rect(x, y, cfact_text_rect_)) { cfact_text_scroll_ = std::max(0.0f, cfact_text_scroll_ + step); return true; }
        }
        if (ia_app_ == InteractApp::EllisIsland && in_rect(x, y, ellis_text_rect_)) {
            ellis_text_scroll_ = std::max(0.0f, ellis_text_scroll_ + step); return true;
        }
    }
    return false;
}

bool EncartaApp::m5_on_char(wchar_t ch) {
    if (dict_search_focused_) {
        if (ch == L'\b') {
            if (!dict_query_.empty()) { dict_query_.pop_back(); InvalidateRect(hwnd_, nullptr, FALSE); }
        } else if (ch == L'\r') {
            play_ui_click();
            dict_lookup(w_to_u8(dict_query_), dict_book_);
        } else if (ch >= 32 && ch != 127) {
            dict_query_.push_back(ch);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return true;
    }
    if (diet_search_focused_) {
        if (ch == L'\b') {
            if (!diet_search_.empty()) { diet_search_.pop_back(); ia_diet_refresh_filter(); InvalidateRect(hwnd_, nullptr, FALSE); }
        } else if (ch >= 32 && ch != 127) {
            diet_search_.push_back(ch);
            ia_diet_refresh_filter();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return true;
    }
    return false;
}

bool EncartaApp::m5_on_keydown(WPARAM vk) {
    if (view_mode_ == ViewMode::InterActivities && ia_app_ == InteractApp::Orbit && vk == VK_SPACE) {
        orb_running_ = !orb_running_;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    return false;
}

} // namespace encarta::ui
