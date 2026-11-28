// SDL3 window + Blend2D implementation of platform::Host (Linux and macOS).
#include "platform/host.h"
#include "core/text_codec.h"
#include "gfx/blend2d/blend2d_canvas.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <string_view>

namespace encarta::platform {

namespace {

// Windows virtual-key code for an SDL key, or 0 if the app has no use for it.
uint32_t to_app_key(SDL_Keycode k) {
    if (k >= SDLK_A && k <= SDLK_Z) return static_cast<uint32_t>('A' + (k - SDLK_A));
    if (k >= SDLK_0 && k <= SDLK_9) return static_cast<uint32_t>('0' + (k - SDLK_0));
    switch (k) {
        case SDLK_BACKSPACE: return key::Back;
        case SDLK_TAB: return key::Tab;
        case SDLK_RETURN:
        case SDLK_KP_ENTER: return key::Return;
        case SDLK_ESCAPE: return key::Escape;
        case SDLK_SPACE: return key::Space;
        case SDLK_PAGEUP: return key::PageUp;
        case SDLK_PAGEDOWN: return key::PageDown;
        case SDLK_END: return key::End;
        case SDLK_HOME: return key::Home;
        case SDLK_LEFT: return key::Left;
        case SDLK_UP: return key::Up;
        case SDLK_RIGHT: return key::Right;
        case SDLK_DOWN: return key::Down;
        case SDLK_DELETE: return key::Delete;
        default: return 0;
    }
}

class SdlHost final : public Host {
public:
    explicit SdlHost(App& app) : app_(app), canvas_(text_) {}
    ~SdlHost() override;

    bool init();

    bool create_window(const std::wstring& title, float width, float height) override;
    void show() override;
    void destroy() override;
    int run() override;

    float dpi() const override { return window_ ? 96.0f * SDL_GetWindowDisplayScale(window_) : 96.0f; }
    gfx::SizeF client_size() const override;

    void invalidate() override { dirty_ = true; }
    void set_timer(int id, unsigned interval_ms) override { timers_[id] = {interval_ms, SDL_GetTicks() + interval_ms}; }
    void kill_timer(int id) override { timers_.erase(id); }
    void set_cursor(Cursor cursor) override;
    void capture_mouse(bool capture) override { SDL_CaptureMouse(capture); }
    bool is_key_down(uint32_t key) const override;
    void wake() override;
    void set_title(const std::wstring& title) override {
        if (window_) SDL_SetWindowTitle(window_, encarta::wide_to_utf8(title).c_str());
    }
    void open_file_dialog(const std::wstring& title, const std::wstring& filter_name, const std::wstring& pattern,
                          std::function<void(const std::filesystem::path&)> on_chosen) override;

    gfx::TextSystem& text() override { return text_; }
    std::unique_ptr<gfx::OffscreenCanvas> create_offscreen(int px_width, int px_height, float dpi) override;

private:
    struct Timer {
        unsigned interval = 0;
        Uint64 due = 0;
    };
    struct FileDialog {
        std::string filter_name, pattern;
        SDL_DialogFileFilter filter{};
        std::function<void(const std::filesystem::path&)> on_chosen;
        std::mutex mutex;
        std::string result;
        bool done = false;
    };

    void handle(const SDL_Event& e);
    void run_timers();
    void paint();
    void finish_file_dialog();
    // Mouse positions arrive in window coordinates.
    float to_dip(float window_coord) const {
        return window_coord * SDL_GetWindowPixelDensity(window_) / SDL_GetWindowDisplayScale(window_);
    }

    App& app_;
    gfx::Blend2DTextSystem text_;
    gfx::Blend2DCanvas canvas_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* texture_ = nullptr;
    BLImage frame_;
    Uint32 wake_event_ = 0;
    std::map<int, Timer> timers_;
    std::map<Cursor, SDL_Cursor*> cursors_;
    std::shared_ptr<FileDialog> dialog_;
    bool dirty_ = true;
    bool quit_ = false;
};

SdlHost::~SdlHost() {
    destroy();
    for (auto& [id, cursor] : cursors_) SDL_DestroyCursor(cursor);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

bool SdlHost::init() {
    SDL_SetAppMetadata("Encarta 95 Remaster", nullptr, "org.encarta95.recomp");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        // No display (headless --screenshot): fall back to the offscreen-only driver.
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            SDL_Log("Cannot initialise video: %s", SDL_GetError());
            return false;
        }
    }
    wake_event_ = SDL_RegisterEvents(1);

