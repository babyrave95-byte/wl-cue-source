#pragma once
// Klippet i inspektören: ljudets vågform, start och slut, toning av ljudet, och en bild av platsen man spolar till.
#include "app.h"

namespace ui {

// Ritar klippet. true = cuen ändrades. 'editing' är sant så länge ett handtag dras.
bool draw_clip(App& app, show::Cue& c, double duration, float height, bool& editing);
double clip_position(uint32_t cue_id);   // platsen som är vald när cuen inte spelar, sekunder in i filen, -1 = ingen
void clip_shutdown();                    // väntar in trådarna

}
