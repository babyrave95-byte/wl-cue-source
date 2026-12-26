#pragma once
// Visningens innehåll: cuer och utgångar. Inget här vet om grafik eller ljudkort, så modellen går att testa fristående.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace show {

enum class CueType { Group, Audio, Video, Image, Text, Fade, Stop, Wait, Memo, Ndi };
enum class Continue { None, AutoContinue, AutoFollow };
enum class Fit { Fit, Fill, Stretch, Native };
enum class Curve { Linear, SCurve, Exponential };
enum class StopMode { Target, All };
enum class KeyOut { Off, External, Internal };   // DeckLink: bara bild, key + fill på två utgångar, eller kortets egen keyer

const char* type_name(CueType t);
const char* continue_name(Continue c);
bool is_visual(CueType t);
bool has_audio(CueType t);
bool has_target(CueType t);

struct Cue {
    uint32_t id = 0;                     // fast id, ändras aldrig (fade- och stopp-cuer pekar hit)
    CueType type = CueType::Memo;
    std::string number;
    std::string name;
    std::string notes;
    float color[3] = {0, 0, 0};          // 0,0,0 = ingen färgmarkering
    bool armed = true;                   // avstängd cue hoppas över
    double pre_wait = 0, post_wait = 0;
    Continue cont = Continue::None;

    // Media (ljud, video, bild)
    std::string file;                    // sparas relativt arbetsfilen när det går
    double in = 0, out = 0;              // out 0 = till slutet
    int loops = 1;                       // 0 = oändligt
    int audio_track = 0;                 // 0 = alla spår
    bool hold_last_frame = false;        // video: stanna på sista bilden tills cuen stoppas
    double level_db = 0;                 // ljudnivå
    double pan = 0;                      // -1..1
    double fade_in = 0;                  // inbyggd intoning vid start (ljud och opacitet)

    // NDI in
    std::string ndi_source;              // "DATOR (Källa)"
    bool ndi_premultiplied = false;      // sändaren har redan multiplicerat färgen med alfa

    // Bild (video, bild, text, NDI)
    int output = 0;                      // index i Workspace::outputs
    int layer = 1;                       // högre ligger överst
    double opacity = 1.0;
    Fit fit = Fit::Fit;
    double scale = 1.0;                  // gånger, efter passningen
    double pos_x = 0, pos_y = 0;         // bildpunkter från mitten
    double rotation = 0;                 // grader
    double duration = 0;                 // bild/text/NDI: 0 = tills den stoppas

    // Text
    std::string text = "Text";
    std::string font;                    // tom = systemets typsnitt
    double font_size = 120;
    float text_color[4] = {1, 1, 1, 1};
    float text_background[4] = {0, 0, 0, 0};
    int text_align = 1;

    // Fade, stopp
    uint32_t target = 0;                 // cue-id, 0 = ingen
    double fade_time = 3.0;
    Curve curve = Curve::SCurve;
    bool fade_level = true;
    double target_level_db = -60;        // -60 dB och lägre räknas som tyst
    bool fade_opacity = true;
    double target_opacity = 0.0;
    bool stop_when_done = true;          // stoppa målet när fadningen är klar
    StopMode stop_mode = StopMode::Target;

    // Vänta
    double wait_time = 5.0;

    // Grupp
    std::vector<std::shared_ptr<Cue>> children;
    bool expanded = true;
};
using CuePtr = std::shared_ptr<Cue>;

struct Output {
    std::string name = "Output 1";
    int display = 1;                     // skärm-index (0 = huvudskärmen, där kontrollfönstret ligger, -1 = ingen skärm)
    int width = 1920, height = 1080;     // utgångens upplösning (bildytan som cuer placeras på)
    bool fullscreen = true;              // annars ett vanligt fönster
    bool enabled = true;
    bool test_pattern = false;
    float background[3] = {0, 0, 0};
    bool transparent = false;            // ingen bakgrund: tomma ytor är genomskinliga (för key/fill och NDI med alfa)
    bool send_audio = true;              // skicka med ljudmixen till NDI och DeckLink

    bool ndi = false;
    std::string ndi_name = "WL Cue";
    std::string ndi_rate = "50";         // en av frame_rates()
    bool ndi_straight = true;            // rak alfa, annars förmultiplicerad

    std::string decklink;                // kortets namn, tom = av
    std::string decklink_mode = "Hp50";  // DeckLinks namn på formatet
    KeyOut key = KeyOut::Off;
    bool key_straight = false;

    bool has_alpha() const { return transparent || (!decklink.empty() && key != KeyOut::Off); }
};

struct FrameRate { const char* name; int n, d; };
const std::vector<FrameRate>& frame_rates();
FrameRate frame_rate(const std::string& name);  // okänt namn = 50


struct Settings {
    std::string audio_device;            // tom = standard
    double master_db = 0;
    double panic_fade = 1.0;             // Stoppa allt tonar ut så här länge (sekunder). Två tryck = direkt.
    bool vsync = true;
    bool show_perf = false;
};

double db_to_gain(double db);
double gain_to_db(double gain);
double apply_curve(Curve c, double x);   // 0..1 -> 0..1

}
