#pragma once

#include "core/media_decoders.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace encarta {

// Native Windows 11 audio engine: plays decoded 16-bit PCM WAVs via WinMM waveOut
// and plays Standard MIDI (.MID) tracks directly from memory via a clean SMF sequencer + midiOut.
class AudioPlayer {
public:
    AudioPlayer() = default;
    ~AudioPlayer() { stop(); }

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    // Plays a decoded PCM clip asynchronously from start_sec (stops any currently playing clip/MIDI).
    bool play_pcm(const DecodedAudio& audio, const std::string& title = "", double start_sec = 0.0);

    // Plays raw WAV bytes (auto-decodes PCM / MS-ADPCM / IMA-ADPCM).
    bool play_wav(const uint8_t* data, size_t size, const std::string& title = "");

    // Plays a short UI sound effect concurrently without interrupting main playback.
    void play_sfx_wav(const uint8_t* data, size_t size);

    // Plays a Standard MIDI File (.MID) directly from RAM via WinMM midiOut.
    bool play_midi(const uint8_t* data, size_t size, const std::string& title = "");

    void stop();
    void toggle_pause();

    bool is_playing() const { return playing_.load(); }
    bool is_paused() const { return paused_.load(); }
    bool is_midi() const { return is_midi_.load(); }
    double position_seconds() const { return pos_sec_.load(); }
    double duration_seconds() const { return dur_sec_.load(); }
    std::string current_title() const;

private:
    void pcm_thread_fn(DecodedAudio audio);
    void midi_thread_fn(std::vector<uint8_t> smf);

    mutable std::mutex title_mutex_;
    std::string current_title_;

    std::atomic<bool> playing_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> stop_req_{false};
    std::atomic<bool> is_midi_{false};
    std::atomic<double> pos_sec_{0.0};
    std::atomic<double> dur_sec_{0.0};

    std::thread worker_;
    std::mutex control_mutex_;
};

} // namespace encarta
