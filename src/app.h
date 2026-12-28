#pragma once
// Programmets tillstånd: arbetsfilen, motorn, ljudet, utgångarna och gränssnittets val.
#include "audio/mixer.h"
#include "control/countdown.h"
#include "control/midi.h"
#include "control/remote.h"
#include "convert/converter.h"
#include "perf/perf_monitor.h"
#include "render/outputs.h"
#include "show/engine.h"
#include "show/workspace.h"
#include <SDL.h>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct App {
    SDL_Window* window = nullptr;
    SDL_GLContext ctx = nullptr;
    std::unique_ptr<render::WindowPresenter> presenter; // visar kontrollfönstret
    float ui_scale = 1.0f;

    show::Workspace ws;
    audio::Mixer mixer;
    std::unique_ptr<show::Engine> engine;
    render::Outputs outputs;
    perf::Monitor perf;
    control::Remote remote;              // länken till Companion
    control::Countdown countdown;        // nedräkningen till WL TIMER
    int countdown_port = 0;              // --countdown-port: samma sak för den
    convert::Converter converter;        // konvertering till WLC1 i bakgrunden
    control::MidiIn midi;
    std::map<int, int> midi_controls;    // senaste värdet från varje kontroll, kanal * 128 + nummer
    enum class Learn { None, Key, Midi } learn = Learn::None;    // väntar på tangenten eller noten som ska starta cuen
    uint32_t learn_cue = 0;
    std::vector<std::pair<SDL_Keycode, uint32_t>> held_keys;     // nedtryckta tangenter och cuerna de startade
    std::time_t clock_checked = 0;
    const char* focus_field = nullptr;   // fältet i inspektören som en tangent vill skriva i
    bool ask_convert = true;             // fråga när filmer läggs till. Hör till datorn.
    bool convert_window = false;
    uint64_t show_serial = 1;            // ny siffra för varje visning som öppnas
    bool confirm_convert_quit = false;   // fråga innan en pågående konvertering avbryts
    int control_port = 0;                // --control-port: egen port i tester, inget sparas

    uint32_t selected = 0;               // cuen som visas i inspektören
    std::vector<std::string> undo, redo; // ögonblicksbilder av arbetsfilen (JSON)
    std::string undo_pending;            // läge innan en pågående ändring (t.ex. ett reglage som dras)
    bool perf_open = false;
    bool outputs_window = false;
    bool mapping_window = false;
    int mapping_output = -1;             // den virtuella utgången i mappningsfönstret
    bool settings_window = false;
    bool about_window = false;
    bool quit_requested = false;
    bool running = true;
    bool confirm_discard = false;        // fråga innan osparat arbete kastas
    enum class AfterDiscard { None, New, Open, Quit } after_discard = AfterDiscard::None;
    std::string status;                  // kort meddelande i statusraden
    double status_time = -100;
    double last_panic = -100;
    std::string gl_renderer, gl_version;

    bool init(int argc, char** argv);
    void run();
    void shutdown();

    // Åtgärder som både menyer, kortkommandon och knappar använder
    void new_workspace();
    void open_workspace(const std::string& path);
    bool save_workspace(bool save_as);
    void add_cue(show::CueType type);
    void add_files(const std::vector<std::string>& files);
    void open_paths(const std::vector<std::string>& paths); // släppta filer: en arbetsfil öppnas, media läggs till
    void take_converted();               // låt cuerna spela de filer som blivit klara
    void save_convert_settings();
    void delete_selected();
    void duplicate_selected();
    void group_selected();
    void move_selected(int delta);
    void panic();
    void stop_selected();
    void pause_selected();
    bool cue_key(const SDL_KeyboardEvent& e);   // true = tangenten startade en cue, eller valdes till en
    void update_midi();
    void update_clock();
    void checkpoint();                   // spara ett ångra-steg före en ändring
    void begin_edit();                   // början på en ändring som pågår över flera bildrutor
    void end_edit();
    void do_undo();
    void do_redo();
    void set_status(const std::string& s);
    void update_title();
    double now() const;

    // Självtest (--selftest): kör en visning utan användare och skriver mätvärden.
    std::string selftest_workspace;
    double selftest_seconds = 0;
    std::string selftest_shot;
    int selftest_result = 0;
    uint64_t selftest_frames = 0;
};
