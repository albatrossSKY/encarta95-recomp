// Linux/macOS entry point; main.cpp is the Windows one.
#include "ui/app.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_main.h>

#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {

std::filesystem::path auto_find_iso() {
    namespace fs = std::filesystem;
    std::error_code ec;

    // 1. Check ENCARTA95_ISO environment variable if set
    if (const char* env = std::getenv("ENCARTA95_ISO")) {
        if (fs::exists(env, ec)) return env;
    }

    // 2. Check alongside the executable and common relative locations
    const char* base = SDL_GetBasePath();
    std::vector<fs::path> dirs = {fs::current_path(ec)};
    if (base) {
        fs::path exe_dir = fs::path(base).parent_path();
        dirs.insert(dirs.begin(), {exe_dir, exe_dir.parent_path()});
    }
    // Inside an AppImage the executable is mounted elsewhere; look next to the image
    if (const char* appimage = std::getenv("APPIMAGE")) dirs.push_back(fs::path(appimage).parent_path());

    for (const auto& d : dirs) {
        for (const char* name : {"disk01.iso", "DISK01.ISO"}) {
            if (fs::exists(d / name, ec)) return d / name;
        }
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    // Character classification for UTF-8; number formatting stays in the C locale
    std::setlocale(LC_CTYPE, "");

    encarta::ui::LaunchOptions opts;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--iso" && i + 1 < argc) {
            opts.iso_path = argv[++i];
        } else if (a == "--article" && i + 1 < argc) {
            opts.initial_article = argv[++i];
        } else if (a == "--view" && i + 1 < argc) {
            opts.initial_view = argv[++i];
        } else if (a == "--atlas" && i + 1 < argc) {
            opts.initial_view = "atlas";
            opts.initial_atlas_map = argv[++i];
        } else if (a == "--timeline-year" && i + 1 < argc) {
            opts.initial_view = "timeline";
            opts.has_timeline_year = true;
            opts.initial_timeline_year = std::atoi(argv[++i]);
        } else if (a == "--mindmaze-phase" && i + 1 < argc) {
            opts.initial_view = "mindmaze";
            opts.initial_mindmaze_phase = argv[++i];
        } else if (a == "--word" && i + 1 < argc) {
            opts.initial_view = "dictionary";
            opts.initial_dict_word = argv[++i];
        } else if (a == "--thesaurus") {
            opts.initial_view = "dictionary";
            opts.initial_dict_thesaurus = true;
        } else if (a == "--ia" && i + 1 < argc) {
            opts.initial_view = "interact";
            opts.initial_interact_app = argv[++i];
        } else if (a == "--play" && i + 1 < argc) {
            opts.play_motion = argv[++i];
        } else if (a == "--screenshot" && i + 1 < argc) {
            opts.screenshot_path = argv[++i];
        } else if (a == "--lightbox") {
            opts.open_first_lightbox = true;
        } else if (a == "--dark") {
            opts.dark_reading = true;
        } else if (!a.empty() && a[0] != '-' && opts.iso_path.empty()) {
            opts.iso_path = a;
        }
    }

    if (opts.iso_path.empty()) {
        opts.iso_path = auto_find_iso();
    }

    encarta::ui::EncartaApp app;
    return app.init(opts) ? app.run() : 1;
}
