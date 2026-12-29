#pragma once
// MIDI in: tangentbord, pads och knapplådor som startar cuer. Windows (winmm) och Mac (CoreMIDI).
// Enheterna öppnas bara när en cue behöver dem, eftersom Windows ofta låter bara ett program åt gången ha en MIDI-enhet.
#include "show/cue.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace control {

struct MidiEvent {
    show::MidiMessage message;
    bool release = false;                // noten släpptes
};
// Ett kort MIDI-meddelande (status, data1, data2). false = inget som startar cuer (klocka, aftertouch, pitch bend ...).
bool decode_midi(uint32_t data, MidiEvent& out);
// En följd av MIDI-byte med flera meddelanden efter varandra, som CoreMIDI lämnar dem. Hoppar över sysex och klocka.
void decode_midi_bytes(const uint8_t* data, size_t size, std::vector<MidiEvent>& out);

class MidiIn {
public:
    MidiIn();
    ~MidiIn();
    void want(bool on);                  // varje bildruta: öppnar, stänger och letar efter nya enheter
    std::vector<MidiEvent> take();
    std::string status() const;          // enheternas namn, eller varför det inte går

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}
