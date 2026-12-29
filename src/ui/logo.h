#pragma once
// Programmets logga (wlcue-logo.png bredvid programmet): fönsterikon och bild i gränssnittet.
#include "render/gl_api.h"
#include <cstdint>
#include <vector>

namespace ui {

// Loggan i size x size bildpunkter, RGBA med rak alfa. Tom om filen saknas.
std::vector<uint8_t> logo_pixels(int size);
// Sätter ikonen på ett fönster (titelraden och aktivitetsfältet).
void set_window_icon(SDL_Window* w);
// Loggan som textur, förminskad till size x size. 0 = filen saknas.
GLuint logo_texture(int size);
inline float logo_density = 1.0f;           // bildpunkter per punkt (Retina = 2)
void free_logo_textures();

}
