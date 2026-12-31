#pragma once
// Visningens innehåll: cuer och utgångar. Inget här vet om grafik eller ljudkort, så modellen går att testa fristående.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace show {

enum class CueType { Group, Audio, Video, Image, Text, Fade, Stop, Wait, Memo, Ndi, List };   // List = en hel cuelista, bara överst i arbetsfilen
enum class Continue { None, AutoContinue, AutoFollow };
enum class Fit { Fit, Fill, Stretch, Native };
enum class Curve { Linear, SCurve, Exponential };
enum class StopMode { Target, All };
// Vad GO på en grupp gör. Namnen följer QLab 5.
enum class GroupMode {
    Together,                            // allt inuti samtidigt (Timeline)
    Playlist,                            // en i taget, med egen övergång och slinga
    FirstEnter,                          // första cuen startar, och standby går in i gruppen
    FirstNext,                           // första cuen startar, och standby går förbi gruppen
    Random,                              // en slumpvis vald cue startar, och standby går förbi gruppen
    Slideshow                            // som en spellista med bara bilderna och filmerna, anpassade till utgången och i rörelse
};
enum class SlideFit { Auto, Whole, Fill };                    // Auto = fyll när nästan inget försvinner, annars hela bilden
// Vad som händer med det som redan spelar när cuen startar. Bild: samma utgång och lager. Ljud: andra ljud-cuer.
enum class Join { Default, Crossfade, Above, Below };         // Default = visningens inställning
enum class SecondTrigger { StartAgain, Nothing, Stop, StopNow, Restart };   // cuen startas medan den redan spelar
enum class Others { None, List, All };                        // cuer som stoppas när den här startar
enum class MidiType { NoteOn, Control, Program };
enum class KeyOut { Off, External, Internal };   // DeckLink: bara bild, key + fill på två utgångar, eller kortets egen keyer

const char* type_name(CueType t);
const char* continue_name(Continue c);
bool is_visual(CueType t);
bool has_audio(CueType t);
bool has_target(CueType t);
struct Cue;
bool uses_target(const Cue& c);          // fade, stopp av ett mål, och vänta på ett mål

struct MidiMessage { MidiType type = MidiType::NoteOn; int channel = 1, number = 0, value = 0; };
struct MidiTrigger {
    bool on = false;
    MidiType type = MidiType::NoteOn;
    int channel = 0;                     // 1..16, 0 = alla
    int number = 60;
    int value = -1;                      // -1 = vilket värde som helst (Control: när det når 64)
};

struct Cue {
    uint32_t id = 0;                     // fast id, ändras aldrig (fade- och stopp-cuer pekar hit)
    CueType type = CueType::Memo;
    std::string number;
    std::string name;
    std::string notes;
    float color[3] = {0, 0, 0};          // 0,0,0 = ingen färgmarkering
    bool armed = true;                   // avstängd cue hoppas över
    double pre_wait = 0, post_wait = 0;  // efterväntan under noll (bara auto-follow): nästa startar så långt innan den här är slut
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
    double sound_in = 0, sound_out = 0;  // toning av bara ljudet i början och i slutet av klippet. Ljud-cuer har sin intoning i fade_in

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

    // Övergång från det som redan spelar
    Join join = Join::Default;
    double crossfade_time = 0;           // 0 = visningens tid

    // Triggers: det som startar cuen utom GO, och vad starten gör med annat
    std::string hotkey;                  // "Ctrl+F5", tom = ingen
    MidiTrigger midi;
    bool clock_on = false;
    int clock_time = 20 * 3600;          // sekunder efter midnatt
    int clock_days = 127;                // bit 0 = måndag
    SecondTrigger second = SecondTrigger::StartAgain;
    bool second_on_release = false;      // att släppa tangenten eller noten räknas som en andra start
    Others stop_others = Others::None;
    double stop_others_time = 1.0;
    bool duck = false;                   // sänk ljudet i andra cuer medan den här spelar
    double duck_db = -12;
    double duck_time = 0.5;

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
    bool fade_advanced = false;          // visa och använd även de här:
    bool fade_pan = false, fade_scale = false, fade_position = false, fade_rotation = false;
    double target_pan = 0, target_scale = 1, target_x = 0, target_y = 0, target_rotation = 0;
    StopMode stop_mode = StopMode::Target;

    // Vänta
    double wait_time = 5.0;
    bool wait_for_target = false;        // vänta tills målet (en cue, grupp eller lista) har spelat klart

