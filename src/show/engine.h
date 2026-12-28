#pragma once
// Uppspelningsmotorn: GO, väntetider, fortsätt automatiskt, grupper, fades och stopp.
// Allt räknas mot mixerns klocka, så att ljud och bild från olika cuer håller ihop.
#include "show/workspace.h"
#include "audio/mixer.h"
#include "io/ndi.h"
#include "media/audio_source.h"
#include "media/video_source.h"
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace show {

enum class RunState { PreWait, Running, Paused, Done };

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
    int64_t order = 0;                    // ordningen inom lagret, högre ligger överst

    // Övergången: den nya cuen tonar in över crossfade sekunder, och de som ersätts slutar när den är klar.
    double crossfade = 0;                 // >0: den här tonar in över andra
    double mix = 1;                       // hur långt bildens övergång har kommit, 0..1
    uint64_t leaving_to = 0;              // instansen som ersätter den här, 0 = ingen
    bool replaced = false;                // grupp: något i den har ersatts utifrån
    double duck_db = 0, duck_rate = 0;    // sänkning av ljudet just nu, och dB per sekund

    uint64_t parent_group = 0;            // grupp-instansen som startade den, 0 = ingen

    // Media
    std::shared_ptr<media::VideoSource> video;
    std::shared_ptr<media::AudioSource> audio_src;
    std::shared_ptr<io::NdiSource> ndi;
    audio::VoicePtr voice;
    media::FramePtr pending_frame;        // ny bild som väntar på att laddas upp
    bool picture_changed = false;          // text/bild ska ritas om
    bool media_ended = false;

    // Värden som fades ändrar
    double level_db = 0;
    double opacity = 1;
    double seen_level = 0, seen_opacity = 1; // cuens egna värden senast. Ändras de medan den spelar eller är pausad gäller det direkt
    double out_opacity = 1;               // det som ritas just nu (efter intoning och uttoning)
    double out_gain = 1;                  // det som mixas just nu

    // Fade-cue som körs: startvärden
    struct FadeTarget { uint64_t serial; double from_db, from_opacity; };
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

    explicit Prepared(const Cue& c)
        : file(c.file), in(c.in), out(c.out), loops(c.loops), track(c.audio_track), ndi_source(c.ndi_source), ndi_premultiplied(c.ndi_premultiplied) {}
    bool matches(const Cue& c) const {
        return file == c.file && in == c.in && out == c.out && loops == c.loops && track == c.audio_track &&
               ndi_source == c.ndi_source && ndi_premultiplied == c.ndi_premultiplied;
    }
};

class Engine {
public:
    Engine(Workspace& ws, audio::Mixer& mixer);
    ~Engine();

    void go();                            // starta cuen vid spelhuvudet och flytta fram
    void start(const CuePtr& c);          // starta en viss cue (utan att flytta spelhuvudet)
    void stop(const CuePtr& c, double fade = 0);
    void stop_all(double fade);
    void pause_all();
    void resume_all();
    void toggle_pause(const InstancePtr& i);
    void stop_instance(const InstancePtr& i, double fade = 0);
    bool stop_cue(uint32_t id);           // tona ut en cue som Stoppa allt gör, andra gången direkt. false = den spelar inte
    void release(const CuePtr& c);        // tangenten eller noten som startade cuen släpptes
    void update();                        // varje bildruta

    uint32_t playhead = 0;                // cue-id för nästa GO
    void set_playhead(uint32_t id);
    void move_playhead(int delta);
    const std::vector<InstancePtr>& instances() const { return running_; }
    bool is_running(uint32_t cue_id) const;
    double progress(uint32_t cue_id) const; // 0..1 för den senaste instansen, -1 = spelar inte
    double now() const;
    std::string last_error;
    double last_error_time = -100;
    double min_go_interval = 0.2;         // skydd mot dubbeltryck på GO
    void rebind();                        // arbetsfilen har lästs om (ångra): peka på de nya cuerna
    void forget_prepared();               // filer har ändrats: ladda om
    void prepare_around_playhead();

private:
    void trigger(const CuePtr& c, const Instance* parent, uint64_t together);
    bool second_trigger(const CuePtr& c); // true = det räckte så, starta inte
    InstancePtr by_serial(uint64_t serial) const;
    double crossfade_x(const Instance& i, double now) const;   // 0..1
    double leave_gain(const Instance& i, double now) const;
    void replace_others(const InstancePtr& i);
    void stop_others(const InstancePtr& i);
    void update_ducking(double now);
    void begin_action(const InstancePtr& i);
    void finish(const InstancePtr& i, bool natural);
    void schedule(const CuePtr& c, double at, uint64_t together);
    void continue_after(const InstancePtr& i);
    CuePtr next_in_list(const CuePtr& c) const;
    std::shared_ptr<Prepared> take_prepared(const Cue& c);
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
    double last_go_ = -100;
    struct Scheduled { double at; CuePtr cue; uint64_t together; };
    std::vector<Scheduled> scheduled_;     // fortsätt automatiskt med efterväntan
};

}
