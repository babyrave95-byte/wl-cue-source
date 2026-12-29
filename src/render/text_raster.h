#pragma once
// Ritar text till en RGBA-bild med en TrueType-typsnittsfil (text-cuer).
#include <string>
#include <vector>
#include <cstdint>

namespace render {

struct TextStyle {
    std::string font_path;     // tom = systemets standardtypsnitt
    float size_px = 96.0f;
    float color[4] = {1, 1, 1, 1};
    float background[4] = {0, 0, 0, 0};
    int align = 1;             // 0 vänster, 1 mitten, 2 höger
    float line_spacing = 1.15f;
    int padding = 24;
};

struct TextImage { int width = 0, height = 0; std::vector<uint8_t> rgba; };

// Tom bild om typsnittet saknas.
TextImage rasterize_text(const std::string& utf8, const TextStyle& style, std::string& error);
std::string default_font_path();
// Filen för en cues typsnitt: en sökväg, "preset:<namn>" eller tomt. Tomt svar = det finns inte på datorn.
std::string font_file(const std::string& font);

}
