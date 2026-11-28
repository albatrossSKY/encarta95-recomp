#pragma once

// Text layout for the Blend2D backend: HarfBuzz shaping, font fallback, line
// wrapping, ellipsis, styled ranges and hit testing.

#include "gfx/canvas.h"

#include <blend2d/blend2d.h>

#include <filesystem>
#include <map>
#include <optional>
#include <unordered_map>

struct hb_font_t;

namespace encarta::gfx {

struct FontFace {
    std::string family; // lower case
    FontWeight weight = FontWeight::Normal;
    bool italic = false;
    std::shared_ptr<std::vector<uint8_t>> bytes;
    BLFontData data;
    BLFontFace face;
    hb_font_t* shaper = nullptr; // in font design units
    float units_per_em = 1000.0f;
    std::unordered_map<float, BLFont> sizes;

    ~FontFace();
    bool has_glyph(uint32_t codepoint) const;
    const BLFont& at_size(float size);
};

class FontLibrary {
public:
    // Loads the bundled fonts from dir. False if the primary UI font is missing.
    bool load(const std::filesystem::path& dir);
    bool add_memory_font(const std::vector<uint8_t>& truetype);

    // Best face for a family name as the UI knows it ("Segoe UI", "Georgia", disc fonts).
    FontFace* match(const std::string& family, FontWeight weight, bool italic) const;
    // preferred if it covers codepoint, otherwise the first fallback that does.
    FontFace* for_codepoint(FontFace* preferred, uint32_t codepoint) const;

private:
    FontFace* add(std::vector<uint8_t> bytes, const std::string& family, FontWeight weight, bool italic);

    std::vector<std::unique_ptr<FontFace>> faces_;
    std::vector<FontFace*> fallbacks_;
};

class Blend2DTextFormat final : public TextFormat {
public:
    TextFormatDesc desc;
    std::string family; // UTF-8
};

class Blend2DTextLayout final : public TextLayout {
public:
    Blend2DTextLayout(const FontLibrary& fonts, std::wstring text, const Blend2DTextFormat& format,
                      float max_width, float max_height);

    void set_line_spacing(float spacing, float baseline) override;
    void set_font_family(const std::wstring& family, TextRange range) override;
    void set_font_weight(FontWeight weight, TextRange range) override;
    void set_font_style(FontStyle style, TextRange range) override;
    void set_underline(bool underline, TextRange range) override;
    void set_color(Color color, TextRange range) override;
    TextMetrics metrics() const override;
    TextHit hit_test_point(float x, float y) const override;

    // Paints with the layout box's top-left corner at origin.
    void paint(BLContext& ctx, PointF origin, Color default_color) const;
    size_t line_count() const;

private:
    struct CharStyle {
        int family = 0; // index into families_
        FontWeight weight = FontWeight::Normal;
        bool italic = false;
        bool underline = false;
        std::optional<Color> color;
    };
    struct Glyph {
        uint32_t id = 0;
        int x_offset = 0, y_offset = 0, x_advance = 0; // design units
    };
    struct Cluster {
        uint32_t text_start = 0;
        uint32_t text_end = 0;
        float advance = 0.0f;
        uint32_t glyph_begin = 0;
        uint32_t glyph_end = 0;
        FontFace* face = nullptr;
        bool synthetic_italic = false;
        bool is_space = false;
        bool is_newline = false;
        bool break_after = false;
    };
    struct Line {
        uint32_t begin = 0, end = 0; // cluster indices
        float width = 0.0f;          // without trailing spaces
        float top = 0.0f, height = 0.0f, baseline = 0.0f;
    };

    template <class Fn>
    void apply(TextRange range, Fn&& fn);
    void ensure_layout() const;
    void shape() const;
    void shape_run(uint32_t start, uint32_t end, FontFace* face, bool synthetic_italic) const;
    void break_lines() const;
    void apply_ellipsis() const;
    float line_x(const Line& line) const;

    const FontLibrary& fonts_;
    std::wstring text_;
    TextFormatDesc desc_;
    std::vector<std::string> families_;
    std::vector<CharStyle> styles_;
    float max_width_ = 0.0f;
    float max_height_ = 0.0f;
    float spacing_ = 1.0f;
    float baseline_factor_ = 1.0f;

    mutable bool dirty_ = true;
    mutable std::vector<Glyph> glyphs_;
    mutable std::vector<Cluster> clusters_;
    mutable std::vector<Line> lines_;
};

class Blend2DTextSystem final : public TextSystem {
public:
    bool init(const std::filesystem::path& font_dir) { return fonts_.load(font_dir); }

    void add_font(const std::vector<uint8_t>& truetype) override;
    TextFormatPtr create_format(const TextFormatDesc& desc) override;
    TextLayoutPtr create_layout(const std::wstring& text, const TextFormat& format,
                                float max_width, float max_height) override;

    // Cached layout for single-style draw_text calls, which repeat every frame.
    std::shared_ptr<Blend2DTextLayout> cached_layout(const std::wstring& text, const Blend2DTextFormat& format,
                                                     float max_width, float max_height);

private:
    FontLibrary fonts_;
    std::map<std::tuple<const TextFormat*, int, int, std::wstring>, std::shared_ptr<Blend2DTextLayout>> cache_;
};

} // namespace encarta::gfx