    std::filesystem::path base = SDL_GetBasePath() ? SDL_GetBasePath() : "./";
    if (!text_.init(base / "fonts")) {
        SDL_Log("Cannot load fonts from %s", (base / "fonts").string().c_str());
        return false;
    }
    return true;
}

bool SdlHost::create_window(const std::wstring& title, float width, float height) {
    float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (scale <= 0.0f) scale = 1.0f;
#ifdef __APPLE__
    scale = 1.0f; // window coordinates are already points
#endif
    int w = static_cast<int>(std::lround(width * scale));
    int h = static_cast<int>(std::lround(height * scale));

    SDL_Rect area{};
    const char* driver = SDL_GetCurrentVideoDriver();
    const bool headless = driver && std::string_view(driver) == "dummy";
    if (!headless && SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area)) {
        if (area.w - 40 > 800 && w > area.w - 40) w = area.w - 40;
        if (area.h - 40 > 600 && h > area.h - 40) h = area.h - 40;
    }

    window_ = SDL_CreateWindow(encarta::wide_to_utf8(title).c_str(), w, h,
                               SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) {
        SDL_Log("Cannot create window: %s", SDL_GetError());
        return false;
    }
    return true;
}

void SdlHost::show() {
    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) renderer_ = SDL_CreateRenderer(window_, SDL_SOFTWARE_RENDERER);
    SDL_ShowWindow(window_);
    SDL_StartTextInput(window_);
    dirty_ = true;
}

void SdlHost::destroy() {
    if (texture_) SDL_DestroyTexture(texture_);
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    texture_ = nullptr;
    renderer_ = nullptr;
    window_ = nullptr;
}

gfx::SizeF SdlHost::client_size() const {
    int w = 0, h = 0;
    if (window_) SDL_GetWindowSizeInPixels(window_, &w, &h);
    const float k = 96.0f / dpi();
    return {w * k, h * k};
}

void SdlHost::set_cursor(Cursor cursor) {
    auto it = cursors_.find(cursor);
    if (it == cursors_.end()) {
        SDL_SystemCursor id = SDL_SYSTEM_CURSOR_DEFAULT;
        if (cursor == Cursor::Hand) id = SDL_SYSTEM_CURSOR_POINTER;
        if (cursor == Cursor::IBeam) id = SDL_SYSTEM_CURSOR_TEXT;
        if (cursor == Cursor::SizeWE) id = SDL_SYSTEM_CURSOR_EW_RESIZE;
        it = cursors_.emplace(cursor, SDL_CreateSystemCursor(id)).first;
    }
    if (it->second) SDL_SetCursor(it->second);
}

bool SdlHost::is_key_down(uint32_t k) const {
    const SDL_Keymod mods = SDL_GetModState();
    if (k == key::Shift) return (mods & SDL_KMOD_SHIFT) != 0;
    if (k == key::Alt) return (mods & SDL_KMOD_ALT) != 0;
    if (k == key::Control) {
#ifdef __APPLE__
        return (mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0; // Cmd acts as Ctrl
#else
        return (mods & SDL_KMOD_CTRL) != 0;
#endif
    }
    return false;
}

void SdlHost::wake() {
    SDL_Event e{};
    e.type = wake_event_;
    SDL_PushEvent(&e);
}

void SdlHost::open_file_dialog(const std::wstring&, const std::wstring& filter_name, const std::wstring& pattern,
                               std::function<void(const std::filesystem::path&)> on_chosen) {
    if (dialog_) return; // one at a time
    dialog_ = std::make_shared<FileDialog>();
    dialog_->on_chosen = std::move(on_chosen);
    dialog_->filter_name = encarta::wide_to_utf8(filter_name);
    // "*.iso" -> "iso"
    std::string p = encarta::wide_to_utf8(pattern);
    dialog_->pattern = p.rfind("*.", 0) == 0 ? p.substr(2) : p;
    dialog_->filter = {dialog_->filter_name.c_str(), dialog_->pattern.c_str()};

    // The callback may run on another thread; hand the result to the event loop.
    struct Context {
        std::shared_ptr<FileDialog> dialog;
        Uint32 wake_event;
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            std::unique_ptr<Context> ctx(static_cast<Context*>(userdata));
            {
                std::lock_guard<std::mutex> lock(ctx->dialog->mutex);
                if (files && files[0]) ctx->dialog->result = files[0];
                ctx->dialog->done = true;
            }
            SDL_Event e{};
            e.type = ctx->wake_event;
            SDL_PushEvent(&e);
        },
        new Context{dialog_, wake_event_}, window_, &dialog_->filter, 1, nullptr, false);
}

