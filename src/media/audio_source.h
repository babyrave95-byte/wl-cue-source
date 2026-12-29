#pragma once
// Ljudspår för en cue: avkodar i en egen tråd till 48 kHz stereo float i en ringbuffert som mixern läser.
// Klarar allt FFmpeg kan läsa, plus ljudet i WLC2-filer.
#include "media/audio_reader.h"
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace media {

class AudioSource : public AudioReader {
public:
    static constexpr int RATE = 48000;
    AudioSource();
    ~AudioSource() override;
    AudioSource(const AudioSource&) = delete;
    AudioSource& operator=(const AudioSource&) = delete;

    // track: 0 = alla spår mixade, 1.. = ett visst spår.
    bool open(const std::string& path, int track, std::string& error);
    int tracks() const;
    void set_range(double in, double out, int loops);
    double lap_length() const;            // ett varvs längd i sekunder efter set_range, 0 = okänd
    void prepare(double from = 0);                       // börjar avkoda så att bufferten är full vid GO
    bool ready() const;
    // Läser upp till 'frames' stereosampel. Returnerar antalet som fanns. Anropas bara av mixern.
    int read(float* out, int frames) override;
    bool finished() const override;                // allt är avkodat och uppläst
    uint64_t underruns() const override;
    uint64_t bytes_read() const;
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}
