cmake_minimum_required(VERSION 3.20...3.28)
project(encarta95_recomp LANGUAGES CXX)

# The Linux/macOS dependencies need a C compiler and a newer CMake
if(NOT WIN32)
    if(CMAKE_VERSION VERSION_LESS 3.28)
        message(FATAL_ERROR "CMake 3.28 or newer is required to build on this platform")
    endif()
    enable_language(C)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W3 /utf-8 /EHsc /bigobj)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
endif()

include(cmake/Dependencies.cmake)
include(CTest)

# Core engine library (ISO, KWAJ, M12, NE resources, Encarta DB, Media Decoders, Win16 POEM Fractal VM, Audio)
add_library(encarta95_core STATIC
    src/core/iso_fs.cpp
    src/core/text_codec.cpp
    src/core/kwaj.cpp
    src/core/m12_archive.cpp
    src/core/ne_resources.cpp
    src/core/media_decoders.cpp
    src/core/encarta_db.cpp
    src/recomp/win16_vm.cpp
    src/recomp/poem_fif.cpp
    src/media/avi_indeo3.cpp
    src/media/mmm_player.cpp
    src/atlas/atlas_engine.cpp
    src/timeline/timeline_engine.cpp
    src/mindmaze/mindmaze_engine.cpp
    src/dict/dictionary_engine.cpp
    src/interact/interactivities_engine.cpp
    src/audio/audio_player.cpp
)

target_include_directories(encarta95_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

find_package(Threads REQUIRED)
target_link_libraries(encarta95_core PUBLIC Threads::Threads)

# x87 emulation must give the same results on every CPU: never fuse multiply-add
if(NOT MSVC)
    set_source_files_properties(src/recomp/win16_vm.cpp src/recomp/poem_fif.cpp
        PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

if(NOT WIN32)
    target_sources(encarta95_core PRIVATE src/audio/audio_sdl.cpp src/audio/tsf_impl.cpp)
    target_include_directories(encarta95_core SYSTEM PRIVATE ${tinysoundfont_SOURCE_DIR})
    target_link_libraries(encarta95_core PRIVATE SDL3::SDL3 gsm610)
else()
target_sources(encarta95_core PRIVATE src/audio/audio_win32.cpp)
target_link_libraries(encarta95_core PUBLIC
    winmm
    msacm32
    gdi32
    user32
)

endif()

# GUI application: Direct2D on Windows, SDL3 + Blend2D on Linux and macOS
if(WIN32)
add_executable(encarta95 WIN32
    src/main.cpp
    src/ui/app.cpp
    src/ui/m5_views.cpp
    src/gfx/d2d/d2d_canvas.cpp
    src/platform/win32/win32_host.cpp
)

target_link_libraries(encarta95 PRIVATE
    encarta95_core
    d2d1
    dwrite
    windowscodecs
    dwmapi
    shcore
    comdlg32
    ole32
    shell32
    uuid
)
if(MINGW)
    target_link_options(encarta95 PRIVATE -municode)  # entry point is wWinMain
endif()
else()
    add_library(encarta95_gfx STATIC
        src/gfx/blend2d/text_engine.cpp
        src/gfx/blend2d/blend2d_canvas.cpp
    )
    target_link_libraries(encarta95_gfx PUBLIC encarta95_core blend2d::blend2d PRIVATE hb_amalgam)
    target_include_directories(encarta95_gfx SYSTEM PRIVATE ${stb_SOURCE_DIR})

    add_executable(encarta95
        src/main_posix.cpp
        src/ui/app.cpp
        src/ui/m5_views.cpp
        src/platform/sdl/sdl_host.cpp
    )
    target_link_libraries(encarta95 PRIVATE encarta95_gfx SDL3::SDL3)
    # The app loads fonts from fonts/ beside the executable
    set_target_properties(encarta95 PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

# Headless verification & codec test suite
add_executable(encarta95_test
    tests/test_core.cpp
)

target_link_libraries(encarta95_test PRIVATE
    encarta95_core
)
if(WIN32)
    target_link_libraries(encarta95_test PRIVATE windowscodecs ole32 uuid)
else()
    target_include_directories(encarta95_test SYSTEM PRIVATE ${stb_SOURCE_DIR})
endif()

# Disc-free tests, safe to run in CI
if(BUILD_TESTING)
    add_executable(encarta95_unit_test tests/test_unit.cpp)
    target_link_libraries(encarta95_unit_test PRIVATE encarta95_core)
    add_test(NAME unit COMMAND encarta95_unit_test)
    if(NOT WIN32)
        add_executable(encarta95_text_test tests/test_text.cpp)
        target_link_libraries(encarta95_text_test PRIVATE encarta95_gfx)
        add_test(NAME text COMMAND encarta95_text_test ${ENCARTA95_FONT_DIR})
    endif()
endif()
