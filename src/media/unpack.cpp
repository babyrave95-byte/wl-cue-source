#include "media/unpack.h"
#include "media/raw_file.h"
#include <lz4.h>
#include <algorithm>
#include <cstring>
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#define WLCUE_STREAM 1
#endif

namespace media {

namespace {
// Formatet: se wlc1.h
constexpr uint32_t CHUNK = 256 * 1024, STORED = 0x80000000u;

// Skriver förbi processorns cache. En vanlig kopiering läser först in det som ska skrivas över, och minnet är det som är trångt.
void copy_out(uint8_t* to, const uint8_t* from, size_t n) {
#if defined(WLCUE_STREAM)
    size_t i = 0;
    if ((reinterpret_cast<uintptr_t>(to) & 15) == 0)
        for (; i + 64 <= n; i += 64)
            for (size_t k = 0; k < 64; k += 16)
                _mm_stream_si128(reinterpret_cast<__m128i*>(to + i + k), _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + i + k)));
    std::memcpy(to + i, from + i, n - i);
#else
    std::memcpy(to, from, n);
#endif
}
}

Helper::~Helper() {
    { std::lock_guard<std::mutex> l(m_); quit_ = true; }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Helper::run(const std::function<void()>& work) {
    if (!thread_.joinable())
        thread_ = std::thread([this] {
            low_priority();
            std::unique_lock<std::mutex> l(m_);
            for (;;) {
                cv_.wait(l, [this] { return quit_ || job_; });
                if (quit_) return;
                const auto* job = job_;
                job_ = nullptr;
                busy_ = true;
                l.unlock();
                (*job)();
                l.lock();
                busy_ = false;
                cv_.notify_all();
            }
        });
    { std::lock_guard<std::mutex> l(m_); job_ = &work; }
    cv_.notify_all();
    work();
    std::unique_lock<std::mutex> l(m_);
    job_ = nullptr;                      // vaknade aldrig
    cv_.wait(l, [this] { return !busy_; });
}

bool Wlc1Unpacker::open(const uint8_t* packet, size_t size, wlc1::Header& h) {
    chunks_.clear();
    if (!wlc1::is_packet(packet, size)) return false;
    std::memcpy(&h, packet, sizeof h);
    wlc1::Plane planes[4];
    const uint32_t groups = wlc1::layout(h, planes);
    uint64_t pixels = 0;
    for (uint32_t i = 0; groups && i < h.planes; ++i) pixels += uint64_t(planes[i].blocks_x) * planes[i].blocks_y * 64;
    if (!groups || h.raw_size % 16 || h.raw_size < uint64_t(groups) * 16 || h.raw_size > uint64_t(groups) * 16 + pixels + 16 ||
        h.chunks != (uint64_t(h.raw_size) + CHUNK - 1) / CHUNK || size < sizeof h + size_t(h.chunks) * 4) return false;
    size_t at = sizeof h + size_t(h.chunks) * 4;
    for (uint32_t i = 0; i < h.chunks; ++i) {
        uint32_t s;
        std::memcpy(&s, packet + sizeof h + size_t(i) * 4, 4);
        const Chunk c{at, s & ~STORED, std::min(CHUNK, h.raw_size - i * CHUNK), (s & STORED) != 0};
        if (c.packed > size - at || (c.stored && c.packed != c.size)) return false;
        chunks_.push_back(c);
        at += c.packed;
    }
    packet_ = packet;
    return true;
}

bool Wlc1Unpacker::unpack(uint8_t* to, Helper* helper) {
    std::atomic<size_t> next{0};
    std::atomic<bool> ok{true};
    const std::function<void()> work = [&] {
        // LZ4 läser det som den nyss har skrivit. Därför packas varje bit upp i cachen först.
        static thread_local std::vector<uint8_t> room;       // bara i trådar som packar upp
        room.resize(CHUNK);
        uint8_t* const scratch = room.data();
        for (size_t i; ok && (i = next++) < chunks_.size();) {
            const Chunk& c = chunks_[i];
            const uint8_t* from = packet_ + c.at;
            if (!c.stored) {
                if (LZ4_decompress_safe(reinterpret_cast<const char*>(from), reinterpret_cast<char*>(scratch), int(c.packed), int(c.size)) != int(c.size)) { ok = false; break; }
                from = scratch;
            }
            copy_out(to + i * CHUNK, from, c.size);
        }
#if defined(WLCUE_STREAM)
        _mm_sfence();                    // allt ska ligga i minnet innan grafikkortet får bilden
#endif
    };
    if (helper) helper->run(work); else work();
    return ok;
}

}
