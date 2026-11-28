#pragma once

// Platform-neutral 2D drawing and text interfaces used by the UI.
// Implementations: gfx/d2d (Direct2D + DirectWrite on Windows).

#include "core/media_decoders.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace encarta::gfx {

// Plain value types. All coordinates are device-independent pixels (1/96 inch).
struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;
};

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

struct SizeF {
    float width = 0.0f;
    float height = 0.0f;
};

struct RectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};

struct Ellipse {
    PointF center;
    float radius_x = 0.0f;
    float radius_y = 0.0f;
};

enum class AntialiasMode { Aliased, PerPrimitive };

enum class FontWeight { Normal = 400, SemiBold = 600, Bold = 700 };
enum class FontStyle { Normal, Italic };
enum class TextAlign { Leading, Center };
enum class ParagraphAlign { Near, Center };

struct TextRange {
    uint32_t start = 0;
    uint32_t length = 0;
};

struct TextMetrics {
    float width = 0.0f;
    float height = 0.0f;
};

struct TextHit {
    bool inside = false;
    uint32_t text_position = 0;
};

// Device-bound image, created by a Canvas from premultiplied BGRA pixels.
class Bitmap {
public:
    virtual ~Bitmap() = default;
    virtual SizeF size() const = 0;
};
using BitmapPtr = std::shared_ptr<Bitmap>;

class TextFormat {
public:
    virtual ~TextFormat() = default;
};
using TextFormatPtr = std::shared_ptr<TextFormat>;

// A block of wrapped text with per-range styling.
class TextLayout {
public:
    virtual ~TextLayout() = default;
    // Proportional line spacing: spacing and baseline are multiples of the font's defaults.
    virtual void set_line_spacing(float spacing, float baseline) = 0;
    virtual void set_font_family(const std::wstring& family, TextRange range) = 0;
    virtual void set_font_weight(FontWeight weight, TextRange range) = 0;
    virtual void set_font_style(FontStyle style, TextRange range) = 0;
    virtual void set_underline(bool underline, TextRange range) = 0;
    // Setting the same range again replaces its colour.
    virtual void set_color(Color color, TextRange range) = 0;
    virtual TextMetrics metrics() const = 0;
    virtual TextHit hit_test_point(float x, float y) const = 0;
};
using TextLayoutPtr = std::shared_ptr<TextLayout>;

struct TextFormatDesc {
    std::wstring family;
    float size = 12.0f;
    FontWeight weight = FontWeight::Normal;
    FontStyle style = FontStyle::Normal;
    TextAlign align = TextAlign::Leading;
    ParagraphAlign paragraph_align = ParagraphAlign::Near;
    bool single_line_ellipsis = false; // no wrapping; trim overflow with "…"
};

class TextSystem {
public:
    virtual ~TextSystem() = default;
    // Makes a font available by its family name (the disc's MSREF fonts).
    virtual void add_font(const std::vector<uint8_t>& /*truetype*/) {}
    virtual TextFormatPtr create_format(const TextFormatDesc& desc) = 0;
    virtual TextLayoutPtr create_layout(const std::wstring& text, const TextFormat& format,
                                        float max_width, float max_height) = 0;
};

class Canvas {
public:
    virtual ~Canvas() = default;

    virtual void clear(Color color) = 0;
    virtual void fill_rect(RectF rect, Color color) = 0;
    virtual void draw_rect(RectF rect, Color color, float stroke_width = 1.0f) = 0;
    virtual void fill_rounded_rect(RectF rect, float radius_x, float radius_y, Color color) = 0;
    virtual void draw_rounded_rect(RectF rect, float radius_x, float radius_y, Color color, float stroke_width = 1.0f) = 0;
    virtual void fill_ellipse(Ellipse ellipse, Color color) = 0;
    virtual void draw_ellipse(Ellipse ellipse, Color color, float stroke_width = 1.0f) = 0;
    virtual void draw_line(PointF p0, PointF p1, Color color, float stroke_width = 1.0f) = 0;
    // Closed polygon.
    virtual void fill_polygon(const std::vector<PointF>& points, Color color) = 0;
    virtual void draw_polygon(const std::vector<PointF>& points, Color color, float stroke_width = 1.0f) = 0;

    virtual void push_clip(RectF rect, AntialiasMode mode) = 0;
    virtual void pop_clip() = 0;

    virtual BitmapPtr create_bitmap(const ImageBGRA& image) = 0;
    // Draws the whole bitmap scaled into dst with linear filtering.
    virtual void draw_bitmap(const Bitmap* bitmap, RectF dst, float opacity = 1.0f) = 0;

    // Single text block clipped to rect.
    virtual void draw_text(const std::wstring& text, const TextFormat* format, RectF rect, Color color) = 0;
    // Ranges without their own colour use default_color.
    virtual void draw_layout(PointF origin, const TextLayout* layout, Color default_color, bool color_fonts = false) = 0;
};

// Canvas that renders into memory, for --screenshot.
class OffscreenCanvas {
public:
    virtual ~OffscreenCanvas() = default;
    virtual Canvas& begin() = 0;
    virtual bool end() = 0;
    virtual bool save_png(const std::filesystem::path& path) = 0;
};

} // namespace encarta::gfx
