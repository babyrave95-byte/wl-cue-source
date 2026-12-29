#include "control/midi.h"
#include <chrono>
#include <utility>
#include <mutex>

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#elif defined(__APPLE__)
#include <CoreMIDI/CoreMIDI.h>
#endif

namespace control {

bool decode_midi(uint32_t data, MidiEvent& out) {
    const int status = int(data & 0xFF), a = int(data >> 8 & 0x7F), b = int(data >> 16 & 0x7F);
    out = {};
    out.message.channel = (status & 0x0F) + 1;
    out.message.number = a;
    out.message.value = b;
    switch (status & 0xF0) {
        case 0x80: out.release = true; return true;
        case 0x90: out.release = b == 0; return true;    // anslag 0 betyder att noten släpptes
        case 0xB0: out.message.type = show::MidiType::Control; return true;
        case 0xC0: out.message.type = show::MidiType::Program; out.message.value = 0; return true;
        default: return false;
    }
}

void decode_midi_bytes(const uint8_t* data, size_t size, std::vector<MidiEvent>& out) {
    uint32_t message = 0;
    int have = 0, need = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t b = data[i];
        if (b >= 0xF8) continue;                             // klocka och liknande får ligga mitt i ett annat meddelande
        if (b & 0x80) {
            message = b;
            have = 0;
            need = b >= 0xF0 ? 0 : (b & 0xE0) == 0xC0 ? 1 : 2;   // 0xF0 och uppåt: hoppa över allt till nästa statusbyte
            continue;
        }
        if (!need) continue;
        message = (message & ~(uint32_t(0xFF) << (8 * (have + 1)))) | uint32_t(b) << (8 * (have + 1));
        if (++have < need) continue;
        MidiEvent e;
        if (decode_midi(message, e)) out.push_back(e);
        message &= 0xFF;                                     // samma status kan gälla flera meddelanden
        have = 0;
    }
}

#if defined(_WIN32)

struct MidiIn::Impl {
    std::mutex m;                        // kön: fylls av Windows MIDI-tråd
    std::vector<MidiEvent> events;
    std::vector<HMIDIIN> open;
    std::string names, failed;
    UINT devices = 0;
    bool on = false;
    std::chrono::steady_clock::time_point next{};

    static void CALLBACK received(HMIDIIN, UINT msg, DWORD_PTR self, DWORD_PTR data, DWORD_PTR) {
        MidiEvent e;
        if (msg != MIM_DATA || !decode_midi(uint32_t(data), e)) return;
        auto* d = reinterpret_cast<Impl*>(self);
        std::lock_guard<std::mutex> lock(d->m);
        if (d->events.size() < 1000) d->events.push_back(e);
    }

    void close() {
        for (HMIDIIN h : open) { midiInStop(h); midiInReset(h); midiInClose(h); }
        open.clear();
        names.clear();
        failed.clear();
    }

    void start() {
        close();
        devices = midiInGetNumDevs();
        for (UINT i = 0; i < devices; ++i) {
            MIDIINCAPSW caps{};
            std::string name = "MIDI " + std::to_string(i + 1);
            if (midiInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR) {
                char utf8[128] = {};
                if (WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, utf8, sizeof utf8, nullptr, nullptr) > 0) name = utf8;
            }
            HMIDIIN h = nullptr;
            const bool ok = midiInOpen(&h, i, DWORD_PTR(&Impl::received), DWORD_PTR(this), CALLBACK_FUNCTION) == MMSYSERR_NOERROR;
            std::string& list = ok ? names : failed;
            list += (list.empty() ? "" : ", ") + name;
            if (ok) { open.push_back(h); midiInStart(h); }
        }
    }
};

MidiIn::MidiIn() : d_(new Impl) {}
MidiIn::~MidiIn() { d_->close(); }

void MidiIn::want(bool on) {
    if (!on) {
        if (d_->on) { d_->close(); d_->on = false; }
        return;
    }
    const auto t = std::chrono::steady_clock::now();
    if (d_->on && t < d_->next) return;
    d_->next = t + std::chrono::seconds(2);
    if (!d_->on || midiInGetNumDevs() != d_->devices) { d_->on = true; d_->start(); }
}

