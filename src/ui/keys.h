#pragma once
// Kortkommandon skrivs på ett sätt i koden och i arbetsfilen ("Ctrl+S"), och visas som de heter på datorn.
// På Mac är Ctrl i filen Cmd-tangenten, så att en visning från Windows har samma kortkommandon där, och Win är Ctrl.
#include <map>
#include <string>

namespace ui {

inline std::string key_label(std::string s) {
#if defined(__APPLE__)
    auto swap = [&](const std::string& from, const std::string& to) {
        for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    };
    swap("Ctrl", "Cmd");
    swap("Win+", "Ctrl+");
    swap("Alt", "Option");
#endif
    return s;
}

// För texter som står i koden. Pekaren gäller tills programmet avslutas.
inline const char* keys(const char* text) {
    static std::map<std::string, std::string> done;
    const auto it = done.find(text);
    return (it != done.end() ? it : done.emplace(text, key_label(text)).first)->second.c_str();
}

}
