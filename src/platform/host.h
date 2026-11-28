#pragma once

// Window, input, timers and system services the UI needs from the platform.
// Implementations: platform/win32 (Win32 + Direct2D).

#include "gfx/canvas.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace encarta::platform {

// Key codes passed to App::on_keydown. Values match Windows virtual-key codes;
// letters and digits are their uppercase ASCII codes ('A', '0').
namespace key {
constexpr uint32_t Back = 0x08;
constexpr uint32_t Tab = 0x09;
constexpr uint32_t Return = 0x0D;
constexpr uint32_t Shift = 0x10;
constexpr uint32_t Control = 0x11;
constexpr uint32_t Alt = 0x12;
constexpr uint32_t Escape = 0x1B;
constexpr uint32_t Space = 0x20;
constexpr uint32_t PageUp = 0x21;
constexpr uint32_t PageDown = 0x22;
constexpr uint32_t End = 0x23;
constexpr uint32_t Home = 0x24;
constexpr uint32_t Left = 0x25;
constexpr uint32_t Up = 0x26;
constexpr uint32_t Right = 0x27;
constexpr uint32_t Down = 0x28;
constexpr uint32_t Delete = 0x2E;
} // namespace key

enum class Cursor { Arrow, Hand, IBeam, SizeWE };

// Events the host delivers to the application. Coordinates are in DIPs.
class App {
public:
    virtual ~App() = default;
    virtual void on_paint(gfx::Canvas& canvas, float width, float height) = 0;
    // The host created a new canvas; bitmaps from the old one are invalid.
    virtual void on_canvas_reset() = 0;
    virtual void on_dpi_changed() = 0;
    virtual void on_mouse_move(float x, float y) = 0;
    virtual void on_lbutton_down(float x, float y) = 0;
    virtual void on_lbutton_up(float x, float y) = 0;
    virtual void on_mouse_wheel(float x, float y, int delta) = 0; // 120 per notch, positive = away from user
    virtual void on_char(wchar_t ch) = 0;
    virtual void on_keydown(uint32_t key) = 0;
    virtual void on_timer(int id) = 0;
    virtual void on_wake() = 0;
    virtual void on_close() = 0;
};

class Host {
public:
    virtual ~Host() = default;

    // Creates the (hidden) main window, sized in DIPs and clamped to the screen.
    virtual bool create_window(const std::wstring& title, float width, float height) = 0;
    virtual void show() = 0;
    virtual void destroy() = 0;
    virtual int run() = 0;

    virtual float dpi() const = 0;
    virtual gfx::SizeF client_size() const = 0; // DIPs

    virtual void invalidate() = 0;
    virtual void set_timer(int id, unsigned interval_ms) = 0;
    virtual void kill_timer(int id) = 0;
    virtual void set_cursor(Cursor cursor) = 0;
    virtual void capture_mouse(bool capture) = 0;
    virtual bool is_key_down(uint32_t key) const = 0;
    // Thread-safe: makes the UI thread call App::on_wake.
    virtual void wake() = 0;
    virtual void set_title(const std::wstring& title) = 0;
    // Shows an open-file dialog; calls on_chosen only if the user picks a file.
    virtual void open_file_dialog(const std::wstring& title, const std::wstring& filter_name, const std::wstring& pattern,
                                  std::function<void(const std::filesystem::path&)> on_chosen) = 0;

    virtual gfx::TextSystem& text() = 0;
    virtual std::unique_ptr<gfx::OffscreenCanvas> create_offscreen(int px_width, int px_height, float dpi) = 0;
};

std::unique_ptr<Host> create_host(App& app);

} // namespace encarta::platform
