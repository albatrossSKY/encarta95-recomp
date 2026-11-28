// WinMM output for AudioPlayer (moved unchanged from audio_player.cpp).
// audio_sdl.cpp has the Linux/macOS versions of these functions.
#include "audio/audio_player.h"
#include "audio/smf.h"

#include <windows.h>
#include <mmsystem.h>

#include <chrono>

namespace encarta {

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
