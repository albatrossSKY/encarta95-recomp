#include "gfx/d2d/d2d_canvas.h"

#include <utility>

using Microsoft::WRL::ComPtr;

namespace encarta::gfx {

namespace {

D2D1_COLOR_F to_d2d(Color c) { return D2D1::ColorF(c.r, c.g, c.b, c.a); }
D2D1_RECT_F to_d2d(RectF r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }
D2D1_POINT_2F to_d2d(PointF p) { return D2D1::Point2F(p.x, p.y); }
D2D1_ELLIPSE to_d2d(Ellipse e) { return D2D1::Ellipse(to_d2d(e.center), e.radius_x, e.radius_y); }
DWRITE_TEXT_RANGE to_dwrite(TextRange r) { return DWRITE_TEXT_RANGE{r.start, r.length}; }

DWRITE_FONT_WEIGHT to_dwrite(FontWeight w) {
    switch (w) {
        case FontWeight::SemiBold: return DWRITE_FONT_WEIGHT_SEMI_BOLD;
        case FontWeight::Bold: return DWRITE_FONT_WEIGHT_BOLD;
        default: return DWRITE_FONT_WEIGHT_NORMAL;
    }
}

DWRITE_FONT_STYLE to_dwrite(FontStyle s) {
    return s == FontStyle::Italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
}

class D2DBitmap final : public Bitmap {
public:
    explicit D2DBitmap(ComPtr<ID2D1Bitmap> bmp) : bmp_(std::move(bmp)) {}
    SizeF size() const override {
        D2D1_SIZE_F s = bmp_->GetSize();
        return {s.width, s.height};
    }
    ID2D1Bitmap* get() const { return bmp_.Get(); }

private:
    ComPtr<ID2D1Bitmap> bmp_;
};

class D2DTextFormat final : public TextFormat {
public:
    explicit D2DTextFormat(ComPtr<IDWriteTextFormat> fmt) : fmt_(std::move(fmt)) {}
    IDWriteTextFormat* get() const { return fmt_.Get(); }

private:
    ComPtr<IDWriteTextFormat> fmt_;
};

class D2DTextLayout final : public TextLayout {
public:
    explicit D2DTextLayout(ComPtr<IDWriteTextLayout> layout) : layout_(std::move(layout)) {}

    void set_line_spacing(float spacing, float baseline) override {
        layout_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_PROPORTIONAL, spacing, baseline);
    }
    void set_font_family(const std::wstring& family, TextRange range) override {
        layout_->SetFontFamilyName(family.c_str(), to_dwrite(range));
    }
    void set_font_weight(FontWeight weight, TextRange range) override {
        layout_->SetFontWeight(to_dwrite(weight), to_dwrite(range));
    }
    void set_font_style(FontStyle style, TextRange range) override {
        layout_->SetFontStyle(to_dwrite(style), to_dwrite(range));
    }
    void set_underline(bool underline, TextRange range) override {
        layout_->SetUnderline(underline ? TRUE : FALSE, to_dwrite(range));
    }
    void set_color(Color color, TextRange range) override {
        for (auto& [c, r] : colors_) {
            if (r.start == range.start && r.length == range.length) {
                c = color;
                return;
            }
        }
        colors_.emplace_back(color, range);
    }
    TextMetrics metrics() const override {
        DWRITE_TEXT_METRICS tm{};
        layout_->GetMetrics(&tm);
        return {tm.width, tm.height};
    }
    TextHit hit_test_point(float x, float y) const override {
        BOOL trailing = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS htm{};
        if (FAILED(layout_->HitTestPoint(x, y, &trailing, &inside, &htm))) return {};
        return {inside != FALSE, htm.textPosition};
    }

