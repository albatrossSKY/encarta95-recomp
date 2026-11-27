cmake_minimum_required(VERSION 3.20)
project(encarta95_recomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W3 /utf-8 /EHsc /bigobj)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
endif()

# Core engine library (ISO, KWAJ, M12, NE resources, Encarta DB, Media Decoders, Win16 POEM Fractal VM, Audio)
add_library(encarta95_core STATIC
    src/core/iso_fs.cpp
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

target_link_libraries(encarta95_core PUBLIC
    winmm
    msacm32
    gdi32
    user32
)

# Native Windows 11 GUI application
add_executable(encarta95 WIN32
    src/main.cpp
    src/ui/d2d_app.cpp
    src/ui/d2d_m5_views.cpp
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

# Headless verification & codec test suite
add_executable(encarta95_test
    tests/test_core.cpp
)

target_link_libraries(encarta95_test PRIVATE
    encarta95_core
    windowscodecs
    ole32
    uuid
)
