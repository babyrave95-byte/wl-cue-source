#pragma once
// En mottagare av en utgångs bild utanför datorns skärmar: NDI eller ett DeckLink-kort.
// OpenGL-tråden lämnar bilder med submit(). Mottagaren har en egen tråd och en egen klocka och tar alltid den senaste bilden,
// så att den aldrig kan bromsa visningen.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace io {

struct SinkFrame {
    int width = 0, height = 0;
    bool alpha = false;                  // alfakanalen betyder något (annars är bilden täckande)
    std::vector<uint8_t> bgra;           // översta raden först, width * 4 byte per rad
};
using SinkFramePtr = std::shared_ptr<const SinkFrame>;

class VideoSink {
public:
    virtual ~VideoSink() = default;
    void submit(SinkFramePtr f) {
        { std::lock_guard<std::mutex> l(m_); latest_ = std::move(f); }
        cv_.notify_all();
    }
    // Storleken som mottagaren vill ha. 0 = utgångens egen storlek.
    int width() const { return width_; }
    int height() const { return height_; }
    bool running() const { return running_; }
    uint64_t frames() const { return ticks_; }
    std::string status() const { std::lock_guard<std::mutex> l(m_); return status_; }
    // Väntar tills mottagaren har tagit en bild till sedan 'seen'. Då kan visningen ritas i mottagarens takt.
    void wait_tick(uint64_t& seen, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, timeout, [&] { return ticks_ != seen || !running_; });
        seen = ticks_;
    }

protected:
    SinkFramePtr latest() const { std::lock_guard<std::mutex> l(m_); return latest_; }
    void tick() {
        { std::lock_guard<std::mutex> l(m_); ++ticks_; }
        cv_.notify_all();
    }
    void set_status(const std::string& s, bool running) {
        { std::lock_guard<std::mutex> l(m_); status_ = s; running_ = running; }
        cv_.notify_all();
    }
    // Väntar tills 'stop_' sätts eller tiden går ut. true = stoppa.
    bool wait_stop(std::chrono::milliseconds t) {
        std::unique_lock<std::mutex> l(m_);
        return cv_.wait_for(l, t, [&] { return stop_.load(); });
    }
    void request_stop() {
        { std::lock_guard<std::mutex> l(m_); stop_ = true; }
        cv_.notify_all();
    }

    mutable std::mutex m_;
    std::condition_variable cv_;
    SinkFramePtr latest_;
    std::string status_;
    std::atomic<uint64_t> ticks_{0};
    std::atomic<bool> running_{false}, stop_{false};
    std::atomic<int> width_{0}, height_{0};
};

}
