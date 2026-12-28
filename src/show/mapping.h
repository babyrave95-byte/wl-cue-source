#pragma once
// Virtuella utgångar: en stor bildyta som delas upp i områden, där varje område hamnar någonstans på en riktig utgång.
// Bara räkning, ingen grafik.
#include "show/workspace.h"
#include <vector>

namespace show {

// Avbildningen från en punkt på skärmen (bildpunkter) till området: (u, v) = (m0·p, m1·p) / (m2·p), 0..1 inom området.
struct Homography { double m[3][3]; };
// false = hörnen ligger så att det inte går (korsade, eller inbuktade).
bool region_to_uv(const Region& r, int screen_w, int screen_h, Homography& out);
bool convex(const double corner[4][2]);

void fill_screen(Region& r);                          // hela skärmen, rakt
void pixel_for_pixel(Region& r, const Output& screen);// samma storlek som i den virtuella utgången, övre vänstra hörnet ligger kvar
void rotate_right(Region& r);                         // bilden vrids ett kvarts varv medurs på samma yta
void flip(Region& r, bool horizontal);
// Lägger ett område för skärmen till höger om de andra, och gör ytan bredare om det behövs.
void add_region(Workspace& ws, size_t stage, int screen);
void side_by_side(Workspace& ws, size_t stage);       // ett område per skärm, i rad utan överlapp
void blend_overlaps(Output& stage);                   // mjuka kanter där två områden överlappar
int add_stage(Workspace& ws);                         // ny virtuell utgång över alla riktiga utgångar. Ger dess index.
void remove_output(Workspace& ws, size_t index);      // och rättar det som pekar på utgångarna efter den

}
