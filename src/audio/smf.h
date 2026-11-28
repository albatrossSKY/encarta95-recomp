#pragma once

#include <cstdint>
#include <vector>

namespace encarta {

struct MidiEvent {
    uint64_t tick = 0;
    uint32_t msg = 0;        // Short MIDI message if is_tempo == false
    uint32_t tempo_us = 0;   // Microseconds per quarter note if is_tempo == true
    bool is_tempo = false;
};

// Standard MIDI File parser shared by the WinMM and SDL players (defined in audio_player.cpp).
bool parse_smf(const std::vector<uint8_t>& data, uint16_t& tpqn, std::vector<MidiEvent>& events);

} // namespace encarta
