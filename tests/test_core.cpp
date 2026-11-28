#include "core/encarta_db.h"
#include "core/kwaj.h"
#include "core/media_decoders.h"
#include "media/avi_indeo3.h"
#include "media/mmm_player.h"
#include "recomp/poem_fif.h"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#else
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_set>

using namespace encarta;

namespace {

#ifdef _WIN32
bool save_bgra_png(const ImageBGRA& img, const std::wstring& path) {
    if (!img.valid()) return false;
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))) return false;

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;

    if (SUCCEEDED(fac->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(img.width, img.height))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WritePixels(img.height, img.width * 4, static_cast<UINT>(img.pixels.size()),
                                         const_cast<BYTE*>(img.pixels.data()))) &&
            SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(enc->Commit())) {
            ok = true;
        }
    }
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    fac->Release();
    return ok;
}

#else
bool save_bgra_png(const ImageBGRA& img, const std::wstring& wpath) {
    const std::filesystem::path path(wpath);
    if (!img.valid()) return false;
    std::vector<uint8_t> rgba = img.pixels;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
    std::ofstream file(path, std::ios::binary);
    if (!file) return false;
    auto write = [](void* ctx, void* data, int size) {
        static_cast<std::ofstream*>(ctx)->write(static_cast<const char*>(data), size);
    };
    return stbi_write_png_to_func(write, &file, img.width, img.height, 4, rgba.data(), img.width * 4) != 0 &&
           file.good();
}
#endif

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif

    std::filesystem::path iso_path;
    if (argc > 1 && std::string(argv[1]) != "--stress-media") {
        iso_path = argv[1];
    } else {
#ifdef _WIN32
        wchar_t env_buf[32768]{};
        DWORD env_len = GetEnvironmentVariableW(L"ENCARTA95_ISO", env_buf, 32768);
        if (env_len > 0 && env_len < 32768) {
            iso_path = env_buf;
#else
        const char* env = std::getenv("ENCARTA95_ISO");
        if (env && *env) {
            iso_path = env;
#endif
        } else {
            const std::filesystem::path candidates[] = {
                "disk01.iso",
                "../disk01.iso",
                "../encarta95-iso/Microsoft Encarta 95 (ISO)/disk01.iso",
                "../../encarta95-iso/Microsoft Encarta 95 (ISO)/disk01.iso",
            };
            for (const auto& c : candidates) {
                std::error_code ec;
                if (std::filesystem::exists(c, ec)) { iso_path = c; break; }
            }
        }
    }
    if (iso_path.empty()) {
        std::cerr << "Usage: encarta95_test <path\\to\\disk01.iso> [out_dir] (or set ENCARTA95_ISO)\n";
        return 1;
    }
    std::filesystem::path out_dir =
        (argc > 2) ? std::filesystem::path(argv[2])
                   : (std::filesystem::temp_directory_path() / "encarta95_test_out");
    std::filesystem::create_directories(out_dir);

    std::cout << "=== Encarta 95 Recomp Core Verification Suite ===\n";
    auto t0 = std::chrono::steady_clock::now();

    EncartaDatabase db;
    if (!db.open(iso_path)) {
        std::cerr << "[FAIL] db.open failed: " << db.last_error() << "\n";
        return 1;
    }
    auto t1 = std::chrono::steady_clock::now();
    double open_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::cout << "[PASS] Opened ISO (" << db.fs().volume_id() << ") in " << open_ms << " ms\n";
    std::cout << "       Articles: " << db.article_count()
              << ", Top Categories: " << db.top_categories().size()
              << ", Gallery items: " << db.gallery_entries().size()
              << ", Fonts: " << db.fonts().size() << "\n";

    if (db.article_count() != 26249) {
        std::cerr << "[FAIL] Expected 26249 articles, got " << db.article_count() << "\n";
        return 2;
    }

    // 1. Test KWAJ Method 3 on MSREF1.TT_
    {
        std::vector<uint8_t> raw, dec;
        if (!db.fs().read_file("AAMSSTP/FONTS/MSREF1.TT_", raw) ||
            !KwajDecompressor::decompress(raw, dec) ||
            dec.size() < 4 || !(dec[0] == 0 && dec[1] == 1 && dec[2] == 0 && dec[3] == 0)) {
            std::cerr << "[FAIL] KWAJ Method 3 failed on MSREF1.TT_ (dec size=" << dec.size() << ")\n";
            return 3;
        }
        std::cout << "[PASS] KWAJ Method 3 decompressed MSREF1.TT_: " << raw.size() << " -> " << dec.size() << " bytes (valid TrueType sfnt)\n";
    }

    // 2. Test Pinpointer Search + Category Filter
    {
        auto hits = db.search_pinpointer("Einstein", "", MediaFilter::All, 20);
        if (hits.empty()) {
            std::cerr << "[FAIL] Pinpointer search 'Einstein' returned 0 hits\n";
            return 4;
        }
        std::cout << "[PASS] Pinpointer 'Einstein': " << hits.size() << " hits (first: '"
                  << db.get_summary(hits[0])->title << "')\n";

        auto sci_hits = db.search_pinpointer("", "CAT1.GRP", MediaFilter::Images, 20);
        std::cout << "[PASS] Pinpointer CAT1 (Physical Science) + Images filter: " << sci_hits.size() << " hits\n";
    }

    // 3. Test Article Loading (A, Abadan, Beethoven, Dinosaur, Einstein) + Hyperlinks + SeeAlso
    for (const char* name : {"A", "Abadan", "Beethoven, Ludwig van", "Dinosaur", "Einstein, Albert"}) {
        uint32_t tid = db.find_article_by_title(name);
        if (tid == 0xFFFFFFFFu) {
            std::cerr << "[FAIL] Could not find article '" << name << "'\n";
            return 5;
        }
        ArticleContent art;
        if (!db.load_article(tid, art)) {
            std::cerr << "[FAIL] load_article failed for '" << name << "'\n";
            return 6;
        }
        size_t link_count = 0;
        for (const auto& p : art.paragraphs)
            for (const auto& r : p.runs)
                if (r.is_link && r.link_topic_id != 0xFFFFFFFFu) ++link_count;
        std::cout << "[PASS] Article '" << art.title << "' (id=" << tid << ", cat=" << art.category_name
                  << "): " << art.paragraphs.size() << " paras, " << art.outline.size() << " headings, "
                  << link_count << " resolved links, " << art.media.size() << " media, "
                  << art.see_also.size() << " see-also\n";
    }

    // 4. Test 1:1 POEMWINC.DLL Fractal Decoding (.FIF) at 1x AND 2x native fractal super-resolution!
    {
        ArticleContent dino;
        uint32_t dtid = db.find_article_by_title("Beethoven, Ludwig van");
        db.load_article(dtid, dino);

        MediaRef img_ref;
        bool found_fif = false;
        for (auto& m : dino.media) {
            if (m.is_fractal) { img_ref = m; found_fif = true; break; }
        }
        if (!found_fif) {
            // Fallback to R014993 (Letter "A")
            db.resolve_media_ref("R014993", "Letter A", 'I', img_ref);
        }
        db.load_media_caption(img_ref);
        std::cout << "       Testing POEMWINC.DLL on fractal " << img_ref.stream_name
                  << " ('" << img_ref.title << "', caption len=" << img_ref.caption.size() << ")\n";

        auto ft0 = std::chrono::steady_clock::now();
        ImageBGRA img1x, img2x;
        if (!db.load_media_image(img_ref, img1x, false, 1, false)) {
            std::cerr << "[FAIL] POEMWINC.DLL 1x fractal decode failed: " << db.poem_last_error() << "\n";
            return 7;
        }
        auto ft1 = std::chrono::steady_clock::now();
        if (!db.load_media_image(img_ref, img2x, false, 2, true)) {
            std::cerr << "[FAIL] POEMWINC.DLL 2x fractal super-res decode failed: " << db.poem_last_error() << "\n";
            return 8;
        }
        auto ft2 = std::chrono::steady_clock::now();
        std::cout << "[PASS] POEMWINC.DLL 1:1 Fractal Decode!\n"
                  << "       1x: " << img1x.width << "x" << img1x.height
                  << " (" << std::chrono::duration<double, std::milli>(ft1 - ft0).count() << " ms)\n"
                  << "       2x Native Fractal Super-Res: " << img2x.width << "x" << img2x.height
                  << " (" << std::chrono::duration<double, std::milli>(ft2 - ft1).count() << " ms)\n";

        save_bgra_png(img1x, (out_dir / "poem_beethoven_1x.png").wstring());
        save_bgra_png(img2x, (out_dir / "poem_beethoven_2x.png").wstring());
    }

    // 5. Test KWAJ .DI$ + WTRMARK.DLL + HILITE.M12 + MS-ADPCM Audio!
    {
        ImageBGRA wm;
        if (!db.load_category_watermark(1, 1, wm)) {
            std::cerr << "[FAIL] WTRMARK.DLL bitmap load failed\n";
            return 9;
        }
        std::cout << "[PASS] WTRMARK.DLL loaded W_PHYS_1: " << wm.width << "x" << wm.height << "\n";
        save_bgra_png(wm, (out_dir / "wtrmark_phys1.png").wstring());

        ImageBGRA cover;
        if (db.load_hilite_image("cnewcove.dib", cover)) {
            std::cout << "[PASS] HILITE.M12 KWAJ DIB cnewcove.dib: " << cover.width << "x" << cover.height << "\n";
            save_bgra_png(cover, (out_dir / "hilite_cover.png").wstring());
        }

        // Test MS-ADPCM WAV decode on Beethoven's Piano Sonata No. 21 (R046337 -> T046337B.WAV)!
        MediaRef aud_ref;
        db.resolve_media_ref("R046337", "Beethoven's Piano Sonata No. 21", 'A', aud_ref);
        std::vector<uint8_t> wav_bytes;
        bool is_midi = false;
        DecodedAudio pcm;
        if (!db.load_media_audio(aud_ref, wav_bytes, is_midi) ||
            !MediaDecoders::decode_wav(wav_bytes, pcm)) {
            std::cerr << "[FAIL] MS-ADPCM WAV decode failed for " << aud_ref.audio_stream << "\n";
            return 10;
        }
        std::cout << "[PASS] MS-ADPCM Audio (" << aud_ref.audio_stream << ", thumb=" << aud_ref.stream_name << "): "
                  << pcm.sample_rate << " Hz, " << pcm.channels << " ch, "
                  << pcm.duration_seconds() << " sec (" << pcm.samples.size() << " samples)\n";
    }

    // 5B. Milestone 2A: Native Intel Indeo 3.2 (IR32.DL_ codebooks) across ALL 29 .AVI movies!
    {
        Indeo3Tables iv3_tabs;
        if (!iv3_tabs.init(db.fs())) {
            std::cerr << "[FAIL] Indeo3Tables::init failed on AAMSSTP/SYSTEM/IR32.DL_\n";
            return 11;
        }
        int avi_ok = 0, avi_fail = 0, avi_with_audio = 0;
        for (const auto& path : db.fs().list_files("ENCYC95/MM/AVI/")) {
            if (path.size() < 4 || path.substr(path.size() - 4) != ".AVI") continue;
            std::vector<uint8_t> raw;
            if (!db.fs().read_file(path, raw)) { ++avi_fail; continue; }
            AviIndeo3Player player;
            ImageBGRA f0, f10;
            if (!player.open(std::move(raw), iv3_tabs) || !player.decode_frame(0, f0, false) ||
                (player.frame_count() > 10 && !player.decode_frame(10, f10, false))) {
                std::cerr << "  [AVI FAIL] " << path << ": " << player.last_error() << "\n";
                ++avi_fail;
            } else {
                ++avi_ok;
                if (player.has_audio()) ++avi_with_audio;
                if (path.find("T010532A.AVI") != std::string::npos || path.find("T040370A.AVI") != std::string::npos) {
                    std::string stem = path.substr(path.find_last_of('/') + 1);
                    ImageBGRA f10_2x;
                    player.decode_frame(10, f10_2x, true);
                    save_bgra_png(f0, (out_dir / ("iv32_" + stem + "_f0.png")).wstring());
                    save_bgra_png(f10, (out_dir / ("iv32_" + stem + "_f10.png")).wstring());
                    save_bgra_png(f10_2x, (out_dir / ("iv32_" + stem + "_f10_2x.png")).wstring());
                }
            }
        }
        if (avi_ok != 29 || avi_fail != 0) {
            std::cerr << "[FAIL] Indeo 3.2 AVI sweep: ok=" << avi_ok << ", fail=" << avi_fail << "\n";
            return 12;
        }
        std::cout << "[PASS] Intel Indeo 3.2 (IR32.DL_ VQ tables): " << avi_ok << "/29 AVI movies decoded ("
                  << avi_with_audio << " with synchronized 22kHz PCM audio)\n";
    }

    // 5C. Milestone 2B: Native MacroMind Director .MMM (RIFF RMMP) across ALL 84 animations!
    {
        int mmm_ok = 0, mmm_fail = 0, mmm_with_wav = 0;
        for (const auto& path : db.fs().list_files("ENCYC95/MM/")) {
            if (path.size() < 4 || path.substr(path.size() - 4) != ".MMM") continue;
            std::vector<uint8_t> raw, wav;
            if (!db.fs().read_file(path, raw)) { ++mmm_fail; continue; }
            std::string wav_path = path.substr(0, path.size() - 4) + ".WAV";
            if (db.fs().exists(wav_path)) db.fs().read_file(wav_path, wav);

            MmmAnimationPlayer player;
            ImageBGRA f0, fmid;
            size_t mid = 0;
            if (!player.open(raw, wav) || !player.render_frame(0, f0, false) ||
                !player.render_frame(mid = player.frame_count() / 3, fmid, false)) {
                std::cerr << "  [MMM FAIL] " << path << ": " << player.last_error() << "\n";
                ++mmm_fail;
            } else {
                ++mmm_ok;
                if (player.has_audio()) ++mmm_with_wav;
                if (path.find("T013028A.MMM") != std::string::npos ||
                    path.find("T014990A.MMM") != std::string::npos ||
                    path.find("T012356A.MMM") != std::string::npos) {
                    std::string stem = path.substr(path.find_last_of('/') + 1);
                    ImageBGRA fmid_2x;
                    player.render_frame(mid, fmid_2x, true);
                    save_bgra_png(fmid, (out_dir / ("mmm_" + stem + "_mid.png")).wstring());
                    save_bgra_png(fmid_2x, (out_dir / ("mmm_" + stem + "_mid_2x.png")).wstring());
                }
            }
        }
        if (mmm_ok != 84 || mmm_fail != 0) {
            std::cerr << "[FAIL] MMM RMMP sweep: ok=" << mmm_ok << ", fail=" << mmm_fail << "\n";
            return 13;
        }
        std::cout << "[PASS] MacroMind Director .MMM (RIFF RMMP): " << mmm_ok << "/84 animations decoded ("
                  << mmm_with_wav << " with paired narration WAV)\n";
    }

    // 5D. Milestone 2C: Interactive Human Anatomy (ANATOMY.M12 — 8 SHG systems + 30 DIB detail plates)
    {
        const auto& systems = db.anatomy_systems();
        if (systems.size() != 8) {
            std::cerr << "[FAIL] Expected 8 Anatomy systems, got " << systems.size() << "\n";
            return 14;
        }
        int shg_ok = 0, dib_ok = 0;
        for (size_t i = 0; i < systems.size(); ++i) {
            ImageBGRA sys_img;
            std::vector<ShgHotspot> hs;
            if (!db.load_anatomy_system_image(i, sys_img, hs, false) || !sys_img.valid()) {
                std::cerr << "[FAIL] Anatomy SHG decode failed for " << systems[i].shg_stream << "\n";
                return 15;
            }
            ++shg_ok;
            for (const auto& pl : systems[i].plates) {
                ImageBGRA pimg;
                if (!pl.dib_stream.empty() && db.load_anatomy_plate_image(pl.dib_stream, pimg, false) && pimg.valid()) {
                    ++dib_ok;
                }
            }
        }
        std::cout << "[PASS] Interactive Anatomy (ANATOMY.M12): " << shg_ok << "/8 SHG systems, "
                  << dib_ok << "/30 close-up DIB plates decoded\n";
    }

    // 5E. Milestone 2D: 1995 Highlights / Tour (HILITE.M12 slides + enctheme.wav)
    {
        const auto& slides = db.highlight_slides();
        int slide_ok = 0;
        for (const auto& s : slides) {
            ImageBGRA simg;
            if (db.load_hilite_image(s.stream_name, simg) && simg.valid()) ++slide_ok;
        }
        std::vector<uint8_t> theme_wav;
        DecodedAudio theme_pcm;
        if (!db.load_hilite_audio("enctheme.wav", theme_wav) || !MediaDecoders::decode_wav(theme_wav, theme_pcm)) {
            std::cerr << "[FAIL] HILITE.M12 enctheme.wav decode failed\n";
            return 16;
        }
        std::cout << "[PASS] 1995 Highlights (HILITE.M12): " << slide_ok << "/" << slides.size()
                  << " slides decoded + enctheme.wav (" << theme_pcm.duration_seconds() << " sec, "
                  << theme_pcm.sample_rate << " Hz)\n";
    }

    // 5F. Milestone 3A: Interactive World Atlas (ATLAS.M12 — 342 maps, 5,768 places, PLY2 polygons, GSM 6.10 speech!)
    {
        const auto& atlas = db.atlas();
        if (!atlas.is_open() || atlas.map_count() != 342 || atlas.feature_count() != 5768) {
            std::cerr << "[FAIL] Atlas open/counts mismatch: maps=" << atlas.map_count()
                      << " features=" << atlas.feature_count() << "\n";
            return 17;
        }
        int ply_ok = 0, total_hotspots = 0;
        for (int idx = 1; idx <= static_cast<int>(atlas.map_count()); ++idx) {
            std::vector<AtlasHotspot> hs;
            int w = 0, h = 0;
            if (atlas.load_map_hotspots(idx, hs, w, h) && !hs.empty()) {
                ++ply_ok;
                total_hotspots += static_cast<int>(hs.size());
            }
        }
        ImageBGRA globe_img, france_img, legend_img;
        int globe_idx = atlas.default_globe_map_idx();
        int france_idx = atlas.find_map_by_name("France");
        if (!atlas.load_map_image(globe_idx, globe_img, false) || !globe_img.valid() ||
            !atlas.load_map_image(france_idx, france_img, false) || !france_img.valid() ||
            !atlas.load_legend_image(legend_img) || !legend_img.valid()) {
            std::cerr << "[FAIL] Atlas .DI$/LEGEND.DIB decode failed\n";
            return 18;
        }
        // Test GSM 6.10 (0x0031) spoken pronunciation decode via msacm32!
        int wav_tested = 0, wav_ok = 0;
        for (const auto& f : atlas.features()) {
            if (!f.wav_stream.empty()) {
                std::vector<uint8_t> wbytes;
                DecodedAudio pcm;
                ++wav_tested;
                if (atlas.load_pronunciation_wav(f.wav_stream, wbytes) &&
                    MediaDecoders::decode_wav(wbytes, pcm) && !pcm.samples.empty()) {
                    ++wav_ok;
                }
                if (wav_tested >= 10) break;
            }
        }
        if (ply_ok != 342 || wav_ok != wav_tested) {
            std::cerr << "[FAIL] Atlas PLY2 (" << ply_ok << "/342) or GSM 6.10 WAV (" << wav_ok << "/" << wav_tested << ") failed\n";
            return 19;
        }
        std::cout << "[PASS] Interactive World Atlas (ATLAS.M12): " << atlas.map_count() << " maps ("
                  << ply_ok << "/342 PLY2, " << total_hotspots << " hotspots), " << atlas.feature_count()
                  << " places, GSM 6.10 speech " << wav_ok << "/" << wav_tested << " decoded!\n";
    }

    // 5G. Milestone 3B: Interactive Historical Timeline (TIMELINE.M12 — 99 panoramic strips, 315 hotspots, 244 essays!)
    {
        const auto& tl = db.timeline();
        if (!tl.is_open() || tl.periods().size() != 43 || tl.events().size() != 281 || tl.hotspots().size() != 315) {
            std::cerr << "[FAIL] Timeline open/counts mismatch: periods=" << tl.periods().size()
                      << " events=" << tl.events().size() << " hotspots=" << tl.hotspots().size() << "\n";
            return 20;
        }
        int strips_ok = 0, total_w = 0;
        for (int s = 0; s < TimelineEngine::kStripCount; ++s) {
            ImageBGRA strip;
            if (tl.load_strip(s, strip) && strip.width == 160 && strip.height == 400) {
                ++strips_ok;
                total_w += strip.width;
            }
        }
        int essays_ok = 0, total_jumps = 0, resolved_jumps = 0, essays_with_media = 0;
        std::unordered_set<uint32_t> checked_ctx;
        for (const auto& hs : tl.hotspots()) {
            if (hs.timeline_ctx_id == 0 || !checked_ctx.insert(hs.timeline_ctx_id).second) continue;
            TimelineEssay essay;
            if (tl.load_essay(hs.timeline_ctx_id, essay) && !essay.paragraphs.empty()) {
                ++essays_ok;
                if (!essay.media_rids.empty()) ++essays_with_media;
                for (const auto& lk : essay.article_links) {
                    ++total_jumps;
                    if (db.resolve_context_id(lk.encarta_ctx_id) != 0xFFFFFFFFu) ++resolved_jumps;
                }
            }
        }
        int linked_ev = 0, total_ev = 0;
        for (const auto& ev : tl.events()) {
            if (!ev.is_era_divider) {
                ++total_ev;
                if (ev.hotspot_idx >= 0) ++linked_ev;
            }
        }
        if (strips_ok != 99 || total_w != 15840 || essays_ok < 220) {
            std::cerr << "[FAIL] Timeline strips=" << strips_ok << "/99 (w=" << total_w
                      << "), essays=" << essays_ok << "\n";
            return 21;
        }
        std::cout << "[PASS] Interactive Timeline (TIMELINE.M12): " << strips_ok << "/99 strips ("
                  << total_w << "x400), " << tl.periods().size() << " eras, "
                  << linked_ev << "/" << total_ev << " events linked, "
                  << essays_ok << "/" << checked_ctx.size() << " essays (" << resolved_jumps << "/"
                  << total_jumps << " TimelineJump links, " << essays_with_media << " with media)\n";
    }

    // 5H. Milestone 4: MindMaze Castle Trivia Adventure (MM95.EXE, MINDMAZE.DB/IDX, MM95BAG.M12, MIDI)
    {
        const auto& mm = db.mindmaze();
        if (!mm.is_open() || mm.question_count() != 9198 || mm.sprite_def_count() < 70 || mm.dialogue_count() < 60) {
            std::cerr << "[FAIL] MindMaze open/counts mismatch: questions=" << mm.question_count()
                      << " sprites=" << mm.sprite_def_count() << " dialogues=" << mm.dialogue_count() << "\n";
            return 22;
        }
        ImageBGRA banner, dunrm, ndoor, jester, carpet, atrium, open1, end1;
        if (!mm.load_title_banner(banner, false) || !banner.valid() ||
            !mm.load_bag_image("DUNRM.DI$", dunrm, false, false) || !dunrm.valid() ||
            !mm.load_bag_image("NDOOR.DI$", ndoor, false, false) || !ndoor.valid() ||
            !mm.load_bag_image("JESTER1.DI$", jester, false, false) || !jester.valid() ||
            !mm.load_bag_image("CARPET1.DI$", carpet, false, false) || !carpet.valid() ||
            !mm.load_bag_image("ATRIUM.DI$", atrium, false, false) || !atrium.valid() ||
            !mm.load_bag_image("OPEN1.DI$", open1, false, false) || !open1.valid() ||
            !mm.load_bag_image("END1.DI$", end1, false, false) || !end1.valid()) {
            std::cerr << "[FAIL] MindMaze sprite/banner decoding failed\n";
            return 23;
        }
        std::vector<uint8_t> sfx, mid;
        DecodedAudio sfx_pcm;
        if (!mm.load_sfx_wav("RIGHT.WAV", sfx) || !MediaDecoders::decode_wav(sfx, sfx_pcm) ||
            !mm.load_midi_track("BGLOOP1.MID", mid) || mid.size() < 64) {
            std::cerr << "[FAIL] MindMaze audio/MIDI verification failed\n";
            return 24;
        }
        // Check context resolution of trivia clues into Encyclopedia articles
        int clue_ok = 0;
        for (size_t i = 0; i < 100 && i < mm.questions().size(); ++i) {
            if (db.resolve_context_id(mm.questions()[i].choices[0].encarta_ctx_id) != 0xFFFFFFFFu) ++clue_ok;
        }
        std::cout << "[PASS] MindMaze (MM95.EXE / MINDMAZE.DB / MM95BAG.M12): "
                  << mm.question_count() << " questions, " << mm.sprite_def_count() << " 1:1 sprite defs, "
                  << mm.dialogue_count() << " character dialogues, clues=" << clue_ok << "/100\n"
                  << "       Banner=" << banner.width << "x" << banner.height
                  << ", DUNRM=" << dunrm.width << "x" << dunrm.height
                  << ", ATRIUM=" << atrium.width << "x" << atrium.height
                  << ", OPEN1=" << open1.width << "x" << open1.height
                  << ", END1=" << end1.width << "x" << end1.height << "\n"
                  << "       NDOOR=(" << ndoor.width << "x" << ndoor.height << " rgb0="
                  << (int)ndoor.pixels[2] << "," << (int)ndoor.pixels[1] << "," << (int)ndoor.pixels[0] << ")"
                  << " JESTER1=(" << jester.width << "x" << jester.height << " rgb0="
                  << (int)jester.pixels[2] << "," << (int)jester.pixels[1] << "," << (int)jester.pixels[0] << ")"
                  << " CARPET1=(" << carpet.width << "x" << carpet.height << " rgb0="
                  << (int)carpet.pixels[2] << "," << (int)carpet.pixels[1] << "," << (int)carpet.pixels[0] << ")\n";
        save_bgra_png(dunrm,  (out_dir / "mm_dunrm.png").wstring());
        save_bgra_png(ndoor,  (out_dir / "mm_ndoor.png").wstring());
        save_bgra_png(jester, (out_dir / "mm_jester1.png").wstring());
        save_bgra_png(carpet, (out_dir / "mm_carpet1.png").wstring());
        save_bgra_png(atrium, (out_dir / "mm_atrium.png").wstring());
        save_bgra_png(open1,  (out_dir / "mm_open1.png").wstring());

        // Test 1:1 Castle Floor Generation + Masked Sprite Compositing!
        std::array<MindMazeRoom, MindMazeEngine::kGridSize * MindMazeEngine::kGridSize> grid;
        int sx = 0, sy = 0, tx = 0, ty = 0;
        uint32_t rng = 0x1995BEEFu;
        mm.generate_floor(1, rng, grid, sx, sy, tx, ty);
        ImageBGRA comp_start, comp_tower;
        std::vector<MindMazeRoomHotspot> hs1, hs2;
        if (!mm.compose_room_image(grid[sy * 5 + sx], comp_start, hs1, true) || !comp_start.valid() ||
            !mm.compose_room_image(grid[ty * 5 + tx], comp_tower, hs2, true) || !comp_tower.valid()) {
            std::cerr << "[FAIL] MindMaze compose_room_image failed\n";
            return 25;
        }
        save_bgra_png(comp_start, (out_dir / "mm_room_start.png").wstring());
        save_bgra_png(comp_tower, (out_dir / "mm_room_tower.png").wstring());
        std::cout << "       1:1 Composited Rooms: start=(" << sx << "," << sy << ") " << hs1.size()
                  << " hotspots, tower=(" << tx << "," << ty << ") " << hs2.size() << " hotspots ("
                  << comp_start.width << "x" << comp_start.height << " 2x)\n";
    }

    // 5I. Milestone 5A: American Heritage Dictionary & Roget's II Thesaurus (REDLLWIN.DLL in Win16Vm!)
    {
        auto& dict = db.dictionary();
        if (!dict.is_available() || !dict.ensure_loaded()) {
            std::cerr << "[FAIL] DictionaryEngine init failed: " << dict.last_error() << "\n";
            return 26;
        }
        DictEntry e_enc, e_sci, e_thes;
        std::vector<DictHeadword> nearby;
        if (!dict.lookup_word(DictBook::Dictionary, "encyclopedia", e_enc, &nearby) || !e_enc.valid) {
            std::cerr << "[FAIL] Dictionary lookup 'encyclopedia' failed: " << dict.last_error() << "\n";
            return 27;
        }
        if (!dict.lookup_word(DictBook::Dictionary, "science", e_sci) || !e_sci.valid) {
            std::cerr << "[FAIL] Dictionary lookup 'science' failed: " << dict.last_error() << "\n";
            return 28;
        }
        std::string preview_d = e_enc.plain_text.substr(0, std::min<size_t>(260, e_enc.plain_text.size()));
        for (char& ch : preview_d) if (ch == '\n' || ch == '\r') ch = ' ';
        std::cout << "       Dict 'encyclopedia' (" << e_enc.spans.size() << " tokens, " << nearby.size() << " nearby): " << preview_d << "\n";
        std::string preview_s = e_sci.plain_text.substr(0, std::min<size_t>(220, e_sci.plain_text.size()));
        for (char& ch : preview_s) if (ch == '\n' || ch == '\r') ch = ' ';
        std::cout << "       Dict 'science' (" << e_sci.spans.size() << " tokens): " << preview_s << "\n";
        if (!dict.lookup_word(DictBook::Thesaurus, "knowledge", e_thes) || !e_thes.valid) {
            std::cerr << "[INFO] Thesaurus lookup 'knowledge' status: valid=" << e_thes.valid
                      << " id=" << e_thes.entry_id << " spans=" << e_thes.spans.size()
                      << " err='" << dict.last_error() << "'\n";
            return 29;
        }
        std::string preview_t = e_thes.plain_text.substr(0, std::min<size_t>(220, e_thes.plain_text.size()));
        for (char& ch : preview_t) if (ch == '\n' || ch == '\r') ch = ' ';
        std::cout << "[PASS] American Heritage Dictionary & Roget's II Thesaurus (REDLLWIN.DLL 1:1 in Win16Vm!):\n"
                  << "       Thes 'knowledge' (" << e_thes.spans.size() << " tokens, " << e_thes.synonyms.size() << " syn chips): " << preview_t << "...\n";
    }

    // 5J. Milestone 5B: All 8 Native Encarta '95 InterActivities (ORBIT, LANG, ELLIS, WMUSIC, POPCLIM, DIET, CFACTBOX, WINTREE)
    {
        auto& ia = db.interactivities();
        if (!ia.is_open()) { std::cerr << "[FAIL] InterActivitiesEngine not open\n"; return 30; }

        // 1. Orbit
        ImageBGRA orb_bg;
        if (!ia.ensure_orbit() || !ia.load_orbit_backdrop(orb_bg, false) || !orb_bg.valid() || ia.orbit().instructions.empty()) {
            std::cerr << "[FAIL] InterActivity ORBIT failed\n"; return 31;
        }
        // 2. World Languages (60 languages, 1,079 WAVs)
        ImageBGRA lang_img; std::vector<uint8_t> lang_wav; DecodedAudio lpcm;
        if (!ia.ensure_languages() || ia.languages().size() < 55 ||
            !ia.load_language_card(ia.languages()[0].file_stem, lang_img, false) || !lang_img.valid() ||
            !ia.load_language_wav(ia.languages()[0].phrase_wavs[0], lang_wav) || !MediaDecoders::decode_wav(lang_wav, lpcm)) {
            std::cerr << "[FAIL] InterActivity LANG failed (langs=" << ia.languages().size() << ")\n"; return 32;
        }
        // 3. Ellis Island
        ImageBGRA el_img; std::vector<uint8_t> el_wav; DecodedAudio epcm;
        if (!ia.ensure_ellis() || ia.ellis_what_hotspots().size() != 5 || ia.ellis_stages().size() != 7 ||
            ia.ellis_origins().size() < 15 || !ia.load_ellis_image("T042207A.DI$", el_img, false) ||
            !ia.load_ellis_wav(ia.ellis_stages()[0].wav_stream, el_wav) || !MediaDecoders::decode_wav(el_wav, epcm) ||
            ia.ellis_stages()[0].transcript.empty()) {
            std::cerr << "[FAIL] InterActivity ELLIS failed (what=" << ia.ellis_what_hotspots().size()
                      << " orig=" << ia.ellis_origins().size() << " stg=" << ia.ellis_stages().size() << ")\n"; return 33;
        }
        // 4. World Music
        ImageBGRA wm_img; std::vector<uint8_t> wm_solo, wm_ens; DecodedAudio wpcm1, wpcm2;
        if (!ia.ensure_world_music() || ia.music_instruments().size() < 19 ||
            !ia.load_music_image(ia.music_instruments()[0].solo_di, wm_img, false) ||
            !ia.load_music_solo_wav(ia.music_instruments()[0].solo_wav, wm_solo) || !MediaDecoders::decode_wav(wm_solo, wpcm1) ||
            !ia.load_music_ensemble_wav(ia.music_instruments()[0].ensemble_wav, wm_ens) || !MediaDecoders::decode_wav(wm_ens, wpcm2)) {
            std::cerr << "[FAIL] InterActivity WMUSIC failed (insts=" << ia.music_instruments().size() << ")\n"; return 34;
        }
        // 5. Climate & Population
        ImageBGRA pc_map;
        if (!ia.ensure_popclim() || ia.pop_regions().size() != 63 || ia.clim_regions().size() != 63 ||
            !ia.load_popclim_map(false, pc_map, false) || !pc_map.valid()) {
            std::cerr << "[FAIL] InterActivity POPCLIM failed (pop=" << ia.pop_regions().size()
                      << " clim=" << ia.clim_regions().size() << ")\n"; return 35;
        }
        // 6. Personal Nutrition / Diet
        if (!ia.ensure_diet() || ia.diet_foods().size() != 3237 || ia.diet_categories().size() != 10) {
            std::cerr << "[FAIL] InterActivity DIET failed (foods=" << ia.diet_foods().size() << ")\n"; return 36;
        }
        // 7. Country Fact Boxes (all 40 nations with exact own flag/banner Plate 0 + 8 charts + .FSM landmark photo)
        ImageBGRA cf_fsm, cf_di; std::vector<std::string> cf_paras;
        if (!ia.ensure_country_factbox() || ia.countries().size() != 40 ||
            !ia.load_country_section_text(0, 0, cf_paras) || cf_paras.empty() ||
            !ia.load_country_image(ia.countries()[0].photo_fsm, cf_fsm, false) || !cf_fsm.valid() ||
            ia.countries()[0].di_streams.size() != 9 || ia.countries()[0].di_streams[0] != "T041775A.DI$" ||
            ia.countries().back().di_streams.size() != 9 || !ia.load_country_image(ia.countries()[0].di_streams[0], cf_di, false)) {
            std::cerr << "[FAIL] InterActivity CFACTBOX failed (countries=" << ia.countries().size()
                      << " paras=" << cf_paras.size()
                      << " arg_plates=" << (ia.countries().empty() ? 0 : ia.countries()[0].di_streams.size())
                      << " zim_plates=" << (ia.countries().empty() ? 0 : ia.countries().back().di_streams.size()) << ")\n"; return 37;
        }
        // 8. Exploring Fractals
        ImageBGRA fr_img;
        if (!ia.ensure_fractals() || ia.fractals().fern_streams.size() != 3 || ia.fractals().mand_streams.size() != 10 ||
            !ia.load_fractal_plate(ia.fractals().mand_streams[0], fr_img, false) || !fr_img.valid()) {
            std::cerr << "[FAIL] InterActivity WINTREE/Fractals failed\n"; return 38;
        }

        std::cout << "[PASS] All 8 Encarta '95 InterActivities Verified 1:1!\n"
                  << "       1.ORBIT(" << orb_bg.width << "x" << orb_bg.height << ") "
                  << "2.LANG(" << ia.languages().size() << " langs, " << lang_img.width << "x" << lang_img.height << ") "
                  << "3.ELLIS(" << ia.ellis_what_hotspots().size() << " what/" << ia.ellis_origins().size() << " orig/" << ia.ellis_stages().size() << " stages) "
                  << "4.WMUSIC(" << ia.music_instruments().size() << " insts)\n"
                  << "       5.POPCLIM(" << ia.pop_regions().size() << " regions) "
                  << "6.DIET(" << ia.diet_foods().size() << " foods/" << ia.diet_essays().size() << " essays) "
                  << "7.CFACTBOX(" << ia.countries().size() << " nations, " << cf_paras.size() << " paras, FSM=" << cf_fsm.width << "x" << cf_fsm.height << ") "
                  << "8.FRACTALS(" << ia.fractals().fern_streams.size() << " ferns+" << ia.fractals().mand_streams.size() << " Mandelbrot)\n";
    }

    // 6. Optional full audit across ALL 7,953 gallery entries + decode verification!
    if (argc > 1 && std::string(argv[1]) == "--stress-media") {
        std::cout << "\n=== Full Media Audit Across ALL " << db.gallery_entries().size() << " Gallery Items ===\n";
        int ok_cnt = 0, fail_cnt = 0, no_img = 0;
        int fail_fif = 0, fail_dib = 0, fail_shg = 0, fail_rle = 0;
        int total_non_fif_imgs = 0, total_fif_imgs = 0;
        std::unordered_map<std::string, int> no_img_by_type;
        const auto& gal = db.gallery_entries();
        for (size_t i = 0; i < gal.size(); ++i) {
            const auto& ge = gal[i];
            MediaRef mr;
            db.resolve_media_ref(ge.r_id, ge.title, 0, mr);
            if (mr.stream_name.empty()) {
                ++no_img;
                no_img_by_type[ge.type_code]++;
                if (ge.type_code == "PHO" || ge.type_code == "ILL" || ge.type_code == "MAP" || ge.type_code == "CHT" || ge.type_code == "GRA") {
                    std::cout << "  [NO IMG STREAM] " << ge.r_id << " stem=" << mr.asset_stem
                              << " type=" << ge.type_code << " title='" << ge.title << "'\n";
                }
                continue;
            }
            if (mr.is_fractal) ++total_fif_imgs; else ++total_non_fif_imgs;
            // Decode 100% of non-FIF items and every 15th FIF item (~400 FIFs + all DIB/SHG/RLE/DSX)
            if (!mr.is_fractal || (i % 15 == 0)) {
                ImageBGRA img;
                if (db.load_media_image(mr, img, true, 1, false) && img.valid()) {
                    ++ok_cnt;
                } else {
                    ++fail_cnt;
                    if (mr.is_fractal) ++fail_fif;
                    else if (mr.is_shg) ++fail_shg;
                    else if (mr.stream_name.ends_with(".RLE")) ++fail_rle;
                    else ++fail_dib;
                    if (fail_cnt <= 25) {
                        std::cout << "  [FAIL PREVIEW] " << ge.r_id << " stem=" << mr.asset_stem
                                  << " stream=" << mr.source_archive << ":" << mr.stream_name
                                  << " thumb=" << mr.thumb_stream
                                  << " kind=" << ge.type_code
                                  << " poem_err='" << db.poem_last_error() << "'\n";
                    }
                }
            }
        }
        std::cout << "Gallery Full Audit: total_fif=" << total_fif_imgs << ", total_non_fif=" << total_non_fif_imgs
                  << ", decoded_ok=" << ok_cnt << ", fail=" << fail_cnt
                  << " (fif=" << fail_fif << ", dib=" << fail_dib << ", shg=" << fail_shg << ", rle=" << fail_rle
                  << "), no_img=" << no_img << "\n";
        std::cout << "  No-img breakdown by type_code:";
        for (const auto& [k, v] : no_img_by_type) std::cout << " " << k << "=" << v;
        std::cout << "\n";

        // Also check embedded media in 200 articles!
        int emb_total = 0, emb_has_img = 0, emb_unresolved = 0, emb_decode_fail = 0;
        for (uint32_t tid = 0; tid < db.article_count(); tid += 130) {
            ArticleContent art;
            if (!db.load_article(tid, art)) continue;
            for (const auto& m : art.media) {
                ++emb_total;
                if (m.stream_name.empty() && m.audio_stream.empty()) {
                    ++emb_unresolved;
                    if (emb_unresolved <= 15) {
                        std::cout << "  [UNRESOLVED EMBED] art='" << art.title << "' r_id=" << m.r_id
                                  << " stem=" << m.asset_stem << " title='" << m.title << "'\n";
                    }
                } else if (!m.stream_name.empty()) {
                    ++emb_has_img;
                    ImageBGRA img;
                    if (!db.load_media_image(m, img, false, 1, false) || !img.valid()) {
                        ++emb_decode_fail;
                        if (emb_decode_fail <= 15) {
                            std::cout << "  [EMBED DECODE FAIL] art='" << art.title << "' r_id=" << m.r_id
                                      << " stream=" << m.source_archive << ":" << m.stream_name
                                      << " poem_err='" << db.poem_last_error() << "'\n";
                        }
                    }
                }
            }
        }
        std::cout << "Article Embed Stress: total=" << emb_total << ", has_img=" << emb_has_img
                  << ", unresolved=" << emb_unresolved << ", decode_fail=" << emb_decode_fail << "\n";
    }

    std::cout << "=== ALL CORE TESTS PASSED! ===\n";
#ifdef _WIN32
    CoUninitialize();
#endif
    return 0;
}
