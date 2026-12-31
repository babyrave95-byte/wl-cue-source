#pragma once
// Minne som grafikkortet läser direkt, och som trådarna får packa upp filmer i. Utan det kopieras varje bild en gång till
// i ritloopen, och på en bärbar dator är det arbetsminnet som tar slut först när många filmer i 4K spelar samtidigt.
// Bitarna skapas och tas bort i OpenGL-tråden (render/mapped_memory). Finns ingen ledig packas bilden upp i vanligt minne.
#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace media {

class FrameMemory {
public:
    struct Slab {
        uint8_t* data = nullptr;
        size_t size = 0;
        unsigned buffer = 0;             // OpenGL-bufferten, eller 0 i prov utan ett sådant kort
        double unused_since = 0;
    };
    using Ref = std::shared_ptr<Slab>;   // biten blir ledig när den sista släpper den

    // Vilken tråd som helst. nullptr = ingen ledig; då skapas en till nästa gång. Anropa written() när bilden är skriven.
    Ref take(size_t size) {
        std::lock_guard<std::mutex> l(s_->m);
        if (!s_->on) return nullptr;
        auto best = s_->free.end();
        for (auto it = s_->free.begin(); it != s_->free.end(); ++it)
            if ((*it)->size >= size && (*it)->size <= size * 3 && (best == s_->free.end() || (*it)->size < (*best)->size)) best = it;
        if (best == s_->free.end()) {
            if (s_->wanted.size() < 16) s_->wanted.push_back(size);
            return nullptr;
        }
        Slab* b = *best;
        s_->free.erase(best);
        ++s_->writing;
        return Ref(b, [s = s_](Slab* p) {
            std::lock_guard<std::mutex> g(s->m);
            p->unused_since = s->now;
            s->free.push_back(p);
        });
    }
    void written() {
        std::lock_guard<std::mutex> l(s_->m);
        if (--s_->writing == 0) s_->cv.notify_all();
    }

    // ---------- OpenGL-tråden ----------
    void turn_on() { std::lock_guard<std::mutex> l(s_->m); s_->on = true; }
    // Efter detta skriver ingen i bitarna. De får tas bort även om någon bild fortfarande håller i en.
    void turn_off() {
        std::unique_lock<std::mutex> l(s_->m);
        s_->on = false;
        s_->wanted.clear();
        s_->cv.wait(l, [&] { return s_->writing == 0; });
    }
    size_t wanted() {                    // storleken på en bit som saknades, eller 0
        std::lock_guard<std::mutex> l(s_->m);
        if (s_->wanted.empty()) return 0;
        const size_t n = *std::max_element(s_->wanted.begin(), s_->wanted.end());
        s_->wanted.pop_front();
        return n;
    }
    void add(const Slab& b) {
        std::lock_guard<std::mutex> l(s_->m);
        s_->all.push_back(std::make_unique<Slab>(b));
        s_->all.back()->unused_since = s_->now;
        s_->free.push_back(s_->all.back().get());
    }
    // En ledig bit som inte har använts på 'seconds' tas ur listan. false = ingen.
    bool take_unused(double now, double seconds, Slab& out) {
        std::lock_guard<std::mutex> l(s_->m);
        s_->now = now;
        for (auto it = s_->free.begin(); it != s_->free.end(); ++it) {
            Slab* b = *it;
            if (now - b->unused_since < seconds) continue;
            out = *b;
            s_->free.erase(it);
            s_->all.erase(std::find_if(s_->all.begin(), s_->all.end(), [&](const auto& p) { return p.get() == b; }));
            return true;
        }
        return false;
    }
    std::vector<Slab> everything() const {
        std::lock_guard<std::mutex> l(s_->m);
        std::vector<Slab> v;
        for (const auto& b : s_->all) v.push_back(*b);
        return v;
    }

private:
    struct State {
        std::mutex m;
        std::condition_variable cv;
        std::vector<std::unique_ptr<Slab>> all;
        std::vector<Slab*> free;
        std::deque<size_t> wanted;
        int writing = 0;
        bool on = false;
        double now = 0;
    };
    std::shared_ptr<State> s_ = std::make_shared<State>();       // lever så länge någon bild gör det
};

// En för hela programmet. Avstängd tills OpenGL-tråden har slagit på den.
inline FrameMemory& frame_memory() { static FrameMemory m; return m; }

}