    // Brushes belong to a render target, so range colours are bound when drawing.
    void bind_colors(ID2D1RenderTarget* rt) const {
        for (const auto& [color, range] : colors_) {
            ComPtr<ID2D1SolidColorBrush> br;
            rt->CreateSolidColorBrush(to_d2d(color), br.GetAddressOf());
            if (br) layout_->SetDrawingEffect(br.Get(), to_dwrite(range));
        }
    }
    IDWriteTextLayout* get() const { return layout_.Get(); }

private:
    ComPtr<IDWriteTextLayout> layout_;
    std::vector<std::pair<Color, TextRange>> colors_;
};

} // namespace

// ---------------------------------------------------------------------------
// D2DCanvas

ID2D1SolidColorBrush* D2DCanvas::brush(Color color) {
    if (!brush_) {
        rt_->CreateSolidColorBrush(to_d2d(color), brush_.GetAddressOf());
    } else {
        brush_->SetColor(to_d2d(color));
    }
    return brush_.Get();
}

void D2DCanvas::clear(Color color) { rt_->Clear(to_d2d(color)); }

void D2DCanvas::fill_rect(RectF rect, Color color) { rt_->FillRectangle(to_d2d(rect), brush(color)); }

void D2DCanvas::draw_rect(RectF rect, Color color, float stroke_width) {
    rt_->DrawRectangle(to_d2d(rect), brush(color), stroke_width);
}

void D2DCanvas::fill_rounded_rect(RectF rect, float radius_x, float radius_y, Color color) {
    rt_->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(rect), radius_x, radius_y), brush(color));
}

void D2DCanvas::draw_rounded_rect(RectF rect, float radius_x, float radius_y, Color color, float stroke_width) {
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(to_d2d(rect), radius_x, radius_y), brush(color), stroke_width);
}

void D2DCanvas::fill_ellipse(Ellipse ellipse, Color color) { rt_->FillEllipse(to_d2d(ellipse), brush(color)); }

void D2DCanvas::draw_ellipse(Ellipse ellipse, Color color, float stroke_width) {
    rt_->DrawEllipse(to_d2d(ellipse), brush(color), stroke_width);
}

void D2DCanvas::draw_line(PointF p0, PointF p1, Color color, float stroke_width) {
    rt_->DrawLine(to_d2d(p0), to_d2d(p1), brush(color), stroke_width);
}