    // Grupp
    std::vector<std::shared_ptr<Cue>> children;
    bool expanded = true;
    GroupMode group_mode = GroupMode::Together;   // nya grupper får FirstEnter. Filer utan inställningen spelar allt samtidigt, som förut
    bool playlist_loop = false;
    double playlist_fade = 1.0;          // övergången mellan cuerna i en spellista
    double playlist_still = 5.0;         // så länge visas en bild, text eller NDI utan egen längd
    bool slide_random = false;           // bildspel: ny slumpad ordning varje varv
    bool slide_pairs = true;             // två stående bilder bredvid varandra (eller två liggande ovanpå varandra på en stående utgång)
    double slide_zoom = 0.1;             // så mycket växer eller krymper bilden medan den visas, 0 = står still
    SlideFit slide_fit = SlideFit::Auto;
    bool runs_itself() const { return type == CueType::Group && (group_mode == GroupMode::Playlist || group_mode == GroupMode::Slideshow); }
};
using CuePtr = std::shared_ptr<Cue>;

// En del av en virtuell utgång, och var den hamnar på en riktig utgång.
struct Region {
    int output = 0;                      // index i Workspace::outputs, aldrig en virtuell utgång
    bool enabled = true;
    int x = 0, y = 0, w = 1920, h = 1080;                     // delen av den virtuella utgången, i dess bildpunkter
    double corner[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};   // bildens hörn på skärmen: övre vänster, övre höger, nedre höger, nedre vänster. 1 = hela skärmen
    int blend[4] = {0, 0, 0, 0};         // mjuk kant: vänster, överkant, höger, nederkant, i den virtuella utgångens bildpunkter
    double gamma = 2.2;                  // projektorns, för den mjuka kanten
    double brightness = 1.0;
};

struct Output {
    std::string name = "Output 1";
    int display = 1;                     // skärm-index (0 = huvudskärmen, där kontrollfönstret ligger, -1 = ingen skärm)
    int width = 1920, height = 1080;     // utgångens upplösning (bildytan som cuer placeras på)
    bool fullscreen = true;              // annars ett vanligt fönster
    bool enabled = true;
    bool test_pattern = false;
    float background[3] = {0, 0, 0};
    bool transparent = false;            // ingen bakgrund: tomma ytor är genomskinliga (för key/fill och NDI med alfa)
    bool stage = false;                  // virtuell utgång: visas genom sina områden på andra utgångar
    std::vector<Region> regions;
    double delay_ms = 0;                 // bilden visas så här mycket senare, för att skärmar med olika fördröjning ska gå lika
    static constexpr double MAX_DELAY_MS = 500;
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
    bool crossfade = true;               // nästa cue tonar över från det som spelar i samma lager
    double crossfade_time = 1.0;
    bool crossfade_stops = true;         // övergången tonar även ut allt annat som spelar i samma lista
    double panic_fade = 1.0;             // Stoppa allt tonar ut så här länge (sekunder). Två tryck = direkt.
    bool vsync = true;
    bool show_perf = false;
};

// De nio färgerna att märka cuer med.
struct CueColor { const char* name; float rgb[3]; };
const std::vector<CueColor>& cue_colors();

// Typsnitt som finns på både Windows och Mac. I cuen sparas "preset:<namn>", så att visningen fungerar på båda.
struct FontPreset { const char* name; const char* windows; const char* mac; };
const std::vector<FontPreset>& font_presets();
extern const char* const FONT_PRESET;    // "preset:"

bool has_triggers(const Cue& c);
// previous = förra värdet från samma kontroll (Control), så att en ratt inte startar cuen om och om igen.
bool midi_matches(const MidiTrigger& t, const MidiMessage& m, int previous);
bool clock_matches(const Cue& c, int seconds_of_day, int weekday);   // weekday 0 = måndag
std::string clock_text(int seconds_of_day);                          // "20:00:00"
bool clock_from_text(const std::string& s, int& seconds_of_day);     // "20:00" eller "20:00:00"
std::string midi_text(const MidiTrigger& t);

double db_to_gain(double db);
bool same_file(const std::string& a, const std::string& b);   // samma sökväg, även om den är skriven på olika sätt (/ och \ på Windows)
double gain_to_db(double gain);
double apply_curve(Curve c, double x);   // 0..1 -> 0..1

}
