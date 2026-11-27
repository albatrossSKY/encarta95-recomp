#pragma once

#include "core/media_decoders.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace encarta {

// Pure C++20 MacroMind Director / Microsoft Multimedia Movie (.MMM, RIFF RMMP) player.
// Decodes all 84 Encarta 95 animations (vwcf, vwcr, clut, dib RLE4/RLE8/1bpp, vwsc score)
// plus optional synchronized paired ENCYC95/MM/<stem>.WAV voiceover audio.
class MmmAnimationPlayer {
public:
    bool open(const std::vector<uint8_t>& mmm_bytes, const std::vector<uint8_t>& paired_wav = {});
    void close();

    bool is_open() const { return open_; }
    size_t frame_count() const { return frames_.size(); }
    int width() const { return stage_w_; }
    int height() const { return stage_h_; }
    double fps() const { return default_fps_; }
    double duration_seconds() const { return default_fps_ > 0.0 ? static_cast<double>(frames_.size()) / default_fps_ : 0.0; }

    bool has_audio() const { return !audio_pcm_.samples.empty(); }
    const DecodedAudio& audio() const { return audio_pcm_; }
    const std::string& last_error() const { return last_error_; }

    // Renders the requested score frame index (0..frame_count-1) into a BGRA32 image.
    bool render_frame(size_t frame_idx, ImageBGRA& out, bool restore_2x = false) const;

    // Fast one-shot first-frame render for thumbnails.
    static bool render_first_frame(const std::vector<uint8_t>& mmm_bytes, ImageBGRA& out);

private:
    struct Rgb {
        uint8_t r = 0, g = 0, b = 0;
    };

    struct CastMember {
        uint16_t cast_id = 0;
        uint8_t type = 0;
        int16_t init_top = 0, init_left = 0, init_bottom = 0, init_right = 0;
        int16_t reg_x = 0, reg_y = 0;
        uint16_t bpp = 1;
        uint16_t clut_cast_id = 0;
    };

    struct DecodedDib {
        int width = 0;
        int height = 0;
        int bpp = 0;
        std::vector<uint8_t> indices;     // Top-down palette indices (0..255; for 1bpp: 0=fg, 1=bg)
        std::vector<uint8_t> matte_mask;  // 1 = opaque, 0 = exterior matte-transparent
    };

    struct SpriteChannel {
        uint8_t script_id = 0;
        uint8_t sprite_type = 0;
        uint8_t fore_color = 255;
        uint8_t back_color = 0;
        uint8_t flags = 0;
        uint8_t ink = 0;
        uint16_t cast_id = 0;
        int16_t pos_y = 0;
        int16_t pos_x = 0;
        uint16_t height = 0;
        uint16_t width = 0;
    };

    struct ScoreFrame {
        uint16_t active_clut_id = 0;
        uint8_t tempo = 0;
        std::array<SpriteChannel, 24> channels{};
    };

    bool decode_rmmp_dib(const uint8_t* data, size_t len, DecodedDib& out) const;
    void build_matte_mask(DecodedDib& dib) const;
    const std::vector<Rgb>& resolve_palette(uint16_t clut_cast_id, int bpp) const;

    int stage_w_ = 320;
    int stage_h_ = 240;
    uint16_t cast_base_id_ = 1024;
    uint16_t cast_start_ = 1;
    uint16_t stage_color_ = 0;
    double default_fps_ = 10.0;
    bool open_ = false;
    std::string last_error_;

    std::unordered_map<uint16_t, CastMember> cast_;
    std::unordered_map<uint16_t, DecodedDib> dibs_;      // Keyed by res_id (1024 + cast_id)
    std::unordered_map<uint16_t, std::vector<Rgb>> cluts_; // Keyed by res_id (1024 + clut_cast_id)
    std::vector<Rgb> default_pal16_;
    std::vector<Rgb> default_pal256_;
    std::vector<ScoreFrame> frames_;
    DecodedAudio audio_pcm_;
};

} // namespace encarta
