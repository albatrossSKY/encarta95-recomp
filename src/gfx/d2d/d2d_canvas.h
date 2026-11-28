#pragma once

// Direct2D / DirectWrite implementation of the gfx interfaces.

#include "gfx/canvas.h"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace encarta::gfx {

class D2DCanvas final : public Canvas {
public:
    D2DCanvas(ID2D1Factory* factory, ID2D1RenderTarget* rt) : factory_(factory), rt_(rt) {}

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
    // One solid brush, recoloured for each primitive.
    ID2D1SolidColorBrush* brush(Color color);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> polygon(const std::vector<PointF>& points);

    ID2D1Factory* factory_;
    ID2D1RenderTarget* rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
};

class D2DTextSystem final : public TextSystem {
public:
    bool init();
    TextFormatPtr create_format(const TextFormatDesc& desc) override;
    TextLayoutPtr create_layout(const std::wstring& text, const TextFormat& format,
                                float max_width, float max_height) override;

private:
    Microsoft::WRL::ComPtr<IDWriteFactory> factory_;
};

// Software render target into a WIC bitmap.
class D2DOffscreenCanvas final : public OffscreenCanvas {
public:
    bool init(ID2D1Factory* factory, IWICImagingFactory* wic, int px_width, int px_height, float dpi);
    Canvas& begin() override;
    bool end() override;
    bool save_png(const std::filesystem::path& path) override;

private:
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_;
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap_;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> rt_;
    std::unique_ptr<D2DCanvas> canvas_;
};

} // namespace encarta::gfx
