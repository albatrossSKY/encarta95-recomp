#pragma once

// Blend2D implementation of gfx::Canvas (Linux and macOS).

#include "gfx/blend2d/text_engine.h"

namespace encarta::gfx {

class Blend2DCanvas final : public Canvas {
public:
    explicit Blend2DCanvas(Blend2DTextSystem& text) : text_(text) {}

    // Draws into image (premultiplied BGRA); coordinates are DIPs scaled by dpi/96.
    void begin(BLImage& image, float dpi);
    void end();

    void clear(Color color) override;
    void fill_rect(RectF rect, Color color) override;
    void draw_rect(RectF rect, Color color, float stroke_width) override;
    void fill_rounded_rect(RectF rect, float radius_x, float radius_y, Color color) override;
    void draw_rounded_rect(RectF rect, float radius_x, float radius_y, Color color, float stroke_width) override;
    void fill_ellipse(Ellipse ellipse, Color color) override;
    void draw_ellipse(Ellipse ellipse, Color color, float stroke_width) override;
    void draw_line(PointF p0, PointF p1, Color color, float stroke_width) override;
    void fill_polygon(const std::vector<PointF>& points, Color color) override;
    void draw_polygon(const std::vector<PointF>& points, Color color, float stroke_width) override;
    void push_clip(RectF rect, AntialiasMode mode) override;
    void pop_clip() override;
    BitmapPtr create_bitmap(const ImageBGRA& image) override;
    void draw_bitmap(const Bitmap* bitmap, RectF dst, float opacity) override;
    void draw_text(const std::wstring& text, const TextFormat* format, RectF rect, Color color) override;
    void draw_layout(PointF origin, const TextLayout* layout, Color default_color, bool color_fonts) override;

private:
    Blend2DTextSystem& text_;
    BLContext ctx_;
};

class Blend2DOffscreenCanvas final : public OffscreenCanvas {
public:
    Blend2DOffscreenCanvas(Blend2DTextSystem& text) : canvas_(text) {}
    bool init(int px_width, int px_height, float dpi);
    Canvas& begin() override;
    bool end() override;
    bool save_png(const std::filesystem::path& path) override;

private:
    BLImage image_;
    Blend2DCanvas canvas_;
    float dpi_ = 96.0f;
};

} // namespace encarta::gfx
