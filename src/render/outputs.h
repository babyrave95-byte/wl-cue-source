#pragma once
// Utgångarna: en bildyta per utgång (ritas i ett bildmål på grafikkortet) som visas i ett fönster på en skärm
// och/eller skickas till NDI och DeckLink.
#include "io/video_sink.h"
#include "render/copy_pool.h"
#include "render/delay_line.h"
#include "render/gpu.h"
#include "render/window_present.h"
#include "show/engine.h"
#include <map>
#include <string>
#include <vector>

namespace render {

struct DisplayInfo { int index; std::string name; int x, y, w, h; float refresh; };
std::vector<DisplayInfo> displays();

class Outputs {
public:
    bool init(SDL_GLContext ctx);
    void shutdown();
    // Ritar alla utgångar i sina bildmål. Laddar först upp nya bilder från spelande cuer.
    void render(show::Workspace& ws, show::Engine& engine);
    // Visar bildmålen i sina fönster. Öppnar och stänger fönster efter inställningarna.
    void present(show::Workspace& ws, bool vsync);
    // Skickar bildmålen till NDI och DeckLink, när utgångarna är live. Startar och stoppar dem efter inställningarna.
    // DeckLink-korten går hela tiden: är utgångarna inte live får de en tom bild, så att signalen aldrig startar om.
    void send(show::Workspace& ws, audio::Mixer& mixer);
    // Finns inget fönster att vänta på styr DeckLink (annars NDI) takten: väntar tills nästa bild behövs.
    bool paced() const;
    void pace();
    enum Kind { NDI, DECKLINK, KINDS };
    const io::VideoSink* sink(size_t output, Kind kind) const;
    void set_live(bool live);            // false = bara förhandsvisning i kontrollfönstret
    bool live() const { return live_; }
    GLuint preview(size_t output) const;
    int preview_w(size_t output) const;
    int preview_h(size_t output) const;
    // En liten bild ur ett klipp, till inspektören. f = ny bild, nullptr = den förra. 0 = ingen än.
    // Hastighetsprov: skickar och avkodar bilden n gånger och ritar den i ett 4K-mål. Svarar med tiden i ms. n = 0 städar.
    double speed_test(const media::FramePtr& f, int n);
    GLuint still(const media::VideoFrame* f, int w, int h);
    void clear_still();
    void close_windows();
    bool read_pixels(size_t output, std::vector<uint8_t>& rgba, int& w, int& h);
    bool owns_window(Uint32 window_id) const;
    void on_window_closed(Uint32 window_id);

    // Prestanda
    double output_fps(size_t output) const;
    uint64_t uploaded_bytes() const { return uploaded_; }
    int open_windows() const;
    double gpu_ms() const { return gpu_ms_; }  // grafikkortets tid för utgångarna, senaste bildrutan
    int layers_drawn() const { return drawn_; } // lager som ritades i senaste bildrutan

    Painter painter;

private:
    struct Win {
        SDL_Window* window = nullptr;
        std::unique_ptr<WindowPresenter> presenter;
        int display = -1, w = 0, h = 0;
        bool fullscreen = false;
        uint64_t frames = 0, last_frames = 0;
        double fps = 0;
        Uint64 last_tick = 0;
    };
    void close_window(Win& w);
    struct Layer { Picture pic; uint32_t text_hash = 0; uint64_t serial = 0; bool seen = false; };
    // Bilden läses tillbaka från grafikkortet i bakgrunden: tre buffertar i tur och ordning, hämtade när de är klara.
    struct Readback {
        Painter::Target target;
        struct Slot { GLuint buf = 0; GLsizeiptr cap = 0; GLsync fence = nullptr; int w = 0, h = 0; bool alpha = false; };
        Slot slots[3];
        unsigned head = 0, count = 0;    // äldsta väntande, antal väntande
        std::vector<std::shared_ptr<io::SinkFrame>> pool;
    };
    struct SinkSlot {
        std::unique_ptr<io::VideoSink> sink;
        std::shared_ptr<audio::AudioTap> tap;
        bool tapped = false;             // mixern skriver i 'tap'
        double tap_delay = 0;            // sekunder, utan utgångens egen fördröjning
        std::string config, wanted;      // det som körs, och det som är inställt
        Uint64 wanted_since = 0;
        Readback rb;
        std::shared_ptr<io::SinkFrame> blank;   // tom bild, medan utgångarna inte är live
    };
    void send_blank(SinkSlot& s, const show::Output& out);
    struct Fetched { Readback* rb; Readback::Slot* slot; std::shared_ptr<io::SinkFrame> frame; io::VideoSink* sink; };
    void fetch(Readback& rb, io::VideoSink* sink, bool make_room, std::vector<Fetched>& out);
    void read_back(SinkSlot& s, const Painter::Target& src, bool alpha, bool straight);
    void close_sink(SinkSlot& s);
    void close_sinks();
    const io::VideoSink* clock() const;
    std::vector<std::unique_ptr<SinkSlot[]>> sinks_;   // [utgång][Kind]
    audio::Mixer* mixer_ = nullptr;
    uint64_t pace_seen_ = 0;
    std::vector<Painter::Target> targets_;
    // Utgångar med fördröjning: de senaste bilderna, och vilken av dem som skickas ut.
    struct Delayed { DelayLine line; std::vector<Painter::Target> slots; int shown = -1; int w = 0, h = 0; };
    std::vector<Delayed> delayed_;
    void delay(show::Workspace& ws);
    void free_delayed(Delayed& d);
    const Painter::Target& sent(size_t o) const;   // bilden som går till skärm, NDI och DeckLink
    std::vector<Painter::Target> mix_;   // per utgång: ett lager som är mitt i en övergång
    std::vector<Win> wins_;
    std::map<uint64_t, Layer> layers_;   // per spelande instans
    // Stillbilder som snart ska visas skickas till grafikkortet i förväg, lite per bildruta.
    std::vector<Picture> speed_;
    Painter::Target speed_target_;
    struct Coming { media::FramePtr frame; Picture pic; bool ready = false, wanted = false; };
    std::vector<Coming> coming_;
    void feed_coming(const show::Engine& engine);
    Picture still_;
    Painter::Target still_target_;
    SDL_GLContext ctx_ = nullptr;
    bool live_ = true;
    uint64_t uploaded_ = 0;
    GLuint query_[2] = {0, 0};
    int query_turn_ = 0;
    bool query_ok_ = false;
    double gpu_ms_ = 0;
    int drawn_ = 0;
    std::vector<UploadCopy> copies_;
    CopyPool copy_pool_;
};

}
