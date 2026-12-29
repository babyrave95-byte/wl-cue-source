// Det som startar cuer utan GO: tangenter, MIDI och klockslag.
#include "app.h"
#include "ui/keys.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <ctime>

using show::CuePtr;

// Tangentens namn med Ctrl, Alt och Skift, efter bokstaven på tangentbordet. Tom för Ctrl, Skift osv. ensamma.
static std::string key_text(const SDL_Keysym& k) {
    switch (k.sym) {
        case SDLK_UNKNOWN: case SDLK_LCTRL: case SDLK_RCTRL: case SDLK_LSHIFT: case SDLK_RSHIFT: case SDLK_LALT: case SDLK_RALT:
        case SDLK_LGUI: case SDLK_RGUI: case SDLK_MODE: case SDLK_CAPSLOCK: case SDLK_NUMLOCKCLEAR: return "";
        default: break;
    }
    std::string name;
    if (k.sym >= 0x80 && k.sym < 0x800) {
        // Å, Ä, Ö: samma stavning oavsett version av SDL, eftersom namnet sparas i arbetsfilen.
        const int c = k.sym >= 0xE0 && k.sym <= 0xFE && k.sym != 0xF7 ? k.sym - 0x20 : k.sym;
        name = {char(0xC0 | c >> 6), char(0x80 | (c & 0x3F))};
    } else name = SDL_GetKeyName(k.sym);
    if (name.empty()) return "";
    std::string mods;
#if defined(__APPLE__)
    const int ctrl = KMOD_GUI, win = KMOD_CTRL;             // se ui/keys.h
#else
    const int ctrl = KMOD_CTRL, win = KMOD_GUI;
#endif
    if (k.mod & ctrl) mods += "Ctrl+";
    if (k.mod & KMOD_ALT) mods += "Alt+";
    if (k.mod & win) mods += "Win+";
    if (k.mod & KMOD_SHIFT) mods += "Shift+";
    return mods + name;
}

// Tangenter som programmet självt måste ha kvar. Ensamma bokstäver får bytas ut: då startar tangenten cuen i stället.
static bool reserved(const std::string& key) {
    static const char* taken[] = {"Space", "Escape", "Up", "Down", "Ctrl+Up", "Ctrl+Down", "Delete", "Backspace", "Alt+Backspace", "Tab", "Return", "Alt+F4",
                                  "Ctrl+S", "Ctrl+Shift+S", "Ctrl+O", "Ctrl+N", "Ctrl+Z", "Ctrl+Shift+Z", "Ctrl+Y", "Ctrl+D", "Ctrl+G", "Ctrl+I",
                                  "Ctrl+L", "Ctrl+Shift+P", "Ctrl+A", "Ctrl+Left", "Ctrl+Right",
#if defined(__APPLE__)
                                  "Ctrl+Q", "Ctrl+W", "Ctrl+H", "Ctrl+M", "Ctrl+Backspace", "Ctrl+Tab",   // macOS egna
#endif
                                  };
    if (std::any_of(std::begin(taken), std::end(taken), [&](const char* t) { return key == t; })) return true;
    return key.size() == 6 && key.compare(0, 5, "Ctrl+") == 0 && key[5] >= '0' && key[5] <= '9';
}