std::string MidiIn::status() const {
    if (!d_->on) return "";
    if (d_->names.empty() && d_->failed.empty()) return "No MIDI device is connected";
    std::string s = d_->names.empty() ? "" : "Listening to " + d_->names;
    if (!d_->failed.empty()) s += (s.empty() ? "" : ". ") + d_->failed + " is used by another program";
    return s;
}

#elif defined(__APPLE__)

struct MidiIn::Impl {
    std::mutex m;                        // kön: fylls av CoreMIDI:s tråd
    std::vector<MidiEvent> events;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    std::vector<MIDIEndpointRef> open;
    std::string names;
    bool on = false;
    std::chrono::steady_clock::time_point next{};

    static void received(const MIDIPacketList* list, void* self, void*) {
        std::vector<MidiEvent> found;
        const MIDIPacket* p = &list->packet[0];
        for (UInt32 i = 0; i < list->numPackets; ++i, p = MIDIPacketNext(p)) decode_midi_bytes(p->data, p->length, found);
        auto* d = static_cast<Impl*>(self);
        std::lock_guard<std::mutex> lock(d->m);
        for (const auto& e : found) if (d->events.size() < 1000) d->events.push_back(e);
    }

    static std::vector<MIDIEndpointRef> sources() {
        std::vector<MIDIEndpointRef> out;
        for (ItemCount i = 0, n = MIDIGetNumberOfSources(); i < n; ++i)
            if (const MIDIEndpointRef s = MIDIGetSource(i)) out.push_back(s);
        return out;
    }

    void close() {
        if (port) MIDIPortDispose(port);     // därefter anropas received inte mer
        port = 0;
        open.clear();
        names.clear();
    }

    void start(std::vector<MIDIEndpointRef> list) {
        close();
        if (!client && MIDIClientCreate(CFSTR("WL Cue"), nullptr, nullptr, &client) != noErr) { client = 0; return; }
        if (MIDIInputPortCreate(client, CFSTR("Input"), received, this, &port) != noErr) { port = 0; return; }
        open = std::move(list);
        for (size_t i = 0; i < open.size(); ++i) {
            if (MIDIPortConnectSource(port, open[i], nullptr) != noErr) continue;
            std::string name = "MIDI " + std::to_string(i + 1);
            CFStringRef s = nullptr;
            char utf8[256];
            if (MIDIObjectGetStringProperty(open[i], kMIDIPropertyDisplayName, &s) == noErr && s) {
                if (CFStringGetCString(s, utf8, sizeof utf8, kCFStringEncodingUTF8)) name = utf8;
                CFRelease(s);
            }
            names += (names.empty() ? "" : ", ") + name;
        }
    }
};

MidiIn::MidiIn() : d_(new Impl) {}
MidiIn::~MidiIn() {
    d_->close();
    if (d_->client) MIDIClientDispose(d_->client);
}

void MidiIn::want(bool on) {
    if (!on) {
        if (d_->on) { d_->close(); d_->on = false; }
        return;
    }
    const auto t = std::chrono::steady_clock::now();
    if (d_->on && t < d_->next) return;
    d_->next = t + std::chrono::seconds(2);
    auto now = Impl::sources();
    if (!d_->on || now != d_->open) { d_->on = true; d_->start(std::move(now)); }
}

std::string MidiIn::status() const {
    if (!d_->on) return "";
    return d_->names.empty() ? "No MIDI device is connected" : "Listening to " + d_->names;
}

#else

struct MidiIn::Impl { std::mutex m; std::vector<MidiEvent> events; };
MidiIn::MidiIn() : d_(new Impl) {}
MidiIn::~MidiIn() = default;
void MidiIn::want(bool) {}
std::string MidiIn::status() const { return "MIDI works on Windows and Mac"; }

#endif

std::vector<MidiEvent> MidiIn::take() {
    std::lock_guard<std::mutex> lock(d_->m);
    return std::exchange(d_->events, {});
}

}
