#include "ui/app.h"

#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#include <filesystem>
#include <string>

namespace {

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::filesystem::path auto_find_iso() {
    namespace fs = std::filesystem;
    std::error_code ec;

    // 1. Check ENCARTA95_ISO environment variable if set
    wchar_t env_buf[32768]{};
    DWORD env_len = GetEnvironmentVariableW(L"ENCARTA95_ISO", env_buf, 32768);
    if (env_len > 0 && env_len < 32768) {
        fs::path env_path(env_buf);
        if (fs::exists(env_path, ec)) return env_path;
    }

    // 2. Check alongside the executable and common relative locations
    wchar_t exe_buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    fs::path exe_dir = fs::path(exe_buf).parent_path();

    const fs::path candidates[] = {
        exe_dir / "disk01.iso",
        exe_dir.parent_path() / "disk01.iso",
        fs::current_path(ec) / "disk01.iso",
        exe_dir.parent_path().parent_path() / "encarta95-iso" / "Microsoft Encarta 95 (ISO)" / "disk01.iso",
    };
    for (const auto& c : candidates) {
        if (!c.empty() && fs::exists(c, ec)) return c;
    }
    return {};
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
    // Enable Per-Monitor DPI Awareness v2 on Windows 11 for razor-sharp 4K/high-DPI rendering
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    encarta::ui::LaunchOptions opts;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--iso" && i + 1 < argc) {
            opts.iso_path = argv[++i];
        } else if (a == L"--article" && i + 1 < argc) {
            opts.initial_article = wide_to_utf8(argv[++i]);
        } else if (a == L"--view" && i + 1 < argc) {
            opts.initial_view = wide_to_utf8(argv[++i]);
        } else if (a == L"--atlas" && i + 1 < argc) {
            opts.initial_view = "atlas";
            opts.initial_atlas_map = wide_to_utf8(argv[++i]);
        } else if (a == L"--timeline-year" && i + 1 < argc) {
            opts.initial_view = "timeline";
            opts.has_timeline_year = true;
            opts.initial_timeline_year = std::stoi(wide_to_utf8(argv[++i]));
        } else if (a == L"--mindmaze-phase" && i + 1 < argc) {
            opts.initial_view = "mindmaze";
            opts.initial_mindmaze_phase = wide_to_utf8(argv[++i]);
        } else if (a == L"--word" && i + 1 < argc) {
            opts.initial_view = "dictionary";
            opts.initial_dict_word = wide_to_utf8(argv[++i]);
        } else if (a == L"--thesaurus") {
            opts.initial_view = "dictionary";
            opts.initial_dict_thesaurus = true;
        } else if (a == L"--ia" && i + 1 < argc) {
            opts.initial_view = "interact";
            opts.initial_interact_app = wide_to_utf8(argv[++i]);
        } else if (a == L"--play" && i + 1 < argc) {
            opts.play_motion = wide_to_utf8(argv[++i]);
        } else if (a == L"--screenshot" && i + 1 < argc) {
            opts.screenshot_path = argv[++i];
        } else if (a == L"--lightbox") {
            opts.open_first_lightbox = true;
        } else if (a == L"--dark") {
            opts.dark_reading = true;
        } else if (!a.empty() && a[0] != L'-' && opts.iso_path.empty()) {
            opts.iso_path = a;
        }
    }
    if (argv) LocalFree(argv);

    if (opts.iso_path.empty()) {
        opts.iso_path = auto_find_iso();
    }

    int rc = 0;
    {
        encarta::ui::EncartaApp app;
        if (app.init(opts)) {
            rc = app.run();
        } else {
            rc = 1;
        }
    }

    CoUninitialize();
    return rc;
}
