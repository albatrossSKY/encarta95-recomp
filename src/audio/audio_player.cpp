#include "audio/audio_player.h"
#include "audio/smf.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace encarta {

namespace {

uint32_t rd_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint16_t rd_be16(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}
uint32_t rd_vlq(const uint8_t*& p, const uint8_t* end) {
    uint32_t v = 0;
    for (int i = 0; i < 4 && p < end; ++i) {
        uint8_t b = *p++;
        v = (v << 7) | (b & 0x7F);
        if ((b & 0x80) == 0) break;
    }
    return v;
}

} // namespace

bool parse_smf(const std::vector<uint8_t>& data, uint16_t& tpqn, std::vector<MidiEvent>& events) {
    events.clear();
    if (data.size() < 14 || std::memcmp(data.data(), "MThd", 4) != 0) return false;
    uint32_t hdr_len = rd_be32(data.data() + 4);
    if (hdr_len < 6 || 8 + hdr_len > data.size()) return false;
    uint16_t n_tracks = rd_be16(data.data() + 10);
    uint16_t division = rd_be16(data.data() + 12);
    if (division & 0x8000) return false; // SMPTE timecode not used in Encarta
    tpqn = division ? division : 480;

    size_t pos = 8 + hdr_len;
    for (uint16_t t = 0; t < n_tracks && pos + 8 <= data.size(); ++t) {
        if (std::memcmp(data.data() + pos, "MTrk", 4) != 0) break;
        uint32_t trk_len = rd_be32(data.data() + pos + 4);
        pos += 8;
        if (pos + trk_len > data.size()) trk_len = static_cast<uint32_t>(data.size() - pos);

        const uint8_t* p = data.data() + pos;
        const uint8_t* end = p + trk_len;
        pos += trk_len;

        uint64_t tick = 0;
        uint8_t running = 0;
        while (p < end) {
            tick += rd_vlq(p, end);
            if (p >= end) break;
            uint8_t status = *p;
            if (status & 0x80) {
                ++p;
                if (status < 0xF0) running = status;
            } else {
                status = running;
            }

            if (status == 0xFF) {
                if (p >= end) break;
                uint8_t meta_type = *p++;
                uint32_t mlen = rd_vlq(p, end);
                if (p + mlen > end) break;
                if (meta_type == 0x51 && mlen == 3) {
                    uint32_t us = (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | p[2];
                    events.push_back({tick, 0, us, true});
                }
                p += mlen;
            } else if (status == 0xF0 || status == 0xF7) {
                uint32_t slen = rd_vlq(p, end);
                if (p + slen > end) break;
                p += slen;
            } else if (status >= 0x80 && status < 0xF0) {
                uint8_t type = status & 0xF0;
                uint8_t d1 = (p < end) ? *p++ : 0;
                uint8_t d2 = 0;
                if (type != 0xC0 && type != 0xD0) {
                    d2 = (p < end) ? *p++ : 0;
                }
                uint32_t msg = static_cast<uint32_t>(status) |
                               (static_cast<uint32_t>(d1) << 8) |
                               (static_cast<uint32_t>(d2) << 16);
                events.push_back({tick, msg, 0, false});
            } else {
                break;
            }
        }
    }

    std::stable_sort(events.begin(), events.end(),
        [](const MidiEvent& a, const MidiEvent& b) { return a.tick < b.tick; });
    return !events.empty();
}

std::string AudioPlayer::current_title() const {
    std::lock_guard<std::mutex> lock(title_mutex_);
    return current_title_;
}

void AudioPlayer::stop() {
    std::lock_guard<std::mutex> lock(control_mutex_);
    stop_req_.store(true);
    paused_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
    playing_.store(false);
    pos_sec_.store(0.0);
    dur_sec_.store(0.0);
    is_midi_.store(false);
}

void AudioPlayer::toggle_pause() {
    if (!playing_.load()) return;
    paused_.store(!paused_.load());
}

bool AudioPlayer::play_wav(const uint8_t* data, size_t size, const std::string& title) {
    DecodedAudio pcm;
    if (!MediaDecoders::decode_wav(data, size, pcm)) return false;
    return play_pcm(pcm, title);
}

bool AudioPlayer::play_pcm(const DecodedAudio& audio, const std::string& title, double start_sec) {
    if (audio.samples.empty() || audio.sample_rate == 0) return false;
    stop();

    DecodedAudio sliced = audio;
    double clamped_start = std::max(0.0, start_sec);
    if (clamped_start > 0.001) {
        size_t skip = static_cast<size_t>(clamped_start * audio.sample_rate) * std::max<uint16_t>(1, audio.channels);
        if (skip >= sliced.samples.size()) return false;
        sliced.samples.erase(sliced.samples.begin(), sliced.samples.begin() + skip);
    }

    std::lock_guard<std::mutex> lock(control_mutex_);
    {
        std::lock_guard<std::mutex> tl(title_mutex_);
        current_title_ = title;
    }
    stop_req_.store(false);
    paused_.store(false);
    is_midi_.store(false);
    pos_sec_.store(clamped_start);
    dur_sec_.store(audio.duration_seconds());
    playing_.store(true);

    worker_ = std::thread(&AudioPlayer::pcm_thread_fn, this, std::move(sliced));
    return true;
}

bool AudioPlayer::play_midi(const uint8_t* data, size_t size, const std::string& title) {
    if (!data || size < 14) return false;
    stop();

    std::lock_guard<std::mutex> lock(control_mutex_);
    {
        std::lock_guard<std::mutex> tl(title_mutex_);
        current_title_ = title;
    }
    stop_req_.store(false);
    paused_.store(false);
    is_midi_.store(true);
    pos_sec_.store(0.0);
    dur_sec_.store(0.0);
    playing_.store(true);

    std::vector<uint8_t> copy(data, data + size);
    worker_ = std::thread(&AudioPlayer::midi_thread_fn, this, std::move(copy));
    return true;
}
} // namespace encarta
