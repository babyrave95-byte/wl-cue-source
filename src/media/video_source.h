#pragma once
// Bildspår för en cue: läser och avkodar i en egen tråd, en bit före klockan.
// Allt som WLC Player kan spela fungerar här: WLC1 (avkodas på grafikkortet), WLC2, ProRes, HAP, H.264, NotchLC,
// allt annat som FFmpeg kan läsa, och stillbilder.
#include "media/frame.h"
#include "media/probe.h"
#include <atomic>
#include <memory>
#include <string>

namespace media {

struct VideoStats {
    uint64_t presented = 0, dropped = 0;
    int queued = 0, queue_capacity = 0;
    uint64_t bytes_read = 0;
};

class VideoSource {
public:
    VideoSource();
    ~VideoSource();
    VideoSource(const VideoSource&) = delete;
    VideoSource& operator=(const VideoSource&) = delete;

    // Öppnar filen och avkodar första bilden. false + error om det inte går.
    bool open(const std::string& path, std::string& error);
    void set_light();                    // före open: en tråd med låg prioritet och ungefärliga bilder, för att inte störa det som spelar
    const MediaInfo& info() const;
    bool is_still() const;

    // Spelområde i sekunder från filens början. out <= 0 = till slutet. loops 0 = oändligt.
    void set_range(double in, double out, int loops);
    double lap_length() const;
    // Startar bakgrundsavkodningen från spelområdets början. Kan anropas i förväg så att kön hinner fyllas.
    // 'from': så långt in i cuen (sekunder, varven medräknade) som uppspelningen ska börja.
    void prepare(double from = 0);
    bool ready() const;                  // kön är fylld eller filen slut
    // Bilden som ska synas 't' sekunder efter att cuen startade. nullptr = ingen ny bild sedan förra anropet.
    FramePtr frame_at(double t);
    // Första bilden (för förhandsvisning och stillbilder).
    FramePtr poster() const;
    bool finished(double t) const;       // alla varv har spelats
    void stop();
    VideoStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}
