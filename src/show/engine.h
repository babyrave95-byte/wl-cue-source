#pragma once
// Uppspelningsmotorn: GO, väntetider, fortsätt automatiskt, grupper, fades och stopp.
// Allt räknas mot mixerns klocka, så att ljud och bild från olika cuer håller ihop.
#include "show/workspace.h"
#include "audio/mixer.h"
#include "io/ndi.h"
#include "media/audio_source.h"
#include "media/video_source.h"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace show {

enum class RunState { PreWait, Running, Paused, Done };

// Det som en fade-cue kan ändra på en cue som spelar.
struct Values {
    double level_db = 0, opacity = 1, pan = 0, scale = 1, pos_x = 0, pos_y = 0, rotation = 0;
    static Values of(const Cue& c) { return {c.level_db, c.opacity, c.pan, c.scale, c.pos_x, c.pos_y, c.rotation}; }
};

// En cue som spelar just nu. Samma cue kan spela flera gånger samtidigt.
struct Instance {
    uint64_t serial = 0;
    CuePtr cue;
    RunState state = RunState::PreWait;
    double triggered = 0;                 // klocktid då GO gavs
    double action_start = 0;              // klocktid då själva handlingen började
    double paused_at = 0, paused_total = 0;
    bool follow_fired = false;            // nästa cue har startats av den här
    uint64_t root = 0;                    // översta gruppens serienummer, annars det egna
    uint64_t together = 0;                // samma siffra = startade av samma GO utan väntetid, så de ersätter inte varandra
    uint64_t chain = 0;                   // samma siffra = startade av samma GO genom auto-continue, även med väntetid
    bool chains = true;                   // cuens "fortsätt" gäller. I grupper som spelar allt samtidigt, och i spellistor, gör den inte det
    double overlap = 0;                   // >0: startade så långt innan den förra tog slut
    uint64_t follows = 0;                 // i en spellista: cuen som den här tar över efter
    double still = 0;                     // i en spellista: så länge visas en bild utan egen längd
    // I ett bildspel. Värdena följer gruppens, så att en ändring syns direkt.
    bool slideshow = false;
    uint64_t slide = 0;                   // samma siffra = visas bredvid varandra: den förstas serienummer
    int slot = 0;                         // 1 = den andra av två
    double mate = 0;                      // den andra bildens bredd genom höjd, 0 = ensam
    double slide_zoom = 0;
    SlideFit slide_fit = SlideFit::Auto;
    bool failed = false;                  // gick inte att starta
    int64_t order = 0;                    // ordningen inom lagret, högre ligger överst

    // Övergången: den nya cuen tonar in över crossfade sekunder, och de som ersätts slutar när den är klar.
    double crossfade = 0;                 // >0: den här tonar in över andra
    double began = 0;                     // cuen startades så långt in i klippet
    double mix = 1;                       // hur långt bildens övergång har kommit, 0..1
    uint64_t leaving_to = 0;              // instansen som ersätter den här, 0 = ingen
    bool replaced = false;                // grupp: något i den har ersatts utifrån
    double duck_db = 0, duck_rate = 0;    // sänkning av ljudet just nu, och dB per sekund

    uint64_t parent_group = 0;            // grupp-instansen som startade den, 0 = ingen

    // Grupp
    uint64_t current = 0;                 // spellista: cuen som spelar nu
    uint32_t last_child = 0;              // den senast startade cuen i gruppen
    bool child_ended = false;             // spellista: cuen spelade klart av sig själv
    bool gave_up = false;                 // spellista: ingen cue gick att starta
    bool arriving = false;                // efter ett övertagande: ljudet eller bilden läses in
    double try_after = 0;                 // följare: filen fanns inte än, försök igen då
    int jumps = 0;                        // så många gånger den har spolats
    std::vector<uint32_t> deck;           // bildspel i slumpad ordning: det som är kvar av varvet
    bool dealt = false;                   // det första varvet är blandat
    bool fresh = false;                   // varvet är blandat i förväg, och inget ur det har visats

