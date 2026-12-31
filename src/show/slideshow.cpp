#include "show/slideshow.h"
#include <algorithm>
#include <cmath>

namespace show {

namespace {
const double GAP = 0.02, MARGIN = 0.05;  // delar av utgångens kortaste sida
const double CROP = 0.2;                 // så mycket får försvinna utanför kanten när programmet väljer själv

// Så stor del av utgången som bilden täcker när hela syns.
double covers(double picture, double output) { return std::min(picture / output, output / picture); }
double beside(double a, double b) { return a + b; }
double stacked(double a, double b) { return 1 / (1 / a + 1 / b); }

// Slumpad men samma för samma siffra, 0..1.
double pick(uint64_t seed, uint64_t what) {
    uint64_t x = seed * 0x9E3779B97F4A7C15ull + what * 0xD1B54A32D192ED03ull;
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27; x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return double(x >> 11) / 9007199254740992.0;
}
}

Pair pair_up(double a, double b, double output) {
    if (a <= 0 || b <= 0 || output <= 0) return Pair::None;
    const double alone = std::max(covers(a, output), covers(b, output));
    if (alone > 0.62) return Pair::None;                     // en av dem fyller bra som den är
    const double row = covers(beside(a, b), output), column = covers(stacked(a, b), output);
    if (std::max(row, column) < alone + 0.2) return Pair::None;
    return row >= column ? Pair::Beside : Pair::Stacked;
}

SlideBox slide_box(const Slide& s, SlideFit fit, double zoom, double ow, double oh) {
    if (s.picture <= 0 || ow <= 0 || oh <= 0) return {0, 0, ow, oh};
    // Varannan bild närmar sig, varannan backar. Farten är jämn hela vägen, så att rörelsen inte stannar i övergångarna.
    const double grow = 1 + std::max(0.0, zoom);
    double t = std::clamp(s.progress, 0.0, 1.0);
    if (pick(s.seed, 1) < 0.5) t = 1 - t;
    const double output = ow / oh, shortest = std::min(ow, oh), a = s.picture;
    const Pair pair = s.mate > 0 ? (s.slot ? pair_up(s.mate, a, output) : pair_up(a, s.mate, output)) : Pair::None;

    if (pair != Pair::None) {
        const double gap = shortest * GAP, bw = ow - 2 * shortest * MARGIN, bh = oh - 2 * shortest * MARGIN, side = s.slot ? 1 : -1;
        const double scale = zoom > 0 ? (1 + (grow - 1) * t) / grow : 1;      // de två rör sig som en bild
        SlideBox b;
        if (pair == Pair::Beside) {
            b.h = std::min(bh, (bw - gap) / beside(a, s.mate));
            b.w = b.h * a;
            b.x = side * (b.h * s.mate + gap) / 2;
        } else {
            b.w = std::min(bw, (bh - gap) * stacked(a, s.mate));
            b.h = b.w / a;
            b.y = side * (b.w / s.mate + gap) / 2;
        }
        return {b.x * scale, b.y * scale, b.w * scale, b.h * scale};
    }

    const double lost = 1 - covers(a, output);
    if (fit == SlideFit::Fill || (fit == SlideFit::Auto && lost <= CROP)) {
        const double h = std::max(oh, ow / a) * (1 + (grow - 1) * t), w = h * a;
        // Rörelsen drar åt ett håll, men aldrig så långt att kanten syns.
        const double angle = pick(s.seed, 2) * 6.283185307179586, drift = zoom > 0 ? 0.7 * t : 0;
        const double up = a < output ? 0.3 : 0;              // hellre bort med golvet än med huvudet
        return {(w - ow) / 2 * std::cos(angle) * drift, (h - oh) / 2 * std::clamp(up + std::sin(angle) * drift, -1.0, 1.0), w, h};
    }
    const double margin = lost < 0.02 ? 0 : shortest * MARGIN;
    const double h = std::min(oh - 2 * margin, (ow - 2 * margin) / a) * (zoom > 0 ? (1 + (grow - 1) * t) / grow : 1);
    return {0, 0, h * a, h};
}

}
