#pragma once

#include "core/iso_fs.h"
#include "core/media_decoders.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace encarta {

// Authentic 1994 Intel Indeo 3.2 VQ delta tables loaded directly from AAMSSTP/SYSTEM/IR32.DL_ on disk01.iso.
struct Indeo3VqTable {
    std::vector<uint16_t> deltas_4x4;   // Packed 16-bit softSIMD deltas: (b * 256) + a
    std::vector<uint32_t> deltas_8x8;   // Packed 32-bit softSIMD deltas: (b<<24)+(b<<16)+(a<<8)+a
    uint8_t num_dyads = 0;
    uint8_t quad_exp = 1;
    bool swap_quads = false;
};

class Indeo3Tables {
public:
    bool init(const IsoFilesystem& fs);
    bool is_ready() const { return ready_; }

    const Indeo3VqTable& table(int idx) const { return vq_tables_[idx]; }
    uint8_t requant(int q, uint8_t v) const { return requant_tab_[q & 7][v & 127]; }

private:
    bool ready_ = false;
    std::array<Indeo3VqTable, 24> vq_tables_{};
    std::array<std::array<uint8_t, 128>, 8> requant_tab_{};
};

// Pure C++20 RIFF AVI demuxer + Intel Indeo Video 3.2 (IV32/IV31) decoder.
// Decodes all 29 Encarta 95 AVI movies (00iv video + 01wb 22kHz PCM audio) natively on Windows 11.
class AviIndeo3Player {
public:
    bool open(std::vector<uint8_t> avi_bytes, const Indeo3Tables& tables);
    void close();

    bool is_open() const { return open_; }
    size_t frame_count() const { return video_frames_.size(); }
    int width() const { return width_; }
    int height() const { return height_; }
    double fps() const { return fps_; }
    double duration_seconds() const { return fps_ > 0.0 ? static_cast<double>(video_frames_.size()) / fps_ : 0.0; }

    bool has_audio() const { return !audio_pcm_.samples.empty(); }
    const DecodedAudio& audio() const { return audio_pcm_; }
    const std::string& last_error() const { return last_error_; }

    // Decodes the requested frame index (0..frame_count-1), automatically seeking from the nearest keyframe if needed.
    bool decode_frame(size_t frame_idx, ImageBGRA& out, bool restore_2x = false);

    // Fast one-shot keyframe thumbnail decode (frame 0) for Gallery & Article cards.
    static bool decode_first_frame(const std::vector<uint8_t>& avi_bytes, const Indeo3Tables& tables, ImageBGRA& out);

private:
    struct FrameSlice {
        uint32_t offset = 0;
        uint32_t size = 0;
        bool is_keyframe = false;
    };

    struct Plane {
        int width = 0;
        int height = 0;
        int pitch = 0;
        std::vector<uint8_t> buf[2]; // Includes 1 top intra-prediction row (filled with 0x40)
        uint8_t* pixels(int sel) { return buf[sel].data() + pitch; }
        const uint8_t* pixels(int sel) const { return buf[sel].data() + pitch; }
    };

    struct Cell {
        int16_t xpos = 0;   // In 4x4 block units
        int16_t ypos = 0;
        int16_t width = 0;
        int16_t height = 0;
        uint8_t tree = 0;   // 0 = MC tree, 1 = VQ tree
        const int8_t* mv_ptr = nullptr;
    };

    struct BitReader {
        const uint8_t* data = nullptr;
        size_t size_bytes = 0;
        size_t bit_pos = 0;

        size_t bits_left() const { return (bit_pos < size_bytes * 8) ? (size_bytes * 8 - bit_pos) : 0; }
        uint32_t read_bits(int n) {
            uint32_t v = 0;
            for (int i = 0; i < n; ++i) {
                size_t byte_i = bit_pos >> 3;
                int bit_i = 7 - static_cast<int>(bit_pos & 7);
                uint32_t b = (byte_i < size_bytes) ? ((data[byte_i] >> bit_i) & 1u) : 0u;
                v = (v << 1) | b;
                ++bit_pos;
            }
            return v;
        }
        void skip_bits(size_t n) { bit_pos += n; }
    };

    bool allocate_planes(int w, int h);
    bool decode_iv32_packet(const uint8_t* data, size_t size);
    bool decode_plane(Plane& plane, const uint8_t* data, size_t size, int strip_width);
    bool parse_bintree(Plane& plane, int split_code, Cell* ref_cell, int depth, int strip_width);
    bool copy_cell(Plane& plane, const Cell& cell);
    int decode_cell(Plane& plane, const Cell& cell, const uint8_t* ptr, const uint8_t* end);
    int decode_cell_data(const Cell& cell, uint8_t* block, const uint8_t* ref_block, int pitch,
                         int h_zoom, int v_zoom, int mode, const Indeo3VqTable* delta[2],
                         const uint8_t*& ptr, const uint8_t* end);
    void yvu9_to_bgra(ImageBGRA& out) const;

    const Indeo3Tables* tables_ = nullptr;
    std::vector<uint8_t> avi_data_;
    std::vector<FrameSlice> video_frames_;
    DecodedAudio audio_pcm_;

    int width_ = 0;
    int height_ = 0;
    double fps_ = 10.0;
    bool open_ = false;
    std::string last_error_;

    // Decoder state across frames
    Plane planes_[3];
    int buf_sel_ = 0;
    uint16_t frame_flags_ = 0;
    uint8_t cb_offset_ = 0;
    const uint8_t* alt_quant_ = nullptr;
    size_t decoded_frame_idx_ = SIZE_MAX;

    // Plane parse transient state
    BitReader br_;
    bool need_resync_ = false;
    size_t skip_bits_ = 0;
    const uint8_t* next_cell_data_ = nullptr;
    const uint8_t* plane_end_ = nullptr;
    const int8_t* mc_vectors_ = nullptr;
    uint32_t num_vectors_ = 0;
};

} // namespace encarta