    // Media
    std::shared_ptr<media::VideoSource> video;
    std::shared_ptr<media::AudioSource> audio_src;
    std::shared_ptr<io::NdiSource> ndi;
    audio::VoicePtr voice;
    media::FramePtr pending_frame;        // ny bild som väntar på att laddas upp
    bool picture_changed = false;          // text/bild ska ritas om
    bool media_ended = false;
    bool show_paused = false;             // pausad och flyttad: bilden på den nya platsen ska fram

    // Värden som fades ändrar
    Values live;
    Values seen;                          // cuens egna värden senast. Ändras de medan den spelar eller är pausad gäller det direkt
    double out_opacity = 1;               // det som ritas just nu (efter intoning och uttoning)
    double out_gain = 1;                  // det som mixas just nu

    // Fade-cue som körs: startvärden
    struct FadeTarget { uint64_t serial; Values from; };
    std::vector<FadeTarget> fades;
    double stop_fade = 0;                 // >0: tonar ut och stoppar (stopp-cue med tid)
    double stop_fade_start = 0, stop_from_db = 0, stop_from_opacity = 0;

    double elapsed(double now) const;     // tid sedan handlingen började, utan pauser
    double action_length() const;         // sekunder, -1 = tills den stoppas
};
using InstancePtr = std::shared_ptr<Instance>;

// Media som laddats i förväg för cuer nära spelhuvudet, så att GO startar direkt.
struct Prepared {
    std::string file;
    double in = 0, out = 0;
    int loops = 1, track = 0;
    std::string ndi_source;
    bool ndi_premultiplied = false;
    std::shared_ptr<media::VideoSource> video;
    std::shared_ptr<media::AudioSource> audio;
    std::shared_ptr<io::NdiSource> ndi;   // redan uppkopplad, så att bilden finns direkt vid GO
    std::string error;
    std::atomic<bool> done{false};        // laddas i en egen tråd
    double from = 0;                      // börjar så långt in i cuen
    bool sound = true;                    // följare spelar bara bilden
    double asked = 0;                     // följare: när inläsningen mitt i en film började

    explicit Prepared(const Cue& c)
        : file(c.file), in(c.in), out(c.out), loops(c.loops), track(c.audio_track), ndi_source(c.ndi_source), ndi_premultiplied(c.ndi_premultiplied) {}
    bool matches(const Cue& c) const {
        return file == c.file && in == c.in && out == c.out && loops == c.loops && track == c.audio_track &&
               ndi_source == c.ndi_source && ndi_premultiplied == c.ndi_premultiplied;
    }
};

// Allt som en annan dator behöver för att visa samma sak: vad som spelar, sedan när och med vilka värden just nu.
// Hela läget skickas varje gång det ändras, så att en dator som kommer in mitt i, eller missar något, är ikapp direkt.
struct EngineState {
    struct Item {
        uint64_t serial = 0, root = 0, parent = 0, leaving_to = 0, slide = 0;
        uint32_t cue = 0, last_child = 0;
        RunState state = RunState::PreWait;
        double triggered = 0, action_start = 0, paused_at = 0, paused_total = 0, crossfade = 0, still = 0, mix = 1, opacity = 1, mate = 0, zoom = 0;
        double seeking = -1;             // platsen som läses in efter en spolning, så att alla kan läsa in den samtidigt
        int64_t order = 0;
        int slot = 0, fit = 0, jumps = 0;
        bool slideshow = false, chains = true, follow_fired = false;
        Values live;
        std::vector<uint32_t> deck;
        // Behövs bara av en reservdator som tar över mitt i
        uint64_t together = 0, chain = 0, follows = 0, current = 0;
        double overlap = 0, stop_fade = 0, stop_fade_start = 0, stop_from_db = 0, stop_from_opacity = 0, duck_db = 0;
        bool child_ended = false, replaced = false, media_ended = false;
        std::vector<std::pair<uint64_t, Values>> fades;
    };
    struct Next { double at = 0, overlap = 0; uint32_t cue = 0; uint64_t together = 0, chain = 0, follows = 0, beside = 0, parent = 0; };
    std::vector<Next> scheduled;
    uint64_t serial = 1;
    std::vector<Item> items;
    uint32_t playhead = 0, list = 0;
    std::vector<std::pair<uint32_t, uint32_t>> standby;              // lista och cue
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> dealt;   // bildspel som är blandade men inte startade
};

