#pragma once
// Bildspelets placering: hur en bild, eller två bredvid varandra, läggs ut på en utgång, och hur den rör sig långsamt.
// Bara räkning, så att det går att testa utan grafik.
#include "show/cue.h"
#include <cstdint>

namespace show {

enum class Pair { None, Beside, Stacked };

// Gör sig två bilder bättre tillsammans än en och en? Måtten är bredd genom höjd. 0 = okänt.
Pair pair_up(double first, double second, double output);

struct Slide {
    double picture = 0;                  // bredd genom höjd
    double mate = 0;                     // den andra bildens, 0 = ensam
    int slot = 0;                        // 1 = till höger eller underst
    double progress = 0;                 // 0..1, hur stor del av bildens tid som har gått
    uint64_t seed = 0;                   // samma siffra = samma rörelse
};
struct SlideBox { double x = 0, y = 0, w = 0, h = 0; };      // mitten räknat från utgångens mitt, y nedåt, och storleken
SlideBox slide_box(const Slide& s, SlideFit fit, double zoom, double output_w, double output_h);

}
