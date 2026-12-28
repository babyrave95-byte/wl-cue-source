#pragma once
// Avtappning av ljudmixen till en utgång med egen klocka (NDI eller DeckLink).
// Mixern skriver, utgångens tråd läser. Ljudet hålls kvar 'delay' sampel så att det går i takt med bilden.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <vector>

namespace audio {

class AudioTap {
public:
    static constexpr int RATE = 48000;
    explicit AudioTap(int delay_frames) : delay_(std::max(0, delay_frames)), ring_(size_t(CAPACITY) * 2) {}

    // Ny fördröjning medan utgången går. Vid en kortare släpps det ljud som annars skulle komma för sent.
    void set_delay(int delay_frames) {
        std::lock_guard<std::mutex> l(m_);
        delay_frames = std::clamp(delay_frames, 0, CAPACITY - RATE / 2);
        if (delay_frames == delay_) return;
        const int drop = std::clamp(delay_ - delay_frames, 0, count_);
        head_ = (head_ + drop) % CAPACITY;
        count_ -= drop;
        delay_ = delay_frames;
        running_ = false;
    }

    // Mixertråden: stereo, 48 kHz.
    void push(const float* stereo, int frames) {
        std::lock_guard<std::mutex> l(m_);
        if (count_ + frames > CAPACITY) { // ingen läser: släpp det äldsta
            const int drop = std::min(count_, count_ + frames - CAPACITY);
            head_ = (head_ + drop) % CAPACITY;
            count_ -= drop;
        }
        for (int i = 0; i < std::min(frames, CAPACITY); ++i) {
            const int at = (head_ + count_) % CAPACITY;
            ring_[size_t(at) * 2] = stereo[i * 2];
            ring_[size_t(at) * 2 + 1] = stereo[i * 2 + 1];
            ++count_;
        }
    }

    // Allt som är äldre än fördröjningen (för NDI, där mottagaren sköter klockan). Returnerar antalet sampel.
    int drain(std::vector<float>& out) {
        std::lock_guard<std::mutex> l(m_);
        const int n = std::max(0, count_ - delay_);
        out.resize(size_t(n) * 2);
        for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) out[size_t(i) * 2 + size_t(c)] = at(i, c);
        head_ = (head_ + n) % CAPACITY;
        count_ -= n;
        return n;
    }

    // Exakt 'frames' sampel i mottagarens takt (DeckLink). Kortets klocka och ljudkortets går aldrig exakt lika,
    // så ljudet sträcks omärkligt (högst 0,2 %) för att bufferten varken ska ta slut eller växa.
    void pull(float* out, int frames) {
        std::lock_guard<std::mutex> l(m_);
        const int target = delay_ + CUSHION;
        if (!running_ && count_ >= target + frames) { running_ = true; frac_ = 0; level_ = count_; }
        if (running_ && count_ > target + RATE / 4) { // långt efter (t.ex. efter ett stopp): hoppa ikapp
            const int drop = count_ - target;
            head_ = (head_ + drop) % CAPACITY;
            count_ -= drop;
            level_ = count_;
        }
        level_ += (count_ - level_) * 0.02;
        const double ratio = 1.0 + std::clamp((level_ - target) / (RATE * 4.0), -0.002, 0.002);
        for (int i = 0; i < frames; ++i) {
            if (running_ && count_ < 4) running_ = false;
            if (!running_) { out[i * 2] = out[i * 2 + 1] = 0; continue; }
            const float x = float(frac_);
            for (int c = 0; c < 2; ++c) {
                const float a = at(0, c), b = at(1, c), d = at(2, c), e = at(3, c);
                const float k1 = 0.5f * (d - a), k2 = a - 2.5f * b + 2.0f * d - 0.5f * e, k3 = 0.5f * (e - a) + 1.5f * (b - d);
                out[i * 2 + c] = ((k3 * x + k2) * x + k1) * x + b;
            }
            frac_ += ratio;
            const int step = int(frac_);
            frac_ -= step;
            head_ = (head_ + step) % CAPACITY;
            count_ -= step;
        }
    }

private:
    static constexpr int CAPACITY = RATE * 2, CUSHION = 1536;
    float at(int i, int c) const { return ring_[size_t((head_ + i) % CAPACITY) * 2 + size_t(c)]; }
    std::mutex m_;
    int delay_, head_ = 0, count_ = 0;
    bool running_ = false;
    double frac_ = 0, level_ = 0;
    std::vector<float> ring_;
};

}
