#pragma once
// Följarens bild av huvuddatorns klocka. Frågor skickas flera gånger i sekunden, och svaret med kortast väg fram och tillbaka
// bland de senaste gäller, eftersom köer i nätverket bara kan göra vägen längre. Skillnaden jämnas ut i stället för att hoppa.
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>

namespace netsync {

class FollowClock {
public:
    // Frågan skickades vid 'sent' och svaret kom vid 'got' (egen klocka, sekunder). 'theirs' är huvuddatorns tid när den svarade.
    void sample(double sent, double got, double theirs) {
        std::lock_guard<std::mutex> l(m_);
        const double rtt = got - sent;
        if (rtt < 0 || rtt > 1) return;
        recent_.push_back({got, rtt, theirs - (sent + got) / 2});
        while (recent_.size() > 40) recent_.pop_front();
        // Ett äldre svar är lite sämre, för datorernas klockor går inte exakt lika fort.
        auto doubt = [&](const Sample& s) { return s.rtt / 2 + (got - s.at) * 1e-4; };
        const auto best = std::min_element(recent_.begin(), recent_.end(), [&](const Sample& a, const Sample& b) { return doubt(a) < doubt(b); });
        rtt_ = best->rtt;
        error_ = best->offset - offset_;
        if (!ready_ || std::abs(error_) > 0.1) {         // början, eller huvuddatorn har startat om eller bytt ljudkort
            if (ready_) { const Sample last = recent_.back(); recent_.clear(); recent_.push_back(last); offset_ = last.offset; }
            else offset_ = best->offset;
            ready_ = ready_ || recent_.size() >= 5;
        } else {
            offset_ += error_ * (1 - std::exp(-(got - last_) / 0.4));       // mjukt: bilden får inte rycka
        }
        last_ = got;
    }
    bool ready() const { std::lock_guard<std::mutex> l(m_); return ready_; }
    double now(double mine) const { std::lock_guard<std::mutex> l(m_); return mine + offset_; }
    double error() const { std::lock_guard<std::mutex> l(m_); return error_; }     // senaste rättelsen, sekunder
    double rtt() const { std::lock_guard<std::mutex> l(m_); return rtt_; }
    void reset() { std::lock_guard<std::mutex> l(m_); recent_.clear(); ready_ = false; offset_ = last_ = error_ = rtt_ = 0; }

private:
    struct Sample { double at, rtt, offset; };
    mutable std::mutex m_;
    std::deque<Sample> recent_;
    bool ready_ = false;
    double offset_ = 0, last_ = 0, error_ = 0, rtt_ = 0;
};

}
