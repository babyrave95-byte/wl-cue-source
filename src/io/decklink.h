#pragma once
// Utmatning till Blackmagic DeckLink och UltraStudio: bild, key/fill och ljud på SDI eller HDMI.
// Kräver Blackmagics Desktop Video på datorn. Finns det inte blir listan med kort bara tom.
#include "audio/tap.h"
#include "io/video_sink.h"
#include <memory>
#include <string>
#include <vector>

namespace io {

struct DeckLinkMode {
    std::string id;                      // kortets eget namn på formatet, fyra tecken ("Hp50")
    std::string name;                    // "1080p50"
    int width = 0, height = 0;
    double fps = 0;
    bool interlaced = false;
    bool keying = false;                 // kortet klarar key i det här formatet
};
struct DeckLinkDevice {
    std::string name;
    bool external_key = false, internal_key = false;
    std::vector<DeckLinkMode> modes;
};

// Korten vid senaste genomsökningen. 'rescan' söker igen (tar en stund, gör det inte varje bildruta).
const std::vector<DeckLinkDevice>& decklink_devices(bool rescan = false);

enum class KeyMode { Off, External, Internal };

struct DeckLinkSinkConfig {
    std::string device, mode;
    KeyMode key = KeyMode::Off;
    std::shared_ptr<audio::AudioTap> audio;  // nullptr = utan ljud
};
std::unique_ptr<VideoSink> make_decklink_sink(const DeckLinkSinkConfig& c);

}
