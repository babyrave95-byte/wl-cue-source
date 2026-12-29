#pragma once
// Det som bara macOS egna gränssnitt kan göra. Finns bara i Mac-bygget (mac.mm).
#include <string>
#include <vector>

namespace mac {

// Hindrar macOS från att sakta ner programmet när ett annat program ligger framför eller skärmen är täckt.
void stay_awake();

// Öppna- och spara-rutorna. extensions: tillåtna filändelser utan punkt, tomt = alla.
std::vector<std::string> open_files(const char* title, const std::vector<std::string>& extensions, bool multiple);
std::string save_file(const char* title, const std::string& suggested);

// Utgång i helskärm: över menyraden och Dock, på alla skrivbord, och tar inte över tangentbordet. ns_window är en NSWindow.
void make_output_window(void* ns_window);

}
