#pragma once
// Kopierar bilder till mappade buffertar på grafikkortet med flera trådar samtidigt.
// En 4K-bild i WLC1 är ungefär 9 MB; åtta lager i 50 bilder per sekund är mer än en kärna hinner kopiera
// till drivrutinens minne. Kopieringarna delas i bitar som trådarna (och anroparen) tar i tur och ordning.
#include "render/gpu.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace render {

class CopyPool {
public:
    CopyPool() {
        const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
        const unsigned n = std::min(8u, hw / 2); // lämna kärnor åt avkodningen
        for (unsigned i = 0; i < n; ++i) threads_.emplace_back([this] { work(); });
    }
    ~CopyPool() {
        {
            std::lock_guard<std::mutex> l(m_);
            quit_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
    }
    CopyPool(const CopyPool&) = delete;
    CopyPool& operator=(const CopyPool&) = delete;

    // Gör alla kopieringar och återvänder när de är klara.
    void run(const std::vector<UploadCopy>& copies) {
        size_t total = 0;
        for (const auto& c : copies) total += c.size;
        if (copies.empty()) return;
        if (threads_.empty() || total < (size_t(4) << 20)) {
            for (const auto& c : copies) std::memcpy(c.dst, c.src, c.size);
            return;
        }
        // Bitar på 1 MB, så att trådarna delar lika även när lagren är olika stora.
        constexpr size_t CHUNK = size_t(1) << 20;
        {
            std::unique_lock<std::mutex> l(m_);
            done_.wait(l, [this] { return busy_ == 0; }); // en sen tråd kan fortfarande titta på förra listan
            chunks_.clear();
            for (const auto& c : copies)
                for (size_t off = 0; off < c.size; off += CHUNK)
                    chunks_.push_back({static_cast<char*>(c.dst) + off, static_cast<const char*>(c.src) + off, std::min(CHUNK, c.size - off)});
            next_ = 0;
            left_ = chunks_.size();
            ++job_;
        }
        cv_.notify_all();
        drain();
        // Vänta även tills ingen tråd längre läser listan, så att nästa jobb kan bygga om den.
        std::unique_lock<std::mutex> l(m_);
        done_.wait(l, [this] { return left_ == 0 && busy_ == 0; });
    }

private:
    void drain() {
        for (;;) {
            const size_t i = next_.fetch_add(1);
            if (i >= chunks_.size()) return;
            std::memcpy(chunks_[i].dst, chunks_[i].src, chunks_[i].size);
            std::lock_guard<std::mutex> l(m_);
            if (--left_ == 0) done_.notify_all();
        }
    }
    void work() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return quit_ || job_ != seen; });
                if (quit_) return;
                seen = job_;
                ++busy_;
            }
            drain();
            std::lock_guard<std::mutex> l(m_);
            if (--busy_ == 0) done_.notify_all();
        }
    }

    std::vector<std::thread> threads_;
    std::vector<UploadCopy> chunks_;
    std::atomic<size_t> next_{0};
    size_t left_ = 0;
    int busy_ = 0;
    uint64_t job_ = 0;
    bool quit_ = false;
    std::mutex m_;
    std::condition_variable cv_, done_;
};

}
