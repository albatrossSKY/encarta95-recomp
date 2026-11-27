#pragma once

#include <d2d1.h>
#include <cstdint>

namespace encarta::ui {

inline D2D1_COLOR_F rgba(uint32_t hex, float a = 1.0f) {
    return D2D1::ColorF(
        ((hex >> 16) & 0xFF) / 255.0f,
        ((hex >> 8) & 0xFF) / 255.0f,
        (hex & 0xFF) / 255.0f,
        a
    );
}

struct ThemePalette {
    // Shell chrome (Modernized 1995 Encarta obsidian & brass/teal heritage)
    D2D1_COLOR_F chrome_bg;
    D2D1_COLOR_F chrome_elevated;
    D2D1_COLOR_F sidebar_bg;
    D2D1_COLOR_F sidebar_hover;
    D2D1_COLOR_F sidebar_active;
    D2D1_COLOR_F border;
    D2D1_COLOR_F chrome_text;
    D2D1_COLOR_F chrome_muted;

    // Signature Encarta 95 accents
    D2D1_COLOR_F accent_teal;
    D2D1_COLOR_F accent_teal_hover;
    D2D1_COLOR_F accent_gold;
    D2D1_COLOR_F accent_crimson;

    // Reading stage (Parchment Light or Obsidian Dark)
    D2D1_COLOR_F page_bg;
    D2D1_COLOR_F card_bg;
    D2D1_COLOR_F card_border;
    D2D1_COLOR_F text_primary;
    D2D1_COLOR_F text_secondary;
    D2D1_COLOR_F text_heading;
    D2D1_COLOR_F text_link;
    D2D1_COLOR_F text_link_hover;
    float watermark_opacity;
};

inline ThemePalette make_theme(bool dark_reading) {
    ThemePalette t{};
    t.chrome_bg         = rgba(0x10141B);
    t.chrome_elevated   = rgba(0x1B222D);
    t.sidebar_bg        = rgba(0x141922);
    t.sidebar_hover     = rgba(0x1F2735);
    t.sidebar_active    = rgba(0x1B3B3A);
    t.border            = rgba(0x283242);
    t.chrome_text       = rgba(0xECEFF4);
    t.chrome_muted      = rgba(0x8E9BAE);

    t.accent_teal       = rgba(0x1FA696);
    t.accent_teal_hover = rgba(0x29C4B1);
    t.accent_gold       = rgba(0xDFAD52);
    t.accent_crimson    = rgba(0xC95252);

    if (!dark_reading) {
        // Warm archival parchment inspired by classic Encarta 95 print-book clarity
        t.page_bg           = rgba(0xFAF7F0);
        t.card_bg           = rgba(0xF2EDE2);
        t.card_border       = rgba(0xDFD7C6);
        t.text_primary      = rgba(0x1D2228);
        t.text_secondary    = rgba(0x5A6370);
        t.text_heading      = rgba(0x0E524B);
        t.text_link         = rgba(0x0F6E65);
        t.text_link_hover   = rgba(0x189A8C);
        t.watermark_opacity = 0.24f;
    } else {
        // Sleek nocturnal archival mode for modern OLED/high-DPI monitors
        t.page_bg           = rgba(0x171C24);
        t.card_bg           = rgba(0x1E2530);
        t.card_border       = rgba(0x2E3848);
        t.text_primary      = rgba(0xE5E9F0);
        t.text_secondary    = rgba(0x9BA7B8);
        t.text_heading      = rgba(0xE8BD6C);
        t.text_link         = rgba(0x36C9B8);
        t.text_link_hover   = rgba(0x5EEAD4);
        t.watermark_opacity = 0.09f;
    }
    return t;
}

// Category accent colors for the 9 Encarta 95 subject areas
inline D2D1_COLOR_F category_color(int cat_num) {
    switch (cat_num) {
        case 1: return rgba(0x3B82F6); // Physical Science & Technology (Sapphire)
        case 2: return rgba(0x22C55E); // Life Science (Emerald)
        case 3: return rgba(0x14B8A6); // Geography (Teal)
        case 4: return rgba(0xD97706); // History (Amber/Bronze)
        case 5: return rgba(0xA855F7); // Social Science (Amethyst)
        case 6: return rgba(0xEC4899); // Religion & Philosophy (Rose)
        case 7: return rgba(0xEAB308); // Art, Language & Literature (Gold)
        case 8: return rgba(0xF43F5E); // Performing Arts (Crimson)
        case 9: return rgba(0x06B6D4); // Sports, Games, Hobbies & Pets (Cyan)
        default: return rgba(0x1FA696);
    }
}

} // namespace encarta::ui