ComPtr<ID2D1PathGeometry> D2DCanvas::polygon(const std::vector<PointF>& points) {
    ComPtr<ID2D1PathGeometry> path;
    if (points.size() < 3 || FAILED(factory_->CreatePathGeometry(path.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(sink.GetAddressOf()))) return nullptr;
    sink->BeginFigure(to_d2d(points[0]), D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i = 1; i < points.size(); ++i) sink->AddLine(to_d2d(points[i]));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    return path;
}

void D2DCanvas::fill_polygon(const std::vector<PointF>& points, Color color) {
    if (auto path = polygon(points)) rt_->FillGeometry(path.Get(), brush(color));
}

void D2DCanvas::draw_polygon(const std::vector<PointF>& points, Color color, float stroke_width) {
    if (auto path = polygon(points)) rt_->DrawGeometry(path.Get(), brush(color), stroke_width);
}

void D2DCanvas::push_clip(RectF rect, AntialiasMode mode) {
    rt_->PushAxisAlignedClip(to_d2d(rect), mode == AntialiasMode::Aliased ? D2D1_ANTIALIAS_MODE_ALIASED
                                                                          : D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void D2DCanvas::pop_clip() { rt_->PopAxisAlignedClip(); }

BitmapPtr D2DCanvas::create_bitmap(const ImageBGRA& img) {
    if (!img.valid()) return nullptr;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt_->CreateBitmap(
            D2D1::SizeU(static_cast<UINT32>(img.width), static_cast<UINT32>(img.height)),
            img.pixels.data(),
            static_cast<UINT32>(img.width * 4),
            props,
            bmp.GetAddressOf()))) {
        return nullptr;
    }
    return std::make_shared<D2DBitmap>(std::move(bmp));
}

void D2DCanvas::draw_bitmap(const Bitmap* bitmap, RectF dst, float opacity) {
    if (!bitmap) return;
    rt_->DrawBitmap(static_cast<const D2DBitmap*>(bitmap)->get(), to_d2d(dst), opacity,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void D2DCanvas::draw_text(const std::wstring& text, const TextFormat* format, RectF rect, Color color) {
    if (!format || text.empty()) return;
    rt_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), static_cast<const D2DTextFormat*>(format)->get(),
                   to_d2d(rect), brush(color), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void D2DCanvas::draw_layout(PointF origin, const TextLayout* layout, Color default_color, bool color_fonts) {
    if (!layout) return;
    const auto* l = static_cast<const D2DTextLayout*>(layout);
    l->bind_colors(rt_);
    rt_->DrawTextLayout(to_d2d(origin), l->get(), brush(default_color),
                        color_fonts ? D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT : D2D1_DRAW_TEXT_OPTIONS_NONE);
}

// ---------------------------------------------------------------------------
// D2DTextSystem

bool D2DTextSystem::init() {
    return SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                         reinterpret_cast<IUnknown**>(factory_.GetAddressOf())));
}

TextFormatPtr D2DTextSystem::create_format(const TextFormatDesc& d) {
    ComPtr<IDWriteTextFormat> fmt;
    factory_->CreateTextFormat(d.family.c_str(), nullptr, to_dwrite(d.weight), to_dwrite(d.style),
                               DWRITE_FONT_STRETCH_NORMAL, d.size, L"en-us", fmt.GetAddressOf());
    if (!fmt) return nullptr;
    fmt->SetTextAlignment(d.align == TextAlign::Center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(d.paragraph_align == ParagraphAlign::Center ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
                                                                           : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (d.single_line_ellipsis) {
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ell;
        factory_->CreateEllipsisTrimmingSign(fmt.Get(), ell.GetAddressOf());
        fmt->SetTrimming(&tr, ell.Get());
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    return std::make_shared<D2DTextFormat>(std::move(fmt));
}

TextLayoutPtr D2DTextSystem::create_layout(const std::wstring& text, const TextFormat& format,
                                           float max_width, float max_height) {
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                          static_cast<const D2DTextFormat&>(format).get(),
                                          max_width, max_height, layout.GetAddressOf()))) {
        return nullptr;
    }
    return std::make_shared<D2DTextLayout>(std::move(layout));
}

// ---------------------------------------------------------------------------
// D2DOffscreenCanvas

bool D2DOffscreenCanvas::init(ID2D1Factory* factory, IWICImagingFactory* wic, int px_width, int px_height, float dpi) {
    wic_ = wic;
    if (FAILED(wic->CreateBitmap(px_width, px_height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                 bitmap_.GetAddressOf()))) {
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi, dpi);
    if (FAILED(factory->CreateWicBitmapRenderTarget(bitmap_.Get(), props, rt_.GetAddressOf()))) {
        return false;
    }
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    canvas_ = std::make_unique<D2DCanvas>(factory, rt_.Get());
    return true;
}

Canvas& D2DOffscreenCanvas::begin() {
    rt_->BeginDraw();
    return *canvas_;
}

bool D2DOffscreenCanvas::end() { return SUCCEEDED(rt_->EndDraw()); }

bool D2DOffscreenCanvas::save_png(const std::filesystem::path& path) {
    UINT px_w = 0, px_h = 0;
    bitmap_->GetSize(&px_w, &px_h);

    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(wic_->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromFilename(path.wstring().c_str(), GENERIC_WRITE)) ||
        FAILED(wic_->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.GetAddressOf())) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(frame.GetAddressOf(), nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(px_w, px_h))) {
        return false;
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppPBGRA;
    frame->SetPixelFormat(&pf);
    frame->WriteSource(bitmap_.Get(), nullptr);
    frame->Commit();
    enc->Commit();
    return true;
}

} // namespace encarta::gfx
