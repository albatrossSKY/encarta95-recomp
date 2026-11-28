// SDL3 output for AudioPlayer: SDL audio streams for PCM, TinySoundFont for MIDI.
#include "audio/audio_player.h"
#include "audio/smf.h"

#include <SDL3/SDL.h>
#include <tsf.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>

namespace encarta {

namespace {

constexpr int kMidiRate = 44100;

bool ensure_audio() {
    static const bool ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
    return ok;
}

// Opens a paused logical playback device; SDL mixes concurrent streams.
SDL_AudioStream* open_stream(int sample_rate, int channels) {
    if (!ensure_audio()) return nullptr;
    SDL_AudioSpec spec{SDL_AUDIO_S16, channels, sample_rate};
    return SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
}

std::filesystem::path find_soundfont() {
    std::error_code ec;
    if (const char* env = std::getenv("ENCARTA95_SOUNDFONT")) {
        if (std::filesystem::is_regular_file(env, ec)) return env;
    }
    std::vector<std::filesystem::path> candidates;
    if (const char* base = SDL_GetBasePath()) {
        candidates.emplace_back(std::filesystem::path(base) / "soundfont.sf2");
    }
    for (const char* p : {"/usr/share/sounds/sf2/default-GM.sf2", "/usr/share/sounds/sf2/FluidR3_GM.sf2",
                          "/usr/share/soundfonts/default.sf2", "/usr/share/soundfonts/FluidR3_GM.sf2"}) {
        candidates.emplace_back(p);
    }
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec)) return c;
    }
    return {};
}

// Same timing as the WinMM sequencer in audio_player.cpp.
std::vector<double> event_times(const std::vector<MidiEvent>& events, uint16_t tpqn) {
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
    return times;
}

void send_message(tsf* synth, uint32_t msg) {
    int type = msg & 0xF0;
    int ch = msg & 0x0F;
    int d1 = (msg >> 8) & 0x7F;
    int d2 = (msg >> 16) & 0x7F;
    switch (type) {
        case 0x80: tsf_channel_note_off(synth, ch, d1); break;
        case 0x90:
            if (d2) tsf_channel_note_on(synth, ch, d1, d2 / 127.0f);
            else tsf_channel_note_off(synth, ch, d1);
            break;
        case 0xB0: tsf_channel_midi_control(synth, ch, d1, d2); break;
        case 0xC0: tsf_channel_set_presetnumber(synth, ch, d1, ch == 9); break;
        case 0xE0: tsf_channel_set_pitchwheel(synth, ch, d1 | (d2 << 7)); break;
        default: break;
    }
}

} // namespace

void AudioPlayer::play_sfx_wav(const uint8_t* data, size_t size) {
    if (!data || size < 44) return;
    DecodedAudio pcm;
    if (!MediaDecoders::decode_wav(data, size, pcm) || pcm.samples.empty()) return;
    // Play asynchronously on a short detached worker so UI never stalls
    std::thread([pcm = std::move(pcm)]() {
        SDL_AudioStream* stream = open_stream(static_cast<int>(pcm.sample_rate), pcm.channels);
        if (!stream) return;
        SDL_PutAudioStreamData(stream, pcm.samples.data(), static_cast<int>(pcm.samples.size() * sizeof(int16_t)));
        SDL_FlushAudioStream(stream);
        SDL_ResumeAudioStreamDevice(stream);
        while (SDL_GetAudioStreamQueued(stream) > 0) SDL_Delay(15);
        SDL_Delay(100); // let the device drain its last buffer
        SDL_DestroyAudioStream(stream);
    }).detach();
}

void AudioPlayer::pcm_thread_fn(DecodedAudio audio) {
    SDL_AudioStream* stream = open_stream(static_cast<int>(audio.sample_rate), audio.channels);
    if (!stream) {
        playing_.store(false);
        return;
    }

    const int total = static_cast<int>(audio.samples.size() * sizeof(int16_t));
    const double bytes_per_sec = static_cast<double>(audio.sample_rate) * audio.channels * sizeof(int16_t);
    SDL_PutAudioStreamData(stream, audio.samples.data(), total);
    SDL_FlushAudioStream(stream);
    SDL_ResumeAudioStreamDevice(stream);

    double base_sec = pos_sec_.load();
    bool was_paused = false;
    while (!stop_req_.load()) {
        bool p = paused_.load();
        if (p != was_paused) {
            if (p) SDL_PauseAudioStreamDevice(stream); else SDL_ResumeAudioStreamDevice(stream);
            was_paused = p;
        }
        int queued = SDL_GetAudioStreamQueued(stream);
        if (queued <= 0) break;
        pos_sec_.store(base_sec + (total - queued) / bytes_per_sec);
        SDL_Delay(25);
    }
    if (!stop_req_.load()) SDL_Delay(100);

    SDL_DestroyAudioStream(stream);
    playing_.store(false);
}

void AudioPlayer::midi_thread_fn(std::vector<uint8_t> smf) {
    uint16_t tpqn = 480;
    std::vector<MidiEvent> events;
    if (!parse_smf(smf, tpqn, events)) {
        playing_.store(false);
        return;
    }
    std::vector<double> times = event_times(events, tpqn);
    dur_sec_.store(times.back());

    std::filesystem::path sf_path = find_soundfont();
    tsf* synth = sf_path.empty() ? nullptr : tsf_load_filename(sf_path.string().c_str());
    if (!synth) {
        SDL_Log("MIDI disabled: no soundfont found (set ENCARTA95_SOUNDFONT to a .sf2 file)");
        playing_.store(false);
        return;
    }
    SDL_AudioStream* stream = open_stream(kMidiRate, 2);
    if (!stream) {
        tsf_close(synth);
        playing_.store(false);
        return;
    }
    tsf_set_output(synth, TSF_STEREO_INTERLEAVED, kMidiRate, -6.0f);
    tsf_channel_set_bank_preset(synth, 9, 128, 0); // General MIDI percussion
    SDL_ResumeAudioStreamDevice(stream);

    // Render in short chunks, keeping about 100 ms queued ahead of the device.
    constexpr int kChunk = 256;
    constexpr int kQueueBytes = kMidiRate / 10 * 2 * static_cast<int>(sizeof(int16_t));
    int16_t buf[kChunk * 2];
    uint64_t frames = 0;
    size_t idx = 0;
    bool was_paused = false;

    while (!stop_req_.load() && idx < events.size()) {
        bool p = paused_.load();
        if (p != was_paused) {
            if (p) SDL_PauseAudioStreamDevice(stream); else SDL_ResumeAudioStreamDevice(stream);
            was_paused = p;
        }
        while (!p && idx < events.size() && SDL_GetAudioStreamQueued(stream) < kQueueBytes) {
            double now = static_cast<double>(frames) / kMidiRate;
            while (idx < events.size() && times[idx] <= now) {
                if (!events[idx].is_tempo) send_message(synth, events[idx].msg);
                ++idx;
            }
            tsf_render_short(synth, buf, kChunk, 0);
            SDL_PutAudioStreamData(stream, buf, sizeof(buf));
            frames += kChunk;
            pos_sec_.store(now);
        }
        SDL_Delay(5);
    }

    SDL_DestroyAudioStream(stream);
    tsf_close(synth);
    playing_.store(false);
}

} // namespace encarta
