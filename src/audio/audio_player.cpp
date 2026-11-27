#include "audio/audio_player.h"

#include <windows.h>
#include <mmsystem.h>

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

struct MidiEvent {
    uint64_t tick = 0;
    uint32_t msg = 0;        // Short MIDI message if is_tempo == false
    uint32_t tempo_us = 0;   // Microseconds per quarter note if is_tempo == true
    bool is_tempo = false;
};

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

} // namespace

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

void AudioPlayer::play_sfx_wav(const uint8_t* data, size_t size) {
    if (!data || size < 44) return;
    // Play asynchronously on a short detached worker so UI never stalls
    DecodedAudio pcm;
    if (!MediaDecoders::decode_wav(data, size, pcm) || pcm.samples.empty()) return;
    std::thread([pcm = std::move(pcm)]() {
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = pcm.channels;
        wf.nSamplesPerSec = pcm.sample_rate;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = static_cast<WORD>(pcm.channels * 2);
        wf.nAvgBytesPerSec = pcm.sample_rate * wf.nBlockAlign;

        HWAVEOUT hwo = nullptr;
        if (waveOutOpen(&hwo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return;

        WAVEHDR hdr{};
        hdr.lpData = reinterpret_cast<LPSTR>(const_cast<int16_t*>(pcm.samples.data()));
        hdr.dwBufferLength = static_cast<DWORD>(pcm.samples.size() * sizeof(int16_t));
        waveOutPrepareHeader(hwo, &hdr, sizeof(hdr));
        waveOutWrite(hwo, &hdr, sizeof(hdr));
        while (!(hdr.dwFlags & WHDR_DONE)) {
            Sleep(15);
        }
        waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
        waveOutClose(hwo);
    }).detach();
}

void AudioPlayer::pcm_thread_fn(DecodedAudio audio) {
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = audio.channels;
    wf.nSamplesPerSec = audio.sample_rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = static_cast<WORD>(audio.channels * 2);
    wf.nAvgBytesPerSec = audio.sample_rate * wf.nBlockAlign;

    HWAVEOUT hwo = nullptr;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        playing_.store(false);
        return;
    }

    WAVEHDR hdr{};
    hdr.lpData = reinterpret_cast<LPSTR>(audio.samples.data());
    hdr.dwBufferLength = static_cast<DWORD>(audio.samples.size() * sizeof(int16_t));
    waveOutPrepareHeader(hwo, &hdr, sizeof(hdr));
    waveOutWrite(hwo, &hdr, sizeof(hdr));

    double base_sec = pos_sec_.load();
    bool was_paused = false;
    while (!stop_req_.load() && !(hdr.dwFlags & WHDR_DONE)) {
        bool p = paused_.load();
        if (p != was_paused) {
            if (p) waveOutPause(hwo); else waveOutRestart(hwo);
            was_paused = p;
        }
        MMTIME mt{};
        mt.wType = TIME_SAMPLES;
        if (waveOutGetPosition(hwo, &mt, sizeof(mt)) == MMSYSERR_NOERROR && mt.wType == TIME_SAMPLES) {
            pos_sec_.store(base_sec + static_cast<double>(mt.u.sample) / audio.sample_rate);
        }
        Sleep(25);
    }

    waveOutReset(hwo);
    waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
    waveOutClose(hwo);
    playing_.store(false);
}

void AudioPlayer::midi_thread_fn(std::vector<uint8_t> smf) {
    uint16_t tpqn = 480;
    std::vector<MidiEvent> events;
    if (!parse_smf(smf, tpqn, events)) {
        playing_.store(false);
        return;
    }

    // Precompute exact timestamp in seconds for every MIDI event
    std::vector<double> times(events.size(), 0.0);
    double cur_sec = 0.0;
    uint64_t prev_tick = 0;
    uint32_t tempo_us = 500000; // Default 120 BPM
    for (size_t i = 0; i < events.size(); ++i) {
        uint64_t dt = events[i].tick - prev_tick;
        cur_sec += (static_cast<double>(dt) * tempo_us) / (1'000'000.0 * tpqn);
        times[i] = cur_sec;
        prev_tick = events[i].tick;
        if (events[i].is_tempo && events[i].tempo_us > 0) tempo_us = events[i].tempo_us;
    }
    dur_sec_.store(cur_sec);

    HMIDIOUT hmo = nullptr;
    if (midiOutOpen(&hmo, MIDI_MAPPER, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        playing_.store(false);
        return;
    }

    auto silence_all = [&]() {
        for (int ch = 0; ch < 16; ++ch) {
            midiOutShortMsg(hmo, static_cast<DWORD>(0xB0 | ch | (123 << 8))); // All Notes Off
            midiOutShortMsg(hmo, static_cast<DWORD>(0xB0 | ch | (120 << 8))); // All Sound Off
        }
    };

    double elapsed = 0.0;
    auto last_clock = std::chrono::steady_clock::now();
    size_t idx = 0;
    bool was_paused = false;

    while (!stop_req_.load() && idx < events.size()) {
        if (paused_.load()) {
            if (!was_paused) { silence_all(); was_paused = true; }
            Sleep(25);
            last_clock = std::chrono::steady_clock::now();
            continue;
        }
        was_paused = false;

        auto now = std::chrono::steady_clock::now();
        elapsed += std::chrono::duration<double>(now - last_clock).count();
        last_clock = now;
        pos_sec_.store(elapsed);

        while (idx < events.size() && times[idx] <= elapsed) {
            if (!events[idx].is_tempo) {
                midiOutShortMsg(hmo, events[idx].msg);
            }
            ++idx;
        }
        Sleep(5);
    }

    silence_all();
    midiOutReset(hmo);
    midiOutClose(hmo);
    playing_.store(false);
}

} // namespace encarta
