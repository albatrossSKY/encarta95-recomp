#include "recomp/poem_fif.h"

#include <algorithm>
#include <cstring>

namespace encarta {

bool PoemFifDecoder::is_fif(const uint8_t* data, size_t size) {
    return data && size >= 16 && data[0] == 'F' && data[1] == 'T' && data[2] == 'C' && data[3] == 0;
}

bool PoemFifDecoder::init(const IsoFilesystem& fs) {
    std::lock_guard<std::mutex> lock(mutex_);
    ready_ = false;
    last_error_.clear();

    std::vector<uint8_t> dll_bytes;
    if (!fs.read_file("ENCARTA/POEMWINC.DLL", dll_bytes)) {
        if (!fs.read_file("ENCYC95/MM/INTERACT/POEMWINC.DLL", dll_bytes)) {
            last_error_ = "POEMWINC.DLL not found on ISO";
            return false;
        }
    }

    if (!vm_.load_ne_dll(dll_bytes.data(), dll_bytes.size())) {
        last_error_ = "Failed to load POEMWINC.DLL: " + vm_.last_error();
        return false;
    }

    if (!vm_.get_export(9, seg_create_, off_create_) ||
        !vm_.get_export(12, seg_base_, off_base_) ||
        !vm_.get_export(10, seg_destroy_, off_destroy_) ||
        !vm_.get_export(2, seg_decomp_, off_decomp_)) {
        last_error_ = "POEMWINC.DLL missing expected exports (2/9/10/12)";
        return false;
    }

    ready_ = true;
    return true;
}

bool PoemFifDecoder::get_dimensions(const uint8_t* data, size_t size, int& out_w, int& out_h) {
    out_w = 0;
    out_h = 0;
    if (!is_fif(data, size)) return false;
    // Fast path directly from FTC header (verified against FIFSTILL_BASE_IMAGE!)
    // Bytes 8..9 = width, 10..11 = height (little-endian uint16)
    out_w = static_cast<int>(data[8] | (data[9] << 8));
    out_h = static_cast<int>(data[10] | (data[11] << 8));
    return out_w > 0 && out_h > 0;
}

bool PoemFifDecoder::decode(const uint8_t* data, size_t size, ImageBGRA& out, int scale) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ready_) {
        last_error_ = "PoemFifDecoder not initialized";
        return false;
    }
    if (!is_fif(data, size)) {
        last_error_ = "Not a valid FTC/FIF fractal stream";
        return false;
    }
    scale = std::clamp(scale, 1, 4);

    // 1. Upload .FIF bytes into Win16 HGLOBAL
    uint16_t hFif = vm_.global_alloc(0x0002, static_cast<uint32_t>(size));
    if (!hFif) {
        last_error_ = "Win16 global_alloc failed for FIF buffer";
        return false;
    }
    std::memcpy(vm_.global_ptr(hFif), data, size);

    // Host scratch area on stack segment at 0xF000..0xF100
    const uint16_t scratch_seg = vm_.stack_seg();
    const uint16_t off_hObj  = 0xF000;
    const uint16_t off_origX = 0xF010;
    const uint16_t off_origY = 0xF012;
    const uint16_t off_baseW = 0xF014;
    const uint16_t off_baseH = 0xF016;
    const uint16_t off_hDib  = 0xF020;

    vm_.write16(scratch_seg, off_hObj, 0);
    vm_.write16(scratch_seg, off_hDib, 0);

    // 2. FIFSTILL_CREATE(lpFifData, &hObj)
    uint32_t rc = 0;
    bool ok = vm_.call_far(seg_create_, off_create_, {
        hFif, 0,                // lpFifData (seg, off)
        scratch_seg, off_hObj   // &hObj (seg, off)
    }, rc);
    if (!ok || (rc & 0xFFFF) != 0) {
        vm_.global_free(hFif);
        last_error_ = "FIFSTILL_CREATE failed: " + vm_.last_error();
        return false;
    }

    uint16_t hObj = vm_.read16(scratch_seg, off_hObj);
    if (!hObj) {
        vm_.global_free(hFif);
        last_error_ = "FIFSTILL_CREATE returned NULL object handle";
        return false;
    }

    // 3. FIFSTILL_BASE_IMAGE(lpObj, &origX, &origY, &baseW, &baseH)
    ok = vm_.call_far(seg_base_, off_base_, {
        hObj, 0,
        scratch_seg, off_origX,
        scratch_seg, off_origY,
        scratch_seg, off_baseW,
        scratch_seg, off_baseH
    }, rc);

    uint16_t origX = vm_.read16(scratch_seg, off_origX);
    uint16_t origY = vm_.read16(scratch_seg, off_origY);
    uint16_t baseW = vm_.read16(scratch_seg, off_baseW);
    uint16_t baseH = vm_.read16(scratch_seg, off_baseH);

    // 4. FIFSTILL_DESTROY(&hObj)
    uint32_t rc_destroy = 0;
    vm_.call_far(seg_destroy_, off_destroy_, { scratch_seg, off_hObj }, rc_destroy);

    if (!ok || baseW == 0 || baseH == 0) {
        vm_.global_free(hFif);
        last_error_ = "FIFSTILL_BASE_IMAGE failed: " + vm_.last_error();
        return false;
    }

    // Compute target dimensions for native fractal super-resolution (clamp to 1600px max to keep decode snappy)
    uint16_t outW = static_cast<uint16_t>(baseW * scale);
    uint16_t outH = static_cast<uint16_t>(baseH * scale);
    while ((outW > 1600 || outH > 1600) && scale > 1) {
        --scale;
        outW = static_cast<uint16_t>(baseW * scale);
        outH = static_cast<uint16_t>(baseH * scale);
    }

    // 5. Build PoemImgDesc (18 bytes) and PoemDecompParams (12 bytes) matching ENCART95.EXE Seg 31
    uint16_t hDesc = vm_.global_alloc(0x0002, 18);
    uint16_t hParams = vm_.global_alloc(0x0002, 12);
    if (!hDesc || !hParams) {
        if (hDesc) vm_.global_free(hDesc);
        if (hParams) vm_.global_free(hParams);
        vm_.global_free(hFif);
        last_error_ = "Win16 global_alloc failed for POEM structs";
        return false;
    }

    vm_.write8(hDesc, 0x00, 0);      // flags
    vm_.write8(hDesc, 0x01, 2);      // input_type = HGLOBAL memory buffer
    vm_.write16(hDesc, 0x02, hFif);  // HGLOBAL of .FIF data
    vm_.write16(hDesc, 0x04, 0);     // reserved
    vm_.write16(hDesc, 0x06, origX);
    vm_.write16(hDesc, 0x08, origY);
    vm_.write16(hDesc, 0x0A, outW);  // Target scaled width (matches ROI width)
    vm_.write16(hDesc, 0x0C, outH);  // Target scaled height (matches ROI height)
    vm_.write16(hDesc, 0x0E, outW);  // Full fractal output width (supports 2x/3x super-res!)
    vm_.write16(hDesc, 0x10, outH);  // Full fractal output height

    vm_.write16(hParams, 0x00, 2);     // output_mode = 2 -> 24-bit TrueColor DIB!
    vm_.write16(hParams, 0x02, 1);     // count = 1
    vm_.write16(hParams, 0x04, 0);     // lpImgDesc off
    vm_.write16(hParams, 0x06, hDesc); // lpImgDesc seg
    vm_.write16(hParams, 0x08, 0);     // num_colors = 0 (truecolor)
    vm_.write16(hParams, 0x0A, 0);     // hPalette = 0

    // 6. POEMCOLORDECOMPRESS(lpParams, &hOutDib, NULL, 0, 0)
    ok = vm_.call_far(seg_decomp_, off_decomp_, {
        hParams, 0,
        scratch_seg, off_hDib,
        0, 0,
        0,
        0
    }, rc);

    uint16_t hOutDib = vm_.read16(scratch_seg, off_hDib);

    vm_.global_free(hParams);
    vm_.global_free(hDesc);
    vm_.global_free(hFif);

    if (!ok || (rc & 0xFFFF) != 0 || !hOutDib) {
        if (hOutDib) vm_.global_free(hOutDib);
        last_error_ = "POEMCOLORDECOMPRESS failed (rc=" + std::to_string(rc & 0xFFFF) + "): " + vm_.last_error();
        return false;
    }

    // 7. Decode returned 24-bit Windows DIB into ImageBGRA
    const uint8_t* dib_ptr = vm_.global_ptr(hOutDib);
    uint32_t dib_sz = vm_.global_size(hOutDib);
    bool decoded = dib_ptr && dib_sz >= 40 && MediaDecoders::decode_dib(dib_ptr, dib_sz, out);

    vm_.global_free(hOutDib);
    if (!decoded) {
        last_error_ = "Failed to decode 24-bit DIB returned by POEMCOLORDECOMPRESS";
        return false;
    }
    return true;
}

} // namespace encarta
