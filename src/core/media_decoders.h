#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace encarta {

// 32-bit BGRA image buffer (native Direct2D DXGI_FORMAT_B8G8R8A8_UNORM layout).
struct ImageBGRA {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; // width * height * 4 bytes (B, G, R, A)

    bool valid() const {
        return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4;
    }
};

struct ShgHotspot {
    uint8_t type = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    uint32_t hash = 0;
    std::string label;
    std::string target;
};

struct DecodedAudio {
    uint32_t sample_rate = 22050;
    uint16_t channels = 1;
    std::vector<int16_t> samples; // Interleaved 16-bit signed PCM

    double duration_seconds() const {
        if (sample_rate == 0 || channels == 0) return 0.0;
        return static_cast<double>(samples.size()) / (sample_rate * channels);
    }
};

class MediaDecoders {
public:
    // Decodes Windows BMP, RLE8/RLE4 DIB, KWAJ-compressed .DI$/DS$, or headerless NE RT_BITMAP.
    static bool decode_dib(const uint8_t* data, size_t size, ImageBGRA& out);
    static bool decode_dib(const std::vector<uint8_t>& buf, ImageBGRA& out) {
        return decode_dib(buf.data(), buf.size(), out);
    }

    // Decodes WinHelp / MV2 Segmented Hypergraphics (.SHG) bitmap + clickable hotspot regions.
    static bool decode_shg(const uint8_t* data, size_t size, ImageBGRA& out_img, std::vector<ShgHotspot>& out_hotspots);

    // Decodes RIFF WAVE (PCM 8/16-bit, Microsoft ADPCM 0x0002, IMA ADPCM 0x0011,
    // GSM 6.10 0x0031).
    static bool decode_wav(const uint8_t* data, size_t size, DecodedAudio& out);
    static bool decode_wav(const std::vector<uint8_t>& buf, DecodedAudio& out) {
        return decode_wav(buf.data(), buf.size(), out);
    }

    // Modernized Visual Restoration: Lanczos-3 upscaling + subtle edge-preserving unsharp mask.
    static ImageBGRA upscale_restore(const ImageBGRA& src, int dst_w, int dst_h, float sharpen = 0.35f);
    // Subtle unsharp restoration pass at native resolution (e.g., after 2x fractal super-res).
    static void apply_unsharp_restore(ImageBGRA& img, float amount = 0.25f);
};

} // namespace encarta
