// Win32 window + Direct2D render target implementation of platform::Host.
#include "platform/host.h"
#include "gfx/d2d/d2d_canvas.h"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace encarta::platform {

namespace {

constexpr UINT WM_APP_WAKE = WM_APP + 10;

class Win32Host final : public Host {
public:
    explicit Win32Host(App& app) : app_(app) {}
    ~Win32Host() override { destroy(); }

    bool init();

    bool create_window(const std::wstring& title, float width, float height) override;
    void show() override;
    void destroy() override;
    int run() override;

    float dpi() const override { return dpi_; }
    gfx::SizeF client_size() const override;

    void invalidate() override {
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void set_timer(int id, unsigned interval_ms) override { SetTimer(hwnd_, id, interval_ms, nullptr); }
    void kill_timer(int id) override { KillTimer(hwnd_, id); }
    void set_cursor(Cursor cursor) override;
    void capture_mouse(bool capture) override {
        if (capture) SetCapture(hwnd_); else ReleaseCapture();
    }
    bool is_key_down(uint32_t key) const override { return (GetKeyState(static_cast<int>(key)) & 0x8000) != 0; }
    void wake() override {
        if (hwnd_) PostMessageW(hwnd_, WM_APP_WAKE, 0, 0);
    }
    void set_title(const std::wstring& title) override { SetWindowTextW(hwnd_, title.c_str()); }
    void open_file_dialog(const std::wstring& title, const std::wstring& filter_name, const std::wstring& pattern,
                          std::function<void(const std::filesystem::path&)> on_chosen) override;

    gfx::TextSystem& text() override { return text_; }
    std::unique_ptr<gfx::OffscreenCanvas> create_offscreen(int px_width, int px_height, float dpi) override;

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_msg(UINT msg, WPARAM wp, LPARAM lp);
    bool create_device_resources();
    void discard_device_resources();
    void paint();

    App& app_;
    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;

    ComPtr<ID2D1Factory> d2d_factory_;
    ComPtr<IWICImagingFactory> wic_factory_;
    ComPtr<ID2D1HwndRenderTarget> hwnd_rt_;
    std::unique_ptr<gfx::D2DCanvas> canvas_;
    gfx::D2DTextSystem text_;
};

bool Win32Host::init() {
    hinst_ = GetModuleHandleW(nullptr);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf()))) return false;
    if (!text_.init()) return false;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic_factory_.GetAddressOf())))) return false;
    return true;
}

bool Win32Host::create_window(const std::wstring& title, float width, float height) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = Win32Host::wnd_proc;
    wc.hInstance = hinst_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Encarta95RemasterWnd";
    RegisterClassExW(&wc);

    // Compute DPI-scaled initial window size
    HDC hdc = GetDC(nullptr);
    dpi_ = static_cast<float>(GetDeviceCaps(hdc, LOGPIXELSX));
    ReleaseDC(nullptr, hdc);
    if (dpi_ < 72.0f) dpi_ = 96.0f;

    int win_w = static_cast<int>(std::lround(width * dpi_ / 96.0f));
    int win_h = static_cast<int>(std::lround(height * dpi_ / 96.0f));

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
        title.c_str(),
        WS_OVERLAPPEDWINDOW,
        pos_x, pos_y, win_w, win_h,
        nullptr, nullptr, hinst_, this);
    if (!hwnd_) return false;

    // Enable Windows 11 Dark Title Bar
    BOOL dark_bar = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark_bar, sizeof(dark_bar));
    return true;
}

void Win32Host::show() {
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
}

void Win32Host::destroy() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

int Win32Host::run() {
    if (!hwnd_) return 0; // Screenshot mode already finished cleanly
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

gfx::SizeF Win32Host::client_size() const {
    RECT cr{};
    GetClientRect(hwnd_, &cr);
    return {(cr.right - cr.left) * 96.0f / dpi_, (cr.bottom - cr.top) * 96.0f / dpi_};
}

void Win32Host::set_cursor(Cursor cursor) {
    LPCWSTR id = IDC_ARROW;
    switch (cursor) {
        case Cursor::Hand: id = IDC_HAND; break;
        case Cursor::IBeam: id = IDC_IBEAM; break;
        case Cursor::SizeWE: id = IDC_SIZEWE; break;
        default: break;
    }
    SetCursor(LoadCursorW(nullptr, id));
}

void Win32Host::open_file_dialog(const std::wstring& title, const std::wstring& filter_name, const std::wstring& pattern,
                                 std::function<void(const std::filesystem::path&)> on_chosen) {
    std::wstring filter = filter_name + L'\0' + pattern + L'\0' + L"All Files (*.*)" + L'\0' + L"*.*" + L'\0';
    wchar_t file_buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = title.c_str();
    if (GetOpenFileNameW(&ofn)) {
        on_chosen(file_buf);
    }
}

std::unique_ptr<gfx::OffscreenCanvas> Win32Host::create_offscreen(int px_width, int px_height, float dpi) {
    auto off = std::make_unique<gfx::D2DOffscreenCanvas>();
    if (!off->init(d2d_factory_.Get(), wic_factory_.Get(), px_width, px_height, dpi)) return nullptr;
    return off;
}

bool Win32Host::create_device_resources() {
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
    canvas_ = std::make_unique<gfx::D2DCanvas>(d2d_factory_.Get(), hwnd_rt_.Get());
    app_.on_canvas_reset();
    return true;
}

void Win32Host::discard_device_resources() {
    app_.on_canvas_reset();
    canvas_.reset();
    hwnd_rt_.Reset();
}

void Win32Host::paint() {
    if (!hwnd_ || !create_device_resources()) return;

    gfx::SizeF size = client_size();
    hwnd_rt_->BeginDraw();
    app_.on_paint(*canvas_, size.width, size.height);
    HRESULT hr = hwnd_rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        discard_device_resources();
    }
}

LRESULT CALLBACK Win32Host::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Win32Host* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Win32Host*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<Win32Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle_msg(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Win32Host::handle_msg(UINT msg, WPARAM wp, LPARAM lp) {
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
            app_.on_dpi_changed();
            return 0;
        }
        case WM_MOUSEMOVE: {
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            app_.on_mouse_move(x, y);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            app_.on_lbutton_down(x, y);
            return 0;
        }
        case WM_LBUTTONUP: {
            float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            app_.on_lbutton_up(x, y);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            app_.on_mouse_wheel(pt.x * 96.0f / dpi_, pt.y * 96.0f / dpi_, GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        }
        case WM_CHAR:
            app_.on_char(static_cast<wchar_t>(wp));
            return 0;
        case WM_KEYDOWN:
            app_.on_keydown(static_cast<uint32_t>(wp));
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_APP_WAKE:
            app_.on_wake();
            return 0;
        case WM_TIMER:
            app_.on_timer(static_cast<int>(wp));
            return 0;
        case WM_DESTROY:
            app_.on_close();
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY: {
            HWND hwnd = hwnd_;
            hwnd_ = nullptr;
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace

std::unique_ptr<Host> create_host(App& app) {
    auto host = std::make_unique<Win32Host>(app);
    if (!host->init()) return nullptr;
    return host;
}

} // namespace encarta::platform
