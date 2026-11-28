#include "gfx/blend2d/blend2d_canvas.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace encarta::gfx {

namespace {

BLRgba32 rgba(Color c) {
    auto u8 = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return BLRgba32(u8(c.r), u8(c.g), u8(c.b), u8(c.a));
}
BLRect rect_of(RectF r) { return BLRect(r.left, r.top, r.right - r.left, r.bottom - r.top); }
bool is_empty(RectF r) { return r.right <= r.left || r.bottom <= r.top; }
BLEllipse ellipse_of(Ellipse e) { return BLEllipse(e.center.x, e.center.y, e.radius_x, e.radius_y); }

class Blend2DBitmap final : public Bitmap {
public:
    BLImage image;
    SizeF size() const override { return {static_cast<float>(image.width()), static_cast<float>(image.height())}; }
};

} // namespace

void Blend2DCanvas::begin(BLImage& image, float dpi) {
    ctx_.begin(image);
    ctx_.scale(dpi / 96.0f);
}

void Blend2DCanvas::end() { ctx_.end(); }

void Blend2DCanvas::clear(Color color) { ctx_.fill_all(rgba(color)); }

void Blend2DCanvas::fill_rect(RectF rect, Color color) {
    if (!is_empty(rect)) ctx_.fill_rect(rect_of(rect), rgba(color));
}

void Blend2DCanvas::draw_rect(RectF rect, Color color, float stroke_width) {
    ctx_.set_stroke_width(stroke_width);
    ctx_.stroke_rect(rect_of(rect), rgba(color));
}

void Blend2DCanvas::fill_rounded_rect(RectF rect, float radius_x, float radius_y, Color color) {
    if (!is_empty(rect)) ctx_.fill_round_rect(BLRoundRect(rect_of(rect), radius_x, radius_y), rgba(color));
}

void Blend2DCanvas::draw_rounded_rect(RectF rect, float radius_x, float radius_y, Color color, float stroke_width) {
    if (is_empty(rect)) return;
    ctx_.set_stroke_width(stroke_width);
    ctx_.stroke_round_rect(BLRoundRect(rect_of(rect), radius_x, radius_y), rgba(color));
}

void Blend2DCanvas::fill_ellipse(Ellipse ellipse, Color color) { ctx_.fill_ellipse(ellipse_of(ellipse), rgba(color)); }

void Blend2DCanvas::draw_ellipse(Ellipse ellipse, Color color, float stroke_width) {
    ctx_.set_stroke_width(stroke_width);
    ctx_.stroke_ellipse(ellipse_of(ellipse), rgba(color));
}

void Blend2DCanvas::draw_line(PointF p0, PointF p1, Color color, float stroke_width) {
    ctx_.set_stroke_width(stroke_width);
    ctx_.stroke_line(BLPoint(p0.x, p0.y), BLPoint(p1.x, p1.y), rgba(color));
}

void Blend2DCanvas::fill_polygon(const std::vector<PointF>& points, Color color) {
    if (points.size() < 3) return;
    std::vector<BLPoint> pts;
    for (const PointF& p : points) pts.emplace_back(p.x, p.y);
    ctx_.fill_polygon(pts.data(), pts.size(), rgba(color));
}

void Blend2DCanvas::draw_polygon(const std::vector<PointF>& points, Color color, float stroke_width) {
    if (points.size() < 3) return;
    std::vector<BLPoint> pts;
    for (const PointF& p : points) pts.emplace_back(p.x, p.y);
    ctx_.set_stroke_width(stroke_width);
    ctx_.stroke_polygon(pts.data(), pts.size(), rgba(color));
}

void Blend2DCanvas::push_clip(RectF rect, AntialiasMode) {
    ctx_.save();
    ctx_.clip_to_rect(is_empty(rect) ? BLRect(0, 0, 0, 0) : rect_of(rect));
}

void Blend2DCanvas::pop_clip() { ctx_.restore(); }

BitmapPtr Blend2DCanvas::create_bitmap(const ImageBGRA& img) {
    if (!img.valid()) return nullptr;
    auto bmp = std::make_shared<Blend2DBitmap>();
    BLImageData data;
    if (bmp->image.create(img.width, img.height, BL_FORMAT_PRGB32) != BL_SUCCESS ||
        bmp->image.make_mutable(&data) != BL_SUCCESS) {
        return nullptr;
    }
    for (int y = 0; y < img.height; ++y) {
        std::memcpy(static_cast<uint8_t*>(data.pixel_data) + y * data.stride,
                    img.pixels.data() + static_cast<size_t>(y) * img.width * 4, static_cast<size_t>(img.width) * 4);
    }
    return bmp;
}

void Blend2DCanvas::draw_bitmap(const Bitmap* bitmap, RectF dst, float opacity) {
    if (!bitmap || is_empty(dst)) return;
    ctx_.set_global_alpha(opacity);
    ctx_.blit_image(rect_of(dst), static_cast<const Blend2DBitmap*>(bitmap)->image);
    ctx_.set_global_alpha(1.0);
}

void Blend2DCanvas::draw_text(const std::wstring& text, const TextFormat* format, RectF rect, Color color) {
    if (!format || text.empty() || is_empty(rect)) return;
    auto layout = text_.cached_layout(text, *static_cast<const Blend2DTextFormat*>(format),
                                      rect.right - rect.left, rect.bottom - rect.top);
    ctx_.save();
    ctx_.clip_to_rect(rect_of(rect));
    layout->paint(ctx_, PointF{rect.left, rect.top}, color);
    ctx_.restore();
}

void Blend2DCanvas::draw_layout(PointF origin, const TextLayout* layout, Color default_color, bool) {
    // Emoji always render monochrome here, so color_fonts has no effect.
    if (layout) static_cast<const Blend2DTextLayout*>(layout)->paint(ctx_, origin, default_color);
}

bool Blend2DOffscreenCanvas::init(int px_width, int px_height, float dpi) {
    dpi_ = dpi;
    return image_.create(px_width, px_height, BL_FORMAT_PRGB32) == BL_SUCCESS;
}

Canvas& Blend2DOffscreenCanvas::begin() {
    canvas_.begin(image_, dpi_);
    return canvas_;
}

bool Blend2DOffscreenCanvas::end() {
    canvas_.end();
    return true;
}

// Screenshots are opaque, so premultiplied and straight alpha are the same.
bool Blend2DOffscreenCanvas::save_png(const std::filesystem::path& path) {
    BLImageData data;
    if (image_.get_data(&data) != BL_SUCCESS) return false;
    const int w = data.size.w, h = data.size.h;
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = static_cast<const uint8_t*>(data.pixel_data) + y * data.stride;
        uint8_t* dst = rgba.data() + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < w; ++x, src += 4, dst += 4) {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = src[3];
        }
    }
    std::ofstream file(path, std::ios::binary);
    if (!file) return false;
    auto write = [](void* ctx, void* bytes, int size) {
        static_cast<std::ofstream*>(ctx)->write(static_cast<const char*>(bytes), size);
    };
    return stbi_write_png_to_func(write, &file, w, h, 4, rgba.data(), w * 4) != 0 && file.good();
}

} // namespace encarta::gfx
