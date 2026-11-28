<div align="center">

# Microsoft Encarta '95 — Native C++20 Recomp & Modernized Remaster

[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux%20%7C%20macOS-0078D6?style=for-the-badge)](https://github.com/albatrossSKY/encarta95-recomp/releases)
[![Language](https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)](#architecture--reverse-engineering)
[![Graphics](https://img.shields.io/badge/UI-Direct2D%20%7C%20SDL3%20%2B%20Blend2D-14B8A6?style=for-the-badge)](#visual-showcase)
[![License](https://img.shields.io/badge/License-MIT-DFAD52?style=for-the-badge)](LICENSE)

**A native C++20 hybrid recompilation, preservation engine, and High-DPI visual remaster of *Microsoft Encarta '95* (16-bit Windows 3.1 CD-ROM), for Windows, Linux and macOS.**

Streams **100% of authentic encyclopedia articles, 24-bit fractal photography, Indeo 3.2 video, Director animations, spoken audio, maps, timelines, Castle MindMaze, the American Heritage Dictionary & Roget's II Thesaurus, and all 8 InterActivities** directly from your original `disk01.iso` at runtime — **zero copyrighted disc assets are included in this repository.**

Windows is the original target. The Linux build is new, and the macOS build compiles and passes the disc-free tests but has not yet been run by hand. Screenshots below are from Windows.

<br/>

<img src="docs/screenshots/01_home.png" alt="Encarta '95 Native Windows 11 Remaster — Home Showcase" width="100%" />

</div>

---

## Highlights at a Glance

| Subsystem | Original 1995 Disc Data (Streamed Live from `disk01.iso`) | Native Implementation |
|---|---|---|
| **Encyclopedia & Pinpointer** | **26,249 articles**, **9 Areas / 93 Categories**, **45,458 `\|CONTEXT` links**, **7,249+ Gallery items** | Direct ISO 9660 VFS + MVFS `.M12` B-Tree/LZ77 engine + instant title/full-text Pinpointer |
| **POEM Fractal Photography** | **8,939 `.FIF`/`.FSM`** Iterated Systems fractal photos (`POEMWINC.DLL`) | Clean-room C++20 Win16 NE x86-16 + x87 VM executing `POEMWINC.DLL` 1:1 (true 24-bit + **2× native fractal super-res**) |
| **Video & Animations** | **29/29 Intel Indeo 3.2 `.AVI`** movies + **84/84 MacroMind Director `.MMM`** animations | Pure C++20 Indeo 3.2 YVU9 binary-tree VQ decoder (tables from `IR32.DL_`) + Director `RMMP` compositor |
| **Interactive Anatomy & 1995 Highlights** | **8 `.SHG`** anatomical systems (**30 `.DIB`** close-ups) + **27 `HILITE.M12`** tour slides | Clickable glowing `.SHG` hotspot maps + carousel with original `enctheme.wav` score |
| **Interactive World Atlas** | **342 maps** (5 zoom tiers), **11,461 `PLY2`** hotspots, **5,768 places**, **1,516 GSM 6.10** voices | Rotating 3D Globe, breadcrumb zoom, glowing vector overlays, live GSM 6.10 speech (`msacm32` on Windows, libgsm elsewhere) |
| **Interactive Timeline** | **99 panoramic strips (`15,840×400`)**, **43 eras**, **59 historical empire maps**, **234 essays** | Smooth drag/wheel panoramic mural (15,000,000 BC–AD 2000) with `TimelineJump` article links |
| **Castle MindMaze** | **9,198 trivia questions**, **72** 1:1 sprite descriptors, **67** monologues, **89 `.DI$`**, **35 `.WAV`**, **`.MID`** | Full 6-phase playable adventure with 1:1 double-wide mask compositor, fog-of-war mini-map & live Encarta clue loop |
| **Dictionary & Thesaurus** | **American Heritage Dictionary 3rd Ed.** (`REN3O410.DAT`) & **Roget's II Thesaurus** (`RENTF330.DAT`) | 1:1 `REDLLWIN.DLL` executed inside `Win16Vm` with in-memory VFS, Unicode IPA phonetics & clickable synonym chips |
| **All 8 InterActivities** | `ORBIT`, `LANG` (**60 langs / 1,080 WAVs**), `ELLIS`, `WMUSIC` (**20 insts**), `POPCLIM` (**63 regions**), `DIET` (**3,237 USDA foods**), `CFACTBOX` (**40 nations**), `WINTREE` (**Fractals**) | Unified InterActivities Studio with live RK4 orbital physics, real-time Mandelbrot deep-zoom, NRC RDA diet lab, interactive maps & audio |

---

## Visual Showcase

### 1. Core Encyclopedia, Fractal Remaster & Multimedia

<table>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/02_article_einstein.png" alt="Article View — Albert Einstein" />
      <p align="center"><b>Encyclopedia Reader (`Einstein, Albert`)</b> — Parchment &amp; Obsidian Dark themes, authentic <code>WTRMARK.DLL</code> category watermark, clickable hyperlinks, collapsible Outline, 33 See Also cross-references, and one-click <code>Define Word</code>.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/03_gallery_media.png" alt="Media Gallery" />
      <p align="center"><b>Multimedia Gallery</b> — Browse 7,249+ photos, illustrations, Indeo 3.2 videos, Director animations, maps, charts, and MS-ADPCM audio clips with priority background fractal decoding and High-DPI Lightbox.</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/04_anatomy.png" alt="Interactive Human Anatomy" />
      <p align="center"><b>Interactive Human Anatomy (<code>ANATOMY.M12</code>)</b> — All 8 clickable <code>.SHG</code> anatomical systems with glowing hotspot pins, 30 close-up <code>.DIB</code> plates, and direct Encyclopedia article jumps.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/05_highlights_1995.png" alt="1995 Highlights & Guided Tour" />
      <p align="center"><b>1995 Highlights &amp; Guided Tour (<code>HILITE.M12</code>)</b> — All 27 authentic 1995 tour slides, credits, and artwork in a widescreen carousel accompanied by <code>enctheme.wav</code> and voiceover narration.</p>
    </td>
  </tr>
</table>

### 2. Interactive World Atlas & Historical Timeline

<table>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/06_atlas_globe.png" alt="Interactive World Atlas — 3D Globe" />
      <p align="center"><b>Interactive World Atlas — 3D Rotating Globe (<code>ATLAS.M12</code>)</b> — Spin across 35 3D globes &amp; 342 maps (5 zoom tiers), search 5,768 places, and listen to 1,516 spoken place pronunciations (GSM 6.10).</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/07_atlas_france.png" alt="Interactive World Atlas — France Nation Zoom" />
      <p align="center"><b>Nation &amp; City Cartography (<code>PLY2</code> Vector Hotspots)</b> — 11,461 interactive vector polygon/circle hotspots with glowing borders, city beacons, cartographic scale bars, and <code>LEGEND.DIB</code>.</p>
    </td>
  </tr>
  <tr>
    <td colspan="2" align="center">
      <img src="docs/screenshots/08_timeline_1776.png" alt="Interactive Historical Timeline — 1776" width="88%" />
      <p align="center"><b>Interactive Historical Timeline (<code>TIMELINE.M12</code>)</b> — Seamless <b>15,840 × 400</b> illustrated mural across 99 <code>.RLE</code> strips (15,000,000 BC to AD 2000), 43 era anchors, 59 <code>TMAP</code> historical empire maps, and 234 illustrated essays with inline <code>TimelineJump</code> Encyclopedia links.</p>
    </td>
  </tr>
</table>

### 3. Castle MindMaze Trivia Adventure

<table>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/09_mindmaze_title.png" alt="Castle MindMaze Title Screen" />
      <p align="center"><b>Castle MindMaze Quest Setup (<code>MM95.EXE</code>)</b> — Authentic <code>#163</code> Celtic Dragon &amp; Jester artwork with 2× Lanczos-3 restoration, 4 Difficulty Levels, 9 Areas of Interest, 1995 Prologue Scrolls, and castle MIDI scores.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/10_mindmaze_room.png" alt="Castle MindMaze 1:1 Composited Chamber" />
      <p align="center"><b>1:1 Composited Castle Chambers (<code>MM95BAG.M12</code>)</b> — Exact 72-sprite placement table, double-wide <code>[Color | B&amp;W Mask]</code> unpacking, 67 character monologues, 5×5 fog-of-war mini-map, Match Flame pips, and live <i>Look Up Clue in Encarta</i> trivia loop across 9,198 questions.</p>
    </td>
  </tr>
</table>

### 4. American Heritage Dictionary & Roget's II Thesaurus (`REDLLWIN.DLL` 1:1 in `Win16Vm`)

<table>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/11_dictionary.png" alt="American Heritage Dictionary, 3rd Edition" />
      <p align="center"><b>American Heritage Dictionary, 3rd Ed. (<code>REN3O410.DAT</code>)</b> — Executes the real 16-bit <code>REDLLWIN.DLL</code> natively in <code>Win16Vm</code> with syllabified headwords, Unicode IPA phonetics decoded from <code>MSREF1</code> glyphs, etymologies, and run-on derivatives.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/12_thesaurus.png" alt="Roget's II: The New Thesaurus" />
      <p align="center"><b>Roget's II: The New Thesaurus (<code>RENTF330.DAT</code>)</b> — Full <code>REETPAR2</code>/<code>REENTRY</code> sense-tree traversal rendering multi-sense definitions and clickable teal synonym chips that cross-reference directly into the Dictionary.</p>
    </td>
  </tr>
</table>

### 5. All 8 Encarta '95 InterActivities

<table>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/13_interact_orbit.png" alt="Orbital Simulation — ORBIT.EXE" />
      <p align="center"><b>Orbital Simulation (<code>ORBIT.EXE</code>)</b> — Real-time 4th-order Runge-Kutta (RK4) Newtonian gravity lab over authentic <code>#105</code> artwork with drag-to-launch Moon &amp; velocity vector, orbital presets, live telemetry, and original challenge guides.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/14_interact_wmusic.png" alt="World Music Explorer — WMUSIC.EXE" />
      <p align="center"><b>World Music Explorer &amp; Game (<code>WMUSIC.EXE</code>)</b> — All 20 world instruments mapped onto <code>T042200A.DI$</code> with interactive <code>EXPLORE.PLY</code> pins, Solo &amp; Ensemble audio playback, photo/clue plates, and playable Listening Game.</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/screenshots/15_interact_cfactbox.png" alt="Country Fact Boxes — CFACTBOX.EXE" />
      <p align="center"><b>Country Fact Boxes (<code>CFACTBOX.EXE</code>)</b> — 40 world nations pairing 1:1 POEM <code>.FSM</code> landmark fractal photos, 9 <code>.DI$</code> flag/banner &amp; statistical chart plates, and 240 <code>|TOPIC</code> Fact Box essays linked to Encarta articles.</p>
    </td>
    <td width="50%">
      <img src="docs/screenshots/16_interact_fractals.png" alt="Exploring Fractals — WINTREE.EXE" />
      <p align="center"><b>Exploring Fractals (<code>WINTREE.EXE</code>)</b> — 4-tab studio featuring Ferns in Nature, click-to-zoom real-time Mandelbrot Deep-Zoom Lab (4 palettes + 10 original 1995 Art Matrix plates), and Recursive Fractal Tree Studio.</p>
    </td>
  </tr>
</table>

> **Plus 4 more full InterActivities included in the InterActivities Studio Hub:**
> - **World Languages (`LANG.EXE` + `LANGBAG.M12`)** — All **60 languages** (Albanian to Zulu), **1,080 spoken `.WAV` voice clips** across 18 phrases, native-script `.DI$` phrase cards, and side-by-side Language Comparison.
> - **Ellis Island Explorer (`ELLIS.EXE` + `ELLISBAG.M12`)** — 5 *What is Ellis Island?* hotspots (`WHATIS.PLY`), 23 *Point of Origin* regions (`POINTOF.PLY`), and 7 *Immigrant Experience* stages (`IMMEXP.PLY`) with authentic 1995 oral-history `.WAV` recordings & verbatim transcripts.
> - **Population & Climate Explorer (`POPCLIM.EXE`)** — All **63 US states & Canadian provinces** (1820–1991 census growth charts + ~125 cities climate charts) with **[A] vs [B]** side-by-side comparison.
> - **Personal Nutrition & Diet Lab (`DIET.EXE` + `BIGFOOD.FDB`)** — Searchable **3,237 USDA food database** (25 verified nutrients across 10 `*.CAT` groups), live Daily Meal Builder, real-time **1989 NRC RDA** gauges, and 18 nutrient essays.

---

## Architecture & Reverse Engineering

Microsoft Encarta '95 originally shipped as a 16-bit Windows 3.1 application relying on proprietary Microsoft MediaView (`MVFS` `.M12`) archives, KWAJ Method 3 compression, Iterated Systems POEM fractal compression (`POEMWINC.DLL`), Intel Indeo 3.2 video (`IR32.DL_`), MacroMind Director 3 (`RMMP`), and Houghton Mifflin's Reference Engine (`REDLLWIN.DLL`) — none of which run natively on 64-bit Windows 11.

`encarta95-recomp` solves this via a **hybrid native C++20 recompilation**:
- **Pure C++20 re-implementations** for every container, codec, game engine, simulation, and UI surface (ISO 9660, MVFS `.M12` B-Trees & LZ77, KWAJ Method 3 decompiled from `ENCART95.EXE` Seg 67, Indeo 3.2 YVU9 VQ decoder, Director `.MMM` player, MS-ADPCM/IMA-ADPCM/GSM 6.10/MIDI audio, NE resource parser, `PLY2` vector maps, Atlas, Timeline, MindMaze, and all 8 InterActivities).
- **Clean-room Win16 Protected-Mode VM (`Win16Vm`)** (`src/recomp/win16_vm.cpp`) implementing x86-16 protected-mode execution, x87 FPU math, LDT/selector huge-pointer arithmetic (`__AHINCR`), Win16 `KERNEL`/`USER` thunks, and an in-memory Virtual File System — allowing two proprietary 1995 16-bit DLLs loaded straight from `disk01.iso` (`POEMWINC.DLL` for 24-bit fractal reconstruction and `REDLLWIN.DLL` for American Heritage Dictionary & Roget's II Thesaurus lookup) to execute **1:1 natively inside a 64-bit process** with zero emulation overhead or external dependencies.
- **High-DPI UI** (Direct2D / DirectWrite on Windows; SDL3, Blend2D and HarfBuzz on Linux and macOS) with Lanczos-3 + edge-aware unsharp **2× Visual Restoration**, Parchment & Obsidian Dark reading themes, and zero-stall background priority decoding.

### Repository Layout

```text
encarta95-recomp/
├── CMakeLists.txt                       # C++20 build; Windows needs no third-party libraries
├── cmake/                               # Pinned Linux/macOS dependencies and fonts
├── docs/screenshots/                    # 16 High-DPI Windows 11 v1.0.0 showcase screenshots
├── src/
│   ├── main.cpp                         # Windows entry point (Per-Monitor DPI v2), CLI flags & ISO auto-discovery
│   ├── main_posix.cpp                   # Linux/macOS entry point
│   ├── core/
│   │   ├── iso_fs.h / .cpp              # Direct ISO 9660 & folder VFS reader
│   │   ├── m12_archive.h / .cpp         # MVFS .M12 B-Tree directory walker, 4KB LZ77 & LRU cache
│   │   ├── text_codec.h / .cpp          # Windows-1252 & UTF-8 conversion
│   │   ├── kwaj.h / .cpp                # 1:1 KWAJ Method 3 decompressor (LZ + 5 canonical Huffman trees)
│   │   ├── ne_resources.h / .cpp        # Win16 NE executable/DLL RT_BITMAP, RT_STRING & custom resource reader
│   │   ├── media_decoders.h / .cpp      # DIB/RLE/SHG/MS-ADPCM/IMA-ADPCM decoders + Lanczos-3 2x restoration
│   │   └── encarta_db.h / .cpp          # Unified Encyclopedia database (26,249 articles, Pinpointer, Gallery, Links)
│   ├── recomp/
│   │   ├── win16_vm.h / .cpp            # Clean-room Win16 NE x86-16 + x87 VM + in-memory VFS & KERNEL/USER thunks
│   │   └── poem_fif.h / .cpp            # 1:1 POEMWINC.DLL fractal decoder (1x & 2x native fractal super-resolution)
│   ├── media/
│   │   ├── avi_indeo3.h / .cpp          # Pure C++20 RIFF AVI + Intel Indeo 3.2 YVU9 VQ decoder (IR32.DL_ tables)
│   │   └── mmm_player.h / .cpp          # Pure C++20 MacroMind Director 3 (.MMM RIFF RMMP) animation engine
│   ├── audio/
│   │   ├── audio_player.h / .cpp        # Playback control + in-memory SMF .MID parser
│   │   ├── audio_win32.cpp              # WinMM waveOut & midiOut output
│   │   └── audio_sdl.cpp                # SDL3 output + TinySoundFont MIDI (Linux, macOS)
│   ├── atlas/
│   │   └── atlas_engine.h / .cpp        # Interactive World Atlas (342 maps, PLY2 hotspots, 5,768 places, GSM 6.10)
│   ├── timeline/
│   │   └── timeline_engine.h / .cpp     # Historical Timeline (99 strips, 43 eras, 59 empire maps, essays)
│   ├── mindmaze/
│   │   └── mindmaze_engine.h / .cpp     # Castle MindMaze (9,198 questions, 1:1 sprite compositor, SFX & MIDI)
│   ├── dict/
│   │   └── dictionary_engine.h / .cpp   # 1:1 REDLLWIN.DLL American Heritage Dictionary & Roget's II Thesaurus
│   ├── interact/
│   │   └── interactivities_engine.h/.cpp# All 8 Encarta '95 InterActivities (ORBIT..WINTREE)
│   ├── gfx/
│   │   ├── canvas.h                     # Platform-neutral 2D drawing & text interfaces
│   │   ├── d2d/                         # Direct2D / DirectWrite implementation (Windows)
│   │   └── blend2d/                     # Blend2D + HarfBuzz implementation (Linux, macOS)
│   ├── platform/
│   │   ├── host.h                       # Window, input, timers & dialog interface
│   │   ├── win32/                       # Win32 implementation
│   │   └── sdl/                         # SDL3 implementation (Linux, macOS)
│   └── ui/
│       ├── app.h / .cpp                 # Core application & Milestones 1–4 views
│       └── m5_views.cpp                 # Milestone 5 Dictionary, Thesaurus & 8 InterActivities Studio views
└── tests/
    ├── test_core.cpp                    # Comprehensive headless automated verification suite across all 5 milestones
    ├── test_unit.cpp                    # Disc-free unit tests (run in CI)
    └── test_text.cpp                    # Disc-free text layout tests (Linux, macOS)
```

---

## Quick Start

### Requirements
- **Windows 10 / Windows 11 (x64)**, **Linux (x86-64)**, or **macOS (Apple silicon)**
- **Your own original Microsoft Encarta '95 CD-ROM image (`disk01.iso`)** (or an extracted copy of the disc folder).
  - Place `disk01.iso` next to the executable, set the `ENCARTA95_ISO` environment variable, pass `--iso "path\to\disk01.iso"`, or click **ISO…** in the top-right toolbar to browse for it.

### Windows, Option A — Download Prebuilt Release
1. Download `encarta95-recomp-v1.0.0-win64.zip` from the [**Releases**](https://github.com/albatrossSKY/encarta95-recomp/releases) page.
2. Extract and run `encarta95.exe` (pointing it at your `disk01.iso`).

### Windows, Option B — Build from Source (MSVC / Visual Studio 2019+ Build Tools)
Zero third-party libraries or package managers are required — only standard Windows SDK headers (`d2d1`, `dwrite`, `windowscodecs`, `winmm`, `msacm32`, `comdlg32`).

```cmd
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
build\encarta95.exe --iso "path\to\disk01.iso"
```

### Linux and macOS (build from source)

Linux (x86-64) and macOS builds use SDL3, Blend2D and HarfBuzz in place of Direct2D. There are no prebuilt releases for them yet, and macOS has not been tested by hand.

You need CMake 3.28+, Ninja, a C++20 compiler and an internet connection for the first configure: CMake downloads pinned versions of the libraries and open-licensed fonts. On Ubuntu:

```sh
sudo apt install build-essential cmake ninja-build pkg-config libasound2-dev libpulse-dev libpipewire-0.3-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
  libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libdrm-dev libgbm-dev \
  libgl1-mesa-dev libegl1-mesa-dev libdbus-1-dev libudev-dev
sudo apt install timgm6mb-soundfont   # for MindMaze music
```

On macOS: `brew install cmake ninja`.

```sh
cmake --preset release
cmake --build --preset release
./build/encarta95 --iso /path/to/disk01.iso
```

The executable loads fonts from the `fonts/` folder beside it. MIDI music needs a General MIDI soundfont; set `ENCARTA95_SOUNDFONT` to a `.sf2` file if none is found. The command-line options below work the same way: run `./build/encarta95` in place of `build\encarta95.exe`. On macOS, Cmd acts as Ctrl.

### CLI Launch Options

```cmd
:: Open a specific Encyclopedia article, Dark reading theme, or Lightbox
build\encarta95.exe --iso "disk01.iso" --article "Einstein, Albert"
build\encarta95.exe --iso "disk01.iso" --article "Dinosaur" --dark

:: Jump straight into Atlas, Timeline, Castle MindMaze, Dictionary, Thesaurus, or InterActivities
build\encarta95.exe --iso "disk01.iso" --atlas France
build\encarta95.exe --iso "disk01.iso" --timeline-year 1776
build\encarta95.exe --iso "disk01.iso" --view mindmaze
build\encarta95.exe --iso "disk01.iso" --view dictionary --word encyclopedia
build\encarta95.exe --iso "disk01.iso" --view dictionary --word create --thesaurus
build\encarta95.exe --iso "disk01.iso" --ia hub         :: hub | orbit | lang | ellis | wmusic | popclim | diet | cfactbox | fractals

:: Headless high-DPI screenshot capture
build\encarta95.exe --iso "disk01.iso" --ia orbit --screenshot "orbit.png"
```

### Automated Verification Test Suite

Run the headless verification suite against your ISO to validate every engine across all 5 milestones:

```cmd
build\encarta95_test.exe "path\to\disk01.iso"
```

On Linux and macOS:

```sh
./build/encarta95_test /path/to/disk01.iso
ctest --preset release      # tests that need no disc
```

Expected output summary:
- **ISO Mount & Index**: ~90 ms (`26,249` articles, `9` top categories, `7,249` gallery items, `48` fonts)
- **POEMWINC.DLL Fractal Decode**: 1× & 2× native fractal super-resolution verified
- **Multimedia**: `29/29` Indeo 3.2 `.AVI`, `84/84` Director `.MMM`, `8/8` Anatomy `.SHG` + `30/30` `.DIB`, `27/27` `HILITE.M12` slides + `enctheme.wav`
- **World Atlas & Timeline**: `342/342` Atlas maps (`11,461` `PLY2` hotspots, `5,768` places, GSM 6.10 speech) + `99/99` Timeline strips (`15,840×400`, `43` eras, `236/238` events, `234/239` essays)
- **Castle MindMaze**: `9,198` questions, `72` sprite defs, `67` dialogues, `99/100` sampled clues resolved, `1272×602` 2× composited rooms
- **Dictionary, Thesaurus & 8 InterActivities**: `REDLLWIN.DLL` Dictionary & Roget's II Thesaurus verified + all 8 InterActivities (`ORBIT`, `LANG`, `ELLIS`, `WMUSIC`, `POPCLIM`, `DIET`, `CFACTBOX`, `WINTREE`) verified 1:1

---

## Legal & Preservation Notice

This project is an **independent, non-commercial software preservation & clean-room engine project** licensed under the [MIT License](LICENSE).

- **No copyrighted assets are included or distributed** in this repository or its releases (no `.ISO`, `.M12`, `.DAT`, `.DB`, `.DLL`, `.EXE`, `.FIF`, `.AVI`, `.WAV`, or font files from Microsoft Encarta '95).
- You must supply your own legally obtained copy of **Microsoft Encarta '95** (`disk01.iso`) to use this application.
- *Microsoft* and *Encarta* are trademarks of Microsoft Corporation; *The American Heritage Dictionary* and *Roget's II* are trademarks of their respective owners. This project is not affiliated with or endorsed by Microsoft Corporation.
