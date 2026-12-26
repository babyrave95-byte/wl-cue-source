#pragma once
// NDI: skicka en utgång och ta emot en källa över nätverket.
// NDI-biblioteket länkas inte in. Det laddas från NDI Runtime (eller NDI Tools) på datorn när det behövs.
#include "audio/mixer.h"
#include "io/video_sink.h"
#include "media/audio_reader.h"
#include "media/frame.h"
#include <memory>
#include <string>
#include <vector>

namespace io {

// false + error om NDI inte finns på datorn.
bool ndi_available(std::string& error);
std::string ndi_version();
// Källor på nätverket just nu. Första anropet startar sökningen, så listan fylls efter någon sekund.
std::vector<std::string> ndi_sources();

struct NdiSinkConfig {
    std::string name;
    int rate_n = 50, rate_d = 1;
    std::shared_ptr<audio::AudioTap> audio;  // nullptr = utan ljud
};
std::unique_ptr<VideoSink> make_ndi_sink(const NdiSinkConfig& c);

// En inkommande NDI-källa. Bilden hämtas när den ska visas och ljudet i mixerns takt;
// NDI:s frame-sync jämnar ut skillnaden mellan sändarens klocka och vår.
class NdiSource : public media::AudioReader {
public:
    ~NdiSource() override;
    bool open(const std::string& name, bool premultiplied, std::string& error);
    media::FramePtr frame();             // nullptr = ingen ny bild
    bool connected() const;
    int read(float* out, int frames) override;
    bool finished() const override;
    uint64_t underruns() const override { return 0; }
    void stop();

private:
    struct State;
    std::shared_ptr<State> state() const;
    mutable std::mutex m_;
    std::shared_ptr<State> s_;
    bool premultiplied_ = false;
    int64_t last_stamp_ = 0;
    int last_w_ = 0, last_h_ = 0;
};

}
