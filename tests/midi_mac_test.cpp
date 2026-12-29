// MIDI på Mac hela vägen: en låtsad enhet i CoreMIDI skickar, programmets egen mottagning tar emot. Enheten kommer och går medan den lyssnar.
#include "control/midi.h"
#include <CoreMIDI/CoreMIDI.h>
#include <chrono>
#include <iostream>
#include <thread>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

// Som huvudloopen: want() varje bildruta. Körslingan behövs för att CoreMIDI ska berätta om nya enheter.
template <class F> static bool until(control::MidiIn& in, F done) {
    for (int i = 0; i < 800; ++i) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
        in.want(true);
        if (done()) return true;
    }
    return false;
}

int main() {
    MIDIClientRef client = 0;
    if (MIDIClientCreate(CFSTR("WL Cue test"), nullptr, nullptr, &client) != noErr) { std::cout << "no CoreMIDI here\n"; return 0; }
    control::MidiIn in;
    in.want(true);
    MIDIEndpointRef pad = 0;
    CHECK(MIDISourceCreate(client, CFSTR("WL Cue testplatta å"), &pad) == noErr);
    CHECK(until(in, [&] { return in.status().find("testplatta å") != std::string::npos; }));
    in.take();
    const Byte bytes[] = {0x92, 64, 90, 0x82, 64, 0, 0xB0, 7, 127};
    MIDIPacketList list;
    MIDIPacketListAdd(&list, sizeof list, MIDIPacketListInit(&list), 0, sizeof bytes, bytes);
    CHECK(MIDIReceived(pad, &list) == noErr);
    std::vector<control::MidiEvent> got;
    until(in, [&] { for (const auto& e : in.take()) got.push_back(e); return got.size() >= 3; });
    CHECK(got.size() == 3);
    if (got.size() == 3) {
        CHECK(got[0].message.channel == 3 && got[0].message.number == 64 && got[0].message.value == 90 && !got[0].release);
        CHECK(got[1].release);
        CHECK(got[2].message.type == show::MidiType::Control && got[2].message.value == 127);
    }
    MIDIEndpointDispose(pad);
    CHECK(until(in, [&] { return in.status().find("testplatta") == std::string::npos; }));
    in.want(false);
    CHECK(in.status().empty());
    MIDIClientDispose(client);
    if (failures) return 1;
    std::cout << "midi ok\n";
}