class Engine {
public:
    // Den här datorn följer en annan. 'clock' är den andras klocka. Tom = sluta följa. 'mine' = syns cuen på den här datorns utgångar?
    // 'keep' = det som spelar här fortsätter, för den andra har tagit över just det.
    void follow(std::function<double()> clock, std::function<bool(const Cue&)> mine, bool keep = false);
    void let_go(const std::string& file); // stäng en film som bara är förberedd, så att den går att byta ut (Windows)
    void shift_times(double by);          // flytta allt som spelar till en klocka som ligger så mycket före
    double take_over();                   // sluta följa och kör vidare själv därifrån. Ger den andras klocka minus den egna
    bool following() const { return bool(clock_); }
    // Den som följer kan få styra: då går GO, stopp och annat hit i stället, och huvuddatorn gör det.
    struct Order { std::string what; std::vector<uint32_t> cues; uint64_t serial = 0; double value = 0; };
    std::function<void(const Order&)> remote;
    void obey(const Order& o);            // huvuddatorn: gör det som en extra dator bad om
    EngineState state() const;
    void mirror(EngineState s);           // det senaste läget från den andra
    Engine(Workspace& ws, audio::Mixer& mixer);
    ~Engine();

    void go();                            // starta cuen vid spelhuvudet och flytta fram
    void start(const CuePtr& c);          // starta en viss cue (utan att flytta spelhuvudet)
    void start(const std::vector<CuePtr>& cues);   // flera på en gång: de ersätter inte varandra
    void stop(const CuePtr& c, double fade = 0);
    void stop_all(double fade);
    void pause_all();
    void resume_all();
    void toggle_pause(const InstancePtr& i);
    // Flytta uppspelningen till 'to' sekunder in i cuen. Den nya platsen läses in i en egen tråd, och det gamla spelar tills den är klar.
    void seek(const InstancePtr& i, double to);
    double seeking(const Instance& i) const;     // platsen som är på väg, -1 = ingen
    void start_from(const CuePtr& c, double from);   // starta en cue en bit in, utan pre-wait
    InstancePtr latest(uint32_t cue_id) const;   // den senast startade instansen som spelar eller är pausad
    void stop_instance(const InstancePtr& i, double fade = 0);
    bool stop_cue(uint32_t id);           // tona ut en cue som Stoppa allt gör, andra gången direkt. false = den spelar inte
    void release(const CuePtr& c);        // tangenten eller noten som startade cuen släpptes
    void update();                        // varje bildruta

