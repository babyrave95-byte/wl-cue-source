#pragma once
#include <string>
struct App;

namespace ui {
void draw(App& app);
// Sparar utgångens bild som PPM (självtestet och felsökning).
bool save_output_shot(App& app, size_t output, const std::string& path);
// Självtestet: finns tecknen för cuernas typer i typsnitten? Annars ritas "?" i stället. Ger tecknet som saknas, eller tomt.
std::string missing_icon();

}