bool App::cue_key(const SDL_KeyboardEvent& e) {
    if (e.type == SDL_KEYUP) {
        for (auto it = held_keys.begin(); it != held_keys.end();) {
            if (it->first != e.keysym.sym) { ++it; continue; }
            if (const CuePtr c = ws.find(it->second)) engine->release(c);
            it = held_keys.erase(it);
        }
        return false;
    }
    if (learn == Learn::Midi && e.keysym.sym == SDLK_ESCAPE) { learn = Learn::None; return true; } // avbryter bara, stoppar inget
    if (learn == Learn::Key) {
        const CuePtr c = ws.find(learn_cue);
        if (!c || e.keysym.sym == SDLK_ESCAPE) { learn = Learn::None; return true; }
        const std::string key = key_text(e.keysym);
        if (key.empty() || e.repeat) return true;
        if (reserved(key)) { set_status(ui::key_label(key) + " is used by WL Cue. Choose another key"); return true; }
        checkpoint();
        c->hotkey = key;
        learn = Learn::None;
        std::string others;
        ws.for_each([&](const CuePtr& o, int) { if (o != c && o->hotkey == key) others += (others.empty() ? "" : ", ") + ws.label(o->id); });
        if (!others.empty()) set_status(ui::key_label(key) + " also starts " + others);
        return true;
    }
    if (ImGui::GetIO().WantTextInput || ImGui::GetTopMostPopupModal()) return false;
    const std::string key = key_text(e.keysym);
    if (key.empty()) return false;
    std::vector<CuePtr> cues;
    ws.for_each([&](const CuePtr& c, int) { if (c->hotkey == key) cues.push_back(c); });
    if (!e.repeat)
        for (const auto& c : cues) {
            engine->start(c);
            held_keys.emplace_back(e.keysym.sym, c->id);
        }
    return !cues.empty();
}

void App::update_midi() {
    bool used = learn == Learn::Midi;
    ws.for_each([&](const CuePtr& c, int) { used = used || c->midi.on; });
    midi.want(used);
    for (const auto& e : midi.take()) {
        const show::MidiMessage& m = e.message;
        if (learn == Learn::Midi) {
            const CuePtr c = ws.find(learn_cue);
            if (!e.release && c && (m.type != show::MidiType::Control || m.value > 0)) {
                checkpoint();
                c->midi = {true, m.type, m.channel, m.number, -1};
            }
            if (!e.release) learn = Learn::None;
            continue;
        }
        int previous = 0;
        bool off = e.release;
        if (m.type == show::MidiType::Control) {
            int& last = midi_controls[m.channel * 128 + m.number];
            previous = last;
            last = m.value;
            off = m.value < 64 && previous >= 64;
        }
        std::vector<CuePtr> cues;
        ws.for_each([&](const CuePtr& c, int) {
            show::MidiTrigger t = c->midi;
            if (off) {
                t.value = -1;            // släppet har ett eget värde
                if (t.on && t.type == m.type && t.number == m.number && (!t.channel || t.channel == m.channel)) engine->release(c);
            }
            if (!e.release && show::midi_matches(c->midi, m, previous)) cues.push_back(c);
        });
        for (const auto& c : cues) engine->start(c);
    }
}

void App::update_clock() {
    const std::time_t t = std::time(nullptr);
    const std::time_t last = clock_checked;
    clock_checked = t;
    // Har datorn sovit, eller har klockan ställts om, startas inget i efterhand.
    if (!last || t <= last || t - last > 5) return;
    for (std::time_t s = last + 1; s <= t; ++s) {
        std::tm tm{};
#if defined(_WIN32)
        localtime_s(&tm, &s);
#else
        localtime_r(&s, &tm);
#endif
        std::vector<CuePtr> cues;
        ws.for_each([&](const CuePtr& c, int) {
            if (show::clock_matches(*c, tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec, (tm.tm_wday + 6) % 7)) cues.push_back(c);
        });
        for (const auto& c : cues) engine->start(c);
    }
}

void App::start_selected() { engine->start(selection()); }

void App::stop_selected() {
    const auto cues = selection();
    bool any = cues.empty();
    for (const auto& c : cues) any = engine->stop_cue(c->id) || any;
    if (!any) set_status(cues.size() == 1 ? ws.label(cues[0]->id) + " is not playing" : "None of the selected cues is playing");
}

void App::pause_selected() {
    // En grupp pausas genom det som den har startat.
    std::vector<show::InstancePtr> list;
    std::vector<uint64_t> serials;
    for (const auto& i : engine->instances())
        if (is_picked(i->cue->id) || std::find(serials.begin(), serials.end(), i->parent_group) != serials.end()) { list.push_back(i); serials.push_back(i->serial); }
    const bool running = std::any_of(list.begin(), list.end(), [](const auto& i) { return i->state == show::RunState::Running; });
    for (const auto& i : list) if (i->state == (running ? show::RunState::Running : show::RunState::Paused)) engine->toggle_pause(i);
}