    uint32_t playhead = 0;                // cue-id för nästa GO
    void set_playhead(uint32_t id);
    void move_playhead(int delta);
    void show_list(uint32_t id);          // byt lista. Varje lista har sin egen standby, och det som spelar fortsätter
    void forget_lists();                  // en annan visning är öppen: standby på första cuen
    bool list_playing(uint32_t id) const;
    uint32_t standby_of(uint32_t list) const;      // standby i en lista, även en som inte visas. 0 = slutet
    void go(uint32_t list);                        // GO i en lista utan att byta till den
    const std::vector<InstancePtr>& instances() const { return running_; }
    bool is_running(uint32_t cue_id) const;
    double progress(uint32_t cue_id) const; // 0..1 för den senaste instansen, -1 = spelar inte
    double now() const;
    std::string last_error;
    double last_error_time = -100;
    double min_go_interval = 0.2;         // skydd mot dubbeltryck på GO
    void rebind();                        // arbetsfilen har lästs om (ångra): peka på de nya cuerna
    std::vector<media::FramePtr> coming_stills() const;   // laddade stillbilder som inte har börjat visas
    void forget_prepared();               // filer har ändrats: ladda om
    void prepare_around_playhead();

private:
    std::function<double()> clock_;
    std::function<bool(const Cue&)> mine_;
    EngineState wanted_;
    std::map<uint64_t, std::shared_ptr<Prepared>> joining_;             // följare: laddas, och går in när platsen är inläst
    std::map<uint64_t, std::shared_ptr<Prepared>> ahead_;               // följare: platsen dit cuen snart spolas
    double lead_ = 0.5;                   // följare: så lång tid tar det att läsa in en plats mitt i en film
    void update_mirror();
    std::string held_file_;               // ska bytas ut på disken: får inte öppnas i förväg just nu
    double held_until_ = 0;
    void bring_media();                   // efter ett övertagande: ljudet, och bilder som inte visades här, går in där de ska vara
    struct Start { uint64_t together = 0, chain = 0; double overlap = 0; uint64_t follows = 0, beside = 0; };
    InstancePtr trigger(const CuePtr& c, Instance* parent, const Start& how);
    InstancePtr host_of(const CuePtr& c); // instansen av gruppen som cuen är nästa steg i, om gruppen stegas med GO
    CuePtr after(const CuePtr& c) const;  // standby när cuen har startats
    CuePtr past(const CuePtr& c) const;   // nästa cue, även utanför gruppen
    // Allt som spelar av en cue, grupp eller lista, utom 'except' och grupperna runt den.
    std::vector<InstancePtr> playing(const CuePtr& target, const Instance* except) const;
    bool holds(const Instance& group, const Instance& i) const;   // startades i av gruppen, direkt eller genom andra grupper
    void forget_scheduled(const CuePtr& target);
    double remaining(const Instance& i, double now) const;        // sekunder kvar, -1 = vet inte
    void run_playlist(const InstancePtr& i, double now);
    CuePtr next_in_playlist(const Instance& i) const;
    // Bildspel
    std::vector<CuePtr> next_slide(const Cue& group, uint32_t last, const std::vector<uint32_t>& deck) const;   // en bild, eller två som visas ihop
    static std::vector<uint32_t> shuffled(const Cue& group, const std::vector<uint32_t>& just_shown);
    void deal(Instance& i);
    double shape_of(const Cue& c) const;  // bredd genom höjd, 0 = inte känd än
    void learn_shapes(const Cue& group);
    struct Shapes { std::mutex lock; std::map<std::string, double> known; bool busy = false; std::atomic<bool> news{false}; };
    std::shared_ptr<Shapes> shapes_ = std::make_shared<Shapes>();       // delas med tråden som mäter
    std::map<uint32_t, std::vector<uint32_t>> dealt_;                   // blandat inför GO, så att de första bilderna hinner laddas
    bool second_trigger(const CuePtr& c); // true = det räckte så, starta inte
    InstancePtr by_serial(uint64_t serial) const;
    double crossfade_x(const Instance& i, double now) const;   // 0..1
    double leave_gain(const Instance& i, double now) const;
    void replace_others(const InstancePtr& i);
    void stop_others(const InstancePtr& i);
    void update_ducking(double now);
    void begin_action(const InstancePtr& i);
    void finish(const InstancePtr& i, bool natural);
    void schedule(const CuePtr& c, double at, const Start& how, uint64_t parent);
    void continue_after(const InstancePtr& i);
    CuePtr next_in_list(const CuePtr& c) const;
    std::shared_ptr<Prepared> take_prepared(const Cue& c);
    struct Jump { uint64_t serial; CuePtr cue; double to; std::shared_ptr<Prepared> media; double next = -1; };
    std::vector<Jump> jumps_;             // serial 0 = starta cuen
    void begin_jump(Jump& j);
    void run_jumps();
    void apply_levels(const InstancePtr& i, double now);
    void report(const std::string& error);

    Workspace& ws_;
    audio::Mixer& mixer_;
    std::vector<InstancePtr> running_;
    uint64_t serial_ = 1;
    int64_t top_ = 0, bottom_ = 0;        // högsta och lägsta ordning hittills
    double last_update_ = 0;
    std::map<uint32_t, std::shared_ptr<Prepared>> prepared_;
    bool paused_all_ = false;
    bool prepare_ = false;                // något startade: förbered det som kommer sedan
    std::map<uint32_t, uint32_t> playheads_;       // standby i listorna som inte visas
    std::map<uint32_t, std::set<uint32_t>> drawn_; // slumpgrupper: cuer som redan har spelat i den här omgången
    double last_go_ = -100;
    struct Scheduled { double at; CuePtr cue; Start how; uint64_t parent; };
    std::vector<Scheduled> scheduled_;     // fortsätt automatiskt med efterväntan
};

}
