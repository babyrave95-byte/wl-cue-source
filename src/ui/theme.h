#pragma once
#include "imgui.h"

namespace ui {

// WL Cues egen färgskala: grafit med petrol som accent, bärnsten för det som väntar på GO.
namespace color {
inline const ImVec4 accent{0.18f, 0.72f, 0.70f, 1.0f};      // petrol
inline const ImVec4 standby{0.98f, 0.70f, 0.22f, 1.0f};     // bärnsten: nästa GO
inline const ImVec4 running{0.30f, 0.82f, 0.45f, 1.0f};     // grön: spelar
inline const ImVec4 paused{0.55f, 0.62f, 0.95f, 1.0f};
inline const ImVec4 danger{0.92f, 0.30f, 0.28f, 1.0f};
inline const ImVec4 muted{0.55f, 0.58f, 0.62f, 1.0f};
inline const ImVec4 panel{0.105f, 0.115f, 0.13f, 1.0f};
}

void apply_theme(float scale);
void load_fonts(float scale, float density = 1.0f);   // density: bildpunkter per punkt (Retina = 2)
extern ImFont* font_big;     // GO-knappen och cuenamnet i standby
extern ImFont* font_mono;    // tider
// Cuelistans fyra storlekar: typsnitt för text och tider
constexpr int LIST_SIZES = 4;
extern ImFont* font_list[LIST_SIZES];
extern ImFont* font_list_mono[LIST_SIZES];

}
