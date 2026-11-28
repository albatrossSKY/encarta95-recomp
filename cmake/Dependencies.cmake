# Windows needs no third-party code: everything below is for Linux and macOS.
if(WIN32)
    return()
endif()

include(FetchContent)

# libgsm (GSM 6.10 World Atlas pronunciations; Windows uses its own ACM codec)
FetchContent_Declare(libgsm
    URL https://www.quut.com/gsm/gsm-1.0.22.tar.gz
    URL_HASH SHA256=f0072e91f6bb85a878b2f6dbf4a0b7c850c4deb8049d554c65340b3bf69df0ac
)
FetchContent_MakeAvailable(libgsm)

set(gsm_sources)
foreach(name add code debug decode long_term lpc preprocess rpe gsm_destroy gsm_decode
             gsm_encode gsm_explode gsm_implode gsm_create gsm_print gsm_option short_term table)
    list(APPEND gsm_sources ${libgsm_SOURCE_DIR}/src/${name}.c)
endforeach()
add_library(gsm610 STATIC ${gsm_sources})
target_include_directories(gsm610 SYSTEM PUBLIC ${libgsm_SOURCE_DIR}/inc)
target_compile_definitions(gsm610 PRIVATE WAV49 SASR NeedFunctionPrototypes=1)
if(NOT MSVC)
    target_compile_options(gsm610 PRIVATE -w)
endif()

# stb (PNG writing). SOURCE_SUBDIR points nowhere so that only the sources are fetched.
FetchContent_Declare(stb
    URL https://github.com/nothings/stb/archive/6b5799bae8a1fe3792691ef4b72ae26434c3e799.tar.gz
    URL_HASH SHA256=87e9ecd2d2e0cb8fa35bf5a93ea6ca3999595ea4f0a4738ed1aac0a34cbd4da9
    SOURCE_SUBDIR do-not-build
)
FetchContent_MakeAvailable(stb)

option(ENCARTA95_SYSTEM_SDL3 "Use an installed SDL3 instead of building it" OFF)
if(ENCARTA95_SYSTEM_SDL3)
    find_package(SDL3 REQUIRED CONFIG)
else()
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)
    set(SDL_TEST_LIBRARY OFF)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.20.tar.gz
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(SDL3)
endif()

FetchContent_Declare(tinysoundfont
    URL https://github.com/schellingb/TinySoundFont/archive/a3621a19c6504885cd9583e6e26c35bc954fc8ec.tar.gz
    SOURCE_SUBDIR do-not-build
)
FetchContent_MakeAvailable(tinysoundfont)
