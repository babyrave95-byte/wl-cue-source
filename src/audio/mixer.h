#pragma once
// Huvudmixern: ett ljudkort, en klocka. Alla cuer startar på exakta sampel, och bilden följer samma klocka.
#include "audio/tap.h"
#include "media/audio_reader.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace audio {

struct Voice {
    std::shared_ptr<media::AudioReader> source;
    int64_t start_sample = 0;            // mixerns sampel där ljudet börjar
    std::atomic<float> gain{1.0f};       // linjär, sätts av motorn (fades) och glider mjukt i mixern
    std::atomic<float> pan{0.0f};        // -1 vänster .. 1 höger
    std::atomic<bool> paused{false};
    std::atomic<bool> stopped{false};
    std::atomic<float> peak_l{0}, peak_r{0};
    float applied_gain = -1.0f;          // bara mixertråden
    bool done = false;                   // bara mixertråden
};
using VoicePtr = std::shared_ptr<Voice>;

struct DeviceInfo { std::string name; };

class Mixer {
public:
    Mixer();
    ~Mixer();
    // device tom = systemets standardenhet. false = inget ljudkort, klockan går då på systemtiden.
    bool open(const std::string& device, std::string& error);
    void close();
    static std::vector<DeviceInfo> devices();
    std::string device_name() const;
    bool has_device() const;

    // Klockan i sekunder: det som hörs just nu. Samma klocka styr bilden.
    double now() const;
    // Sampel där en cue som startar nu ska börja (nästa block som mixas).
    int64_t start_point() const;
    double sample_to_sec(int64_t s) const { return double(s) / RATE; }

    void add(const VoicePtr& v);
    void remove_finished();
    void stop_all();
    // Kopior av den färdiga mixen till utgångar med egen klocka (NDI, DeckLink).
    void add_tap(const std::shared_ptr<AudioTap>& t);
    void remove_tap(const std::shared_ptr<AudioTap>& t);

    float master_gain = 1.0f;
    std::atomic<float> master_peak_l{0}, master_peak_r{0};
    uint64_t underruns() const;
    uint64_t callbacks() const;
    double latency_ms() const;
    double callback_load() const;        // andel av tiden som mixningen tar
    int voices() const;

    static constexpr int RATE = 48000;
    // Utan ljudkort: mixa för hand (tester).
    void render(float* out, int frames);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}
