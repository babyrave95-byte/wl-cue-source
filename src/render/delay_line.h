#pragma once
// Fördröjer bilden till en utgång. Här bestäms bara vilken bild som ska visas; själva bilderna ligger i numrerade platser
// som ägs av Outputs.
#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

namespace render {

class DelayLine {
public:
    // En ny bild har ritats vid tiden 'now' (sekunder). Ger platsen att spara den på, eller -1 om den ska hoppas över
    // för att inte ta mer än 'most' platser.
    int push(double now, double delay, int most) {
        if (last_ >= 0) step_ += (std::clamp(now - last_, 0.001, 0.1) - step_) * 0.1;
        last_ = now;
        every_ = std::max(1, int(std::ceil((delay / step_ + 3) / std::max(4, most))));
        if (++turn_ % unsigned(every_) != 0 && !frames_.empty()) return -1;
        int slot = made_;
        if (free_.empty()) ++made_;
        else { slot = free_.back(); free_.pop_back(); }
        frames_.push_back({slot, now});
        return slot;
    }

    // Platsen med bilden som ska visas nu. Normalt nästa bild varje gång: valdes alltid den som ligger närmast i tid skulle
    // små variationer i takten visa en bild två gånger och hoppa över nästa.
    int show(double now, double delay) {
        const double want = now - delay;
        size_t best = 0;
        for (size_t i = 1; i < frames_.size(); ++i)
            if (std::abs(frames_[i].at - want) <= std::abs(frames_[best].at - want)) best = i;
        if (every_ == 1 && started_ && frames_.size() > 1 && std::abs(frames_[1].at - want) < 0.75 * step_) best = 1;
        started_ = true;
        for (; best > 0; --best) { free_.push_back(frames_.front().slot); frames_.pop_front(); }
        return frames_.front().slot;
    }

    int slots() const { return made_; }
    const std::vector<int>& free_slots() const { return free_; }

private:
    struct Frame { int slot; double at; };
    std::deque<Frame> frames_;           // den första är den som visas
    std::vector<int> free_;
    double last_ = -1, step_ = 1.0 / 60;
    int made_ = 0, every_ = 1;
    unsigned turn_ = 0;
    bool started_ = false;
};

}