void SdlHost::finish_file_dialog() {
    if (!dialog_) return;
    std::string result;
    {
        std::lock_guard<std::mutex> lock(dialog_->mutex);
        if (!dialog_->done) return;
        result = dialog_->result;
    }
    auto dialog = std::move(dialog_);
    dialog_.reset();
    if (!result.empty()) dialog->on_chosen(result);
}

std::unique_ptr<gfx::OffscreenCanvas> SdlHost::create_offscreen(int px_width, int px_height, float dpi) {
    auto off = std::make_unique<gfx::Blend2DOffscreenCanvas>(text_);
    if (!off->init(px_width, px_height, dpi)) return nullptr;
    return off;
}

void SdlHost::handle(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            quit_ = true;
            break;
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
            dirty_ = true;
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            app_.on_dpi_changed();
            dirty_ = true;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            app_.on_mouse_move(to_dip(e.motion.x), to_dip(e.motion.y));
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) app_.on_lbutton_down(to_dip(e.button.x), to_dip(e.button.y));
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) app_.on_lbutton_up(to_dip(e.button.x), to_dip(e.button.y));
            break;
        case SDL_EVENT_MOUSE_WHEEL: {
            const int delta = static_cast<int>(std::lround(e.wheel.y * 120.0f));
            if (delta != 0) app_.on_mouse_wheel(to_dip(e.wheel.mouse_x), to_dip(e.wheel.mouse_y), delta);
            break;
        }
        case SDL_EVENT_KEY_DOWN: {
            const uint32_t k = to_app_key(e.key.key);
            if (!k) break;
            app_.on_keydown(k);
            // Windows also delivers these keys as characters; text input does not.
            if (k == key::Back) app_.on_char(L'\b');
            if (k == key::Return) app_.on_char(L'\r');
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            for (wchar_t ch : encarta::utf8_to_wide(e.text.text)) app_.on_char(ch);
            break;
        default:
            if (e.type == wake_event_) {
                finish_file_dialog();
                app_.on_wake();
            }
            break;
    }
}

void SdlHost::run_timers() {
    const Uint64 now = SDL_GetTicks();
    std::vector<int> due;
    for (auto& [id, t] : timers_) {
        if (now >= t.due) {
            due.push_back(id);
            t.due = now + t.interval; // like WM_TIMER, missed ticks are dropped
        }
    }
    for (int id : due) app_.on_timer(id);
}

void SdlHost::paint() {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    if (!renderer_ || w <= 0 || h <= 0) return;

    if (!texture_ || frame_.width() != w || frame_.height() != h) {
        if (texture_) SDL_DestroyTexture(texture_);
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!texture_ || frame_.create(w, h, BL_FORMAT_PRGB32) != BL_SUCCESS) return;
        SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_NONE);
    }

    const gfx::SizeF size = client_size();
    canvas_.begin(frame_, dpi());
    app_.on_paint(canvas_, size.width, size.height);
    canvas_.end();

    BLImageData data;
    if (frame_.get_data(&data) != BL_SUCCESS) return;
    SDL_UpdateTexture(texture_, nullptr, data.pixel_data, static_cast<int>(data.stride));
    SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
    SDL_RenderPresent(renderer_);
}

int SdlHost::run() {
    if (!window_) return 0; // screenshot mode already finished
    while (!quit_) {
        // Sleep until input, a wake-up, or the next timer.
        Sint32 timeout = -1;
        const Uint64 now = SDL_GetTicks();
        for (const auto& [id, t] : timers_) {
            const Sint32 left = t.due > now ? static_cast<Sint32>(t.due - now) : 0;
            timeout = timeout < 0 ? left : std::min(timeout, left);
        }
        if (dirty_) timeout = 0;

        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, timeout)) {
            do {
                handle(e);
            } while (!quit_ && SDL_PollEvent(&e));
        }
        if (quit_) break;
        run_timers();
        if (dirty_) {
            dirty_ = false;
            paint();
        }
    }
    app_.on_close();
    destroy();
    return 0;
}

} // namespace

std::unique_ptr<Host> create_host(App& app) {
    auto host = std::make_unique<SdlHost>(app);
    if (!host->init()) return nullptr;
    return host;
}

} // namespace encarta::platform
