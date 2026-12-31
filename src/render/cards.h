#pragma once
// Datorns grafikkort: vilka som finns, vilket en skärm sitter på och vilket WL Cue ska använda (bara Windows).
// Sitter skärmen på ett annat kort än det WL Cue ritar med måste varje bild flyttas dit, och det märks med tunga filmer.
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace render {

// Är 'screen' ett annat kort än det som OpenGL ritar med? Osäkra namn ger nej, hellre än en falsk varning.
inline bool other_card(std::string renderer, std::string screen) {
    auto lower = [](std::string& s) { for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); };
    lower(renderer);
    lower(screen);
    auto maker = [](const std::string& s) {
        if (s.find("nvidia") != std::string::npos || s.find("geforce") != std::string::npos) return 1;
        if (s.find("amd") != std::string::npos || s.find("radeon") != std::string::npos) return 2;
        return s.find("intel") != std::string::npos ? 3 : 0;
    };
    const int a = maker(renderer), b = maker(screen);
    if (!a || !b) return false;
    if (a != b) return true;
    // Samma tillverkare: jämför modellen. NVIDIA skriver hela namnet i OpenGL, de andra ibland ett kortare.
    return a == 1 && renderer.find(screen) == std::string::npos;
}

std::vector<std::string> cards();                    // namnen, tom lista om det inte går att ta reda på
std::string card_of_screen(int x, int y, int w, int h);      // "" = okänt

enum class CardChoice { Fastest, PowerSaving };
CardChoice card_choice();                            // sparas i Windows för just det här programmet och den här datorn
bool choose_card(CardChoice c);                      // gäller från nästa start

}
