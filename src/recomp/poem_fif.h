#pragma once

#include "core/iso_fs.h"
#include "core/media_decoders.h"
#include "recomp/win16_vm.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace encarta {

// 1:1 Iterated Systems POEM Fractal Image (.FIF / .FSM) decoder backed by POEMWINC.DLL
// loaded directly from disk01.iso at runtime via Win16Vm.
// Supports true 24-bit color reconstruction AND native 2x/3x resolution-independent fractal upscaling!
class PoemFifDecoder {
public:
    PoemFifDecoder() = default;

    // Loads ENCARTA/POEMWINC.DLL from the ISO/directory and initializes LibMain.
    bool init(const IsoFilesystem& fs);
    bool is_ready() const { return ready_; }

    static bool is_fif(const uint8_t* data, size_t size);

    // Queries the base fractal dimensions without decompressing pixels.
    bool get_dimensions(const uint8_t* data, size_t size, int& out_w, int& out_h);

    // Decodes a .FIF/.FSM image into 32-bit BGRA (24-bit truecolor fractal output).
    // `scale` (1, 2, or 3) invokes POEM's native resolution-independent fractal super-resolution!
    bool decode(const uint8_t* data, size_t size, ImageBGRA& out, int scale = 1);
    bool decode(const std::vector<uint8_t>& buf, ImageBGRA& out, int scale = 1) {
        return decode(buf.data(), buf.size(), out, scale);
    }

    const std::string& last_error() const { return last_error_; }

private:
    std::mutex mutex_;
    Win16Vm vm_;
    bool ready_ = false;
    std::string last_error_;

    uint16_t seg_create_ = 0, off_create_ = 0;
    uint16_t seg_base_ = 0, off_base_ = 0;
    uint16_t seg_destroy_ = 0, off_destroy_ = 0;
    uint16_t seg_decomp_ = 0, off_decomp_ = 0;
};

} // namespace encarta
