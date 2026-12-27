#pragma once
// Inställningar som hör till datorn och inte till arbetsfilen. En liten JSON-fil per sak i programmets datamapp.
#include <nlohmann/json.hpp>
#include <SDL.h>
#include <filesystem>
#include <fstream>
#include <string>

inline std::filesystem::path computer_settings_path(const char* name) {
    char* dir = SDL_GetPrefPath("Widelane", "WL Cue");
    if (!dir) return {};
    const std::string s = dir;
    SDL_free(dir);
    return std::filesystem::u8path(s) / name;
}

// Alltid ett objekt, tomt om filen saknas eller är trasig.
inline nlohmann::json load_computer_settings(const char* name) {
    std::ifstream f(computer_settings_path(name), std::ios::binary);
    nlohmann::json j = f ? nlohmann::json::parse(f, nullptr, false) : nlohmann::json();
    return j.is_object() ? j : nlohmann::json::object();
}

inline void save_computer_settings(const char* name, const nlohmann::json& j) {
    std::ofstream f(computer_settings_path(name), std::ios::binary | std::ios::trunc);
    f << j.dump(2) << "\n";
}
