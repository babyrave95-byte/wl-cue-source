#pragma once
// Packar upp WLC1 till minne som grafikkortet läser direkt, med två trådar per bild.
#include "wlc1.h"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace media {

// En extra tråd som hjälper till med samma arbete som anroparen. Hinner den inte vakna gör anroparen allt själv.
class Helper {
public:
    ~Helper();
    void run(const std::function<void()>& work);     // 'work' körs av båda samtidigt
private:
    std::thread thread_;
    std::mutex m_;
    std::condition_variable cv_;
    const std::function<void()>* job_ = nullptr;
    bool busy_ = false, quit_ = false;
};

class Wlc1Unpacker {
public:
    // Läser och kontrollerar huvudet. Sedan är h.raw_size storleken som behövs.
    bool open(const uint8_t* packet, size_t size, wlc1::Header& h);
    // Packar upp till 'to', som bara skrivs och aldrig läses. Ska ligga på en jämn adress (16 byte).
    bool unpack(uint8_t* to, Helper* helper);
private:
    struct Chunk { size_t at; uint32_t packed, size; bool stored; };
    const uint8_t* packet_ = nullptr;
    std::vector<Chunk> chunks_;
};

}
