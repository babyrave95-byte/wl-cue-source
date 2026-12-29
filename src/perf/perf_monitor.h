#pragma once
// Mätvärden till prestandarutan: bildfrekvens, disk, processor, grafikkort, minne och ljud.
// Systemvärden läses ungefär en gång per sekund; bildtider varje bildruta.
#include <cstdint>
#include <string>
#include <vector>

namespace perf {

struct Snapshot {
    double ui_fps = 0;
    double frame_ms = 0, frame_ms_max = 0;   // huvudloopens tid per bildruta
    double gpu_ms = 0;                       // grafikkortets ritningstid för utgångarna (GL-mätning)
    double cpu_process = 0;                  // % av hela datorn
    double cpu_system = 0;                   // % av hela datorn
    int cpu_cores = 0;
    double disk_read_mb = 0;                 // MB/s, programmets läsningar
    double media_read_mb = 0;                // MB/s, mediefilerna
    double upload_mb = 0;                    // MB/s till grafikkortet
    double gpu_util = -1;                    // % (Windows och Mac), -1 = okänt
    double gpu_util_self = -1;               // % för WL Cue (Windows), -1 = okänt
    double vram_used_mb = -1, vram_budget_mb = -1;
    double ram_mb = 0;                       // programmets arbetsminne
    double ram_system_pct = 0;
    std::string gpu_name, gl_version;
    double audio_latency_ms = 0, audio_load = 0;
    uint64_t audio_underruns = 0;
    int voices = 0;
    uint64_t video_dropped = 0, video_presented = 0;
    int decode_queue_min = -1, decode_queue_cap = 0;
    int active_cues = 0;
    std::vector<double> output_fps;
};

class Monitor {
public:
    Monitor();
    ~Monitor();
    void frame(double frame_ms);             // varje varv i huvudloopen
    void set_counters(uint64_t media_bytes, uint64_t upload_bytes);
    bool tick();                             // true när systemvärdena har uppdaterats
    Snapshot snap;
    std::vector<float> frame_history;        // senaste bildtiderna (ms) för diagrammet
private:
    struct Impl;
    Impl* d_;
};

}
