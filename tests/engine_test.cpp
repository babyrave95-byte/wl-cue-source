// Test av motorn utan grafik och ljudkort: övergångar mellan cuer, lager, andra starten, och stopp av en cue.
#include "audio/mixer.h"
#include "show/engine.h"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <algorithm>
#include <thread>

#undef main      // SDL:s paket döper om main på Windows
using namespace show;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

struct Show {
    Workspace ws;
    audio::Mixer mixer;
    Engine e{ws, mixer};
    Show() { ws.settings.crossfade_time = 0.4; ws.settings.panic_fade = 0.3; ws.settings.crossfade_stops = false; e.min_go_interval = 0; }
    CuePtr add(CueType t, int layer = 1) {
        auto c = ws.make(t);
        c->layer = layer;
        ws.cues().push_back(c);
        if (!e.playhead) e.set_playhead(c->id);
        return c;
    }
    void run(double seconds) {
        for (const double end = e.now() + seconds; e.now() < end;) {
            e.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    InstancePtr of(const CuePtr& c) { for (const auto& i : e.instances()) if (i->cue == c && i->state != RunState::Done) return i; return nullptr; }
};

static std::string wav(double seconds) {
    static int n = 0;
    const auto p = std::filesystem::temp_directory_path() / ("wlcue-engine-" + std::to_string(n++) + ".wav");
    const uint32_t size = uint32_t(seconds * 48000) * 4;
    std::ofstream f(p, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f << "RIFF"; u32(36 + size); f << "WAVEfmt "; u32(16); u16(1); u16(2); u32(48000); u32(192000); u16(4); u16(16); f << "data"; u32(size);
    f << std::string(size, '\0');
    return p.u8string();
}

static std::string ppm(int w, int h) {
    static int n = 0;
    const auto p = std::filesystem::temp_directory_path() / ("wlcue-engine-" + std::to_string(n++) + ".ppm");
    std::ofstream f(p, std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n" << std::string(size_t(w * h * 3), 'x');
    return p.u8string();
}

int main() {
    {   // Nästa cue i samma lager tonar över. Andra lager rörs inte.
        Show s;
        auto back = s.add(CueType::Text, 0), a = s.add(CueType::Text), b = s.add(CueType::Text), c = s.add(CueType::Text);
        s.e.go(); s.run(0.05);
        s.e.go(); s.run(0.05);
        CHECK(s.of(a)->mix == 1 && !s.of(back)->leaving_to);     // inget att tona från: direkt
        s.e.go(); s.run(0.2);
        CHECK(s.of(a) && s.of(a)->leaving_to == s.of(b)->serial && s.of(a)->out_opacity == 1);
        CHECK(s.of(b)->mix > 0.1 && s.of(b)->mix < 0.9 && s.of(b)->order > s.of(a)->order);
        s.e.go(); s.run(0.1);                                    // mitt i övergången
        CHECK(s.of(a) && s.of(b)->leaving_to == s.of(c)->serial && s.of(c)->mix < 0.5);
        s.run(0.5);
        CHECK(!s.of(a) && !s.of(b) && s.of(c)->mix == 1 && s.of(back));
    }
    {   // Av för visningen, eller valt per cue
        Show s;
        s.ws.settings.crossfade = false;
        auto a = s.add(CueType::Text), b = s.add(CueType::Text), under = s.add(CueType::Text), x = s.add(CueType::Text);
        under->join = Join::Below;
        x->join = Join::Crossfade;
        x->crossfade_time = 0.1;
        for (int i = 0; i < 3; ++i) { s.e.go(); s.run(0.03); }
        CHECK(s.of(a) && s.of(b) && s.of(b)->mix == 1 && s.of(b)->order > s.of(a)->order && s.of(under)->order < s.of(a)->order);
        s.e.go(); s.run(0.2);
        CHECK(!s.of(a) && !s.of(b) && !s.of(under) && s.of(x));
    }
    {   // Det som startar tillsammans spelar tillsammans: grupper, och auto-continue utan väntan. En annan cue ersätter hela gruppen.
        Show s;
        auto g = s.add(CueType::Group), next = s.add(CueType::Text);
        auto g1 = s.ws.make(CueType::Text), g2 = s.ws.make(CueType::Text);
        g2->pre_wait = 0.05;
        g->group_mode = GroupMode::Together;
        g->children = {g1, g2};
        g->cont = Continue::AutoFollow;
        auto a = s.add(CueType::Text), b = s.add(CueType::Text), slide = s.add(CueType::Text);
        a->cont = b->cont = Continue::AutoContinue;
        b->post_wait = 0.2;
        s.e.set_playhead(g->id);
        s.e.go(); s.run(0.1);
        CHECK(s.of(g1) && s.of(g2) && !s.of(g1)->leaving_to);
        s.e.start(slide); s.run(0.5);
        CHECK(!s.of(g) && !s.of(g1) && !s.of(g2) && s.of(slide) && !s.of(next));   // gruppens auto-follow ska inte starta nästa
        s.e.stop_all(0); s.run(0.02);
        s.e.start(a); s.run(0.1);
        CHECK(s.of(a) && s.of(b) && !s.of(a)->leaving_to);
        s.run(0.2);
        CHECK(s.of(slide) && s.of(a)->leaving_to && s.of(b)->leaving_to);          // bildspel med väntetid tonar över
    }
    {   // Ljud mot ljud, med jämn styrka. Bilden spelar vidare.
        Show s;
        auto pic = s.add(CueType::Text), a = s.add(CueType::Audio), b = s.add(CueType::Audio), fx = s.add(CueType::Audio);
        a->file = b->file = fx->file = wav(5);
        fx->join = Join::Above;
        fx->duck = true; fx->duck_db = -20; fx->duck_time = 0.1;
        s.e.go(); s.run(0.05); s.e.go(); s.run(0.1);
        CHECK(std::abs(s.of(a)->out_gain - 1) < 1e-6);
        s.e.go(); s.run(0.25);
        const double ga = s.of(a)->out_gain, gb = s.of(b)->out_gain;
        CHECK(ga > 0.05 && ga < 0.95 && std::abs(ga * ga + gb * gb - 1) < 0.05);
        s.run(0.4);
        CHECK(!s.of(a) && std::abs(s.of(b)->out_gain - 1) < 1e-6 && s.of(pic) && !s.of(pic)->leaving_to);
        s.e.go(); s.run(0.25);
        CHECK(std::abs(gain_to_db(s.of(b)->out_gain) + 20) < 0.1 && std::abs(s.of(fx)->out_gain - 1) < 1e-6);   // sänkt under effekten
        s.e.stop(fx, 0); s.run(0.25);
        CHECK(std::abs(s.of(b)->out_gain - 1) < 1e-6);
    }
    {   // Ett fel i den nya cuen får inte ta bort den som spelar. En tid som går ut mitt i övergången ger inget hål.
        Show s;
        auto a = s.add(CueType::Text), bad = s.add(CueType::Video), b = s.add(CueType::Text);
        bad->file = "finns-inte.mov";
        a->duration = 0.25;
        s.e.go(); s.run(0.05); s.e.go(); s.run(0.05);
        CHECK(s.of(a) && !s.of(a)->leaving_to && !s.e.last_error.empty());
        s.e.go(); s.run(0.25);
        CHECK(s.of(a) && s.of(b));
        s.run(0.3);
        CHECK(!s.of(a) && s.of(b));
    }
    {   // S: bara den cuen, tonar ut, andra gången direkt
        Show s;
        auto a = s.add(CueType::Text, 1), b = s.add(CueType::Text, 2);
        s.e.go(); s.run(0.02); s.e.go(); s.run(0.02);
        CHECK(s.e.stop_cue(a->id));
        s.run(0.1);
        CHECK(s.of(a) && s.of(a)->stop_fade > 0 && s.of(b)->stop_fade == 0);
        s.e.stop_cue(a->id); s.run(0.02);
        CHECK(!s.of(a) && s.of(b) && !s.e.stop_cue(a->id));
    }
    {   // Andra starten, släppt tangent och Stop others
        Show s;
        s.ws.settings.crossfade = false;
        auto a = s.add(CueType::Text), b = s.add(CueType::Text);
        s.e.start(a); s.run(0.05);
        const auto first = s.of(a);
        a->second = SecondTrigger::Nothing; s.e.start(a); s.run(0.02);
        CHECK(s.e.instances().size() == 1 && s.of(a) == first);
        a->second = SecondTrigger::Restart; s.e.start(a); s.run(0.02);
        CHECK(s.e.instances().size() == 1 && s.of(a) != first);
        a->second = SecondTrigger::StopNow; s.e.start(a); s.run(0.02);
        CHECK(!s.of(a));
        s.e.start(a); s.run(0.02);
        s.e.release(a); CHECK(s.of(a));
        a->second_on_release = true; s.e.release(a); s.run(0.02);
        CHECK(!s.of(a));
        a->second = SecondTrigger::StartAgain; s.e.start(a); s.e.start(a); s.run(0.02);
        CHECK(s.e.instances().size() == 2);
        b->stop_others = Others::All; b->stop_others_time = 0.1;
        s.e.start(b); s.run(0.2);
        CHECK(s.e.instances().size() == 1 && s.of(b));
    }
    {   // Opacitet och nivå som ändras på cuen gäller direkt, även pausad. Efter ångra också.
        Show s;
        auto a = s.add(CueType::Text);
        s.e.go(); s.run(0.03);
        s.e.pause_all();
        a->opacity = 0.4; s.run(0.02);
        CHECK(std::abs(s.of(a)->out_opacity - 0.4) < 1e-9 && s.of(a)->state == RunState::Paused);
        std::string err;
        s.ws.from_json(s.ws.to_json(), err);
        s.e.rebind();
        s.ws.cues()[0]->opacity = 0.7; s.run(0.02);
        CHECK(std::abs(s.of(s.ws.cues()[0])->out_opacity - 0.7) < 1e-9);
    }
    {   // Övergången tar med sig allt annat i samma lista, men inte andra listor, och inte det som samma GO startade.
        Show s;
        s.ws.settings.crossfade_stops = true;
        auto back = s.add(CueType::Text, 0), title = s.add(CueType::Text, 5), a = s.add(CueType::Text), top = s.add(CueType::Text, 7);
        back->cont = Continue::AutoContinue; back->post_wait = 0.05;
        top->join = Join::Above;
        const auto other = s.ws.add_list("Other");
        auto far = s.ws.make(CueType::Text);
        other->children.push_back(far);
        s.e.start(far); s.run(0.02);
        CHECK(s.ws.list() != other);
        s.e.go(); s.run(0.6);
        CHECK(s.of(back) && s.of(title) && !s.of(title)->stop_fade);       // auto-continue med väntetid hör ihop
        s.e.go(); s.run(0.2);
        CHECK(s.of(back) && s.of(back)->stop_fade > 0 && s.of(a));
        s.run(0.4);
        CHECK(!s.of(back) && !s.of(title) && s.of(a) && s.of(far));
        s.e.go(); s.run(0.5);
        CHECK(s.of(a) && s.of(top));                                       // "play on top" rör inget
    }
    {   // Starta första cuen och gå in i gruppen
        Show s;
        auto g = s.add(CueType::Group), next = s.add(CueType::Text);
        auto a = s.ws.make(CueType::Text), off = s.ws.make(CueType::Text), b = s.ws.make(CueType::Text);
        off->armed = false;
        g->children = {off, a, b};
        g->expanded = false;
        g->cont = Continue::AutoFollow;
        b->duration = 0.3;
        CHECK(g->group_mode == GroupMode::FirstEnter);
        s.e.go(); s.run(0.05);
        CHECK(g->expanded && s.of(g) && s.of(a) && !s.of(b) && s.e.playhead == b->id);
        s.e.go(); s.run(0.1);
        CHECK(s.of(b) && s.of(a) && s.of(a)->leaving_to == s.of(b)->serial && s.e.playhead == next->id && !s.of(next));
        s.run(0.6);
        CHECK(!s.of(g) && !s.of(b) && s.of(next));                         // gruppens auto-follow efter den sista
        // Gruppen har hunnit ta slut mellan två GO
        s.e.stop_all(0); s.run(0.02);
        a->duration = 0.05;
        s.e.set_playhead(g->id); s.e.go(); s.run(0.2);
        CHECK(!s.of(g) && !s.of(next) && s.e.playhead == b->id);
        s.e.go(); s.run(0.02);
        CHECK(s.of(g) && s.of(b) && s.of(b)->parent_group == s.of(g)->serial);
        s.e.stop_cue(g->id); s.e.stop_cue(g->id); s.run(0.02);
        CHECK(s.e.instances().empty());
        s.e.set_playhead(g->id); s.e.move_playhead(1);
        CHECK(s.e.playhead == off->id);
        s.e.move_playhead(3);
        CHECK(s.e.playhead == next->id);
        g->group_mode = GroupMode::Together;
        s.e.move_playhead(-1);
        CHECK(s.e.playhead == g->id);
    }
    {   // Första cuen och förbi, och slumpvis utan upprepning
        Show s;
        auto g = s.add(CueType::Group), next = s.add(CueType::Text);
        auto a = s.ws.make(CueType::Text), b = s.ws.make(CueType::Text), c = s.ws.make(CueType::Text);
        g->children = {a, b, c};
        g->group_mode = GroupMode::FirstNext;
        s.e.go(); s.run(0.02);
        CHECK(s.of(a) && !s.of(b) && s.e.playhead == next->id);
        s.e.stop_all(0); s.run(0.02);
        g->group_mode = GroupMode::Random;
        int seen = 0;
        for (int k = 0; k < 3; ++k) {
            s.e.start(g); s.run(0.02);
            CHECK(s.e.instances().size() == 2);
            seen |= s.of(a) ? 1 : s.of(b) ? 2 : 4;
            s.e.stop_all(0); s.run(0.02);
        }
        CHECK(seen == 7);
    }
    {   // Spellista med slinga och egen övergång. En text ovanpå i samma lager får vara kvar.
        Show s;
        s.ws.settings.crossfade_stops = true;
        auto g = s.add(CueType::Group), text = s.add(CueType::Text);
        auto a = s.ws.make(CueType::Text), b = s.ws.make(CueType::Text), broken = s.ws.make(CueType::Video);
        g->children = {a, broken, b};
        g->group_mode = GroupMode::Playlist;
        g->playlist_loop = true; g->playlist_fade = 0.2; g->playlist_still = 0.5;
        text->join = Join::Above;
        s.e.go(); s.run(0.1);
        CHECK(s.of(a) && !s.of(b) && s.of(g) && s.e.playhead == text->id);
        s.e.go(); s.run(0.3);                                              // 0,4 s: mitt i övergången
        CHECK(s.of(a) && s.of(b) && s.of(a)->leaving_to == s.of(b)->serial && s.of(b)->mix > 0 && s.of(b)->mix < 1);
        CHECK(s.of(b)->crossfade == 0.2 && s.of(b)->order < s.of(text)->order);
        s.run(0.14);
        CHECK(!s.of(a) && s.of(b) && s.of(text));
        s.run(0.2);
        CHECK(s.of(a) && s.of(text));                                      // slingan
        s.e.stop_cue(g->id); s.run(0.5);
        CHECK(!s.of(g) && !s.of(a) && !s.of(b) && s.of(text));
        // Utan slinga tar den slut, och gruppens auto-follow startar nästa
        g->playlist_loop = false; g->cont = Continue::AutoFollow; text->join = Join::Default;
        s.e.stop_all(0); s.run(0.02);
        s.e.start(g); s.run(0.7);
        CHECK(s.of(g) && !s.of(text));
        s.run(0.3);
        CHECK(!s.of(g) && s.of(text));
        // Går ingen cue att starta tar gruppen slut
        s.e.stop_all(0); g->children = {broken}; g->playlist_loop = true; g->cont = Continue::None;
        s.e.start(g); s.run(0.05);
        CHECK(s.e.instances().empty());
        // En enda cue i slinga
        g->children = {a}; s.e.start(g); s.run(0.6);
        CHECK(s.of(a));
        // Nästa vanliga cue ersätter hela spellistan
        s.e.start(text); s.run(1.0);
        CHECK(!s.of(g) && !s.of(a) && s.of(text));
    }
    {   // Bildspel: stående bilder parvis, i samma övergång, och bara det som syns
        Show s;
        auto g = s.add(CueType::Group), after = s.add(CueType::Text);
        auto pic = [&](int w, int h) { auto c = s.ws.make(CueType::Image); c->file = ppm(w, h); g->children.push_back(c); return c; };
        auto a = pic(90, 160), b = pic(90, 160), wide = pic(160, 90), c = pic(90, 160);
        auto sound = s.ws.make(CueType::Memo); g->children.push_back(sound);
        auto off = pic(160, 90); off->armed = false;
        g->group_mode = GroupMode::Slideshow; g->playlist_loop = true; g->playlist_fade = 0.2; g->playlist_still = 0.6;
        s.e.prepare_around_playhead(); s.run(0.3);                         // måtten läses i bakgrunden
        s.e.go(); s.run(0.1);
        CHECK(s.of(a) && s.of(b) && !s.of(wide) && s.e.playhead == after->id);
        CHECK(s.of(a) && s.of(b) && s.of(a)->slide == s.of(b)->slide && s.of(b)->slot == 1 && std::abs(s.of(a)->mate - 0.5625) < 1e-6 && s.of(b)->mate > 0 && s.of(a)->action_start == s.of(b)->action_start);
        s.run(0.4);                                                         // 0,5 s: mitt i övergången
        CHECK(s.of(a) && s.of(b) && s.of(wide) && s.of(a)->leaving_to == s.of(wide)->serial && s.of(b)->leaving_to == s.of(wide)->serial && s.of(wide)->mate == 0);
        s.run(0.2);
        CHECK(!s.of(a) && !s.of(b) && s.of(wide));
        s.run(0.4);                                                         // c är ensam sist på varvet
        CHECK(s.of(c) && s.of(c)->mate == 0 && !s.of(a) && !s.of(sound) && !s.of(off));
        s.run(0.4);                                                         // slingan, och paret tonar in tillsammans
        CHECK(s.of(a) && s.of(b) && s.of(a)->mix == s.of(b)->mix && s.of(a)->order == s.of(b)->order);
        s.e.stop_cue(g->id); s.run(0.5);
        CHECK(s.e.instances().empty());
        // Utan slinga och par: alla en gång, en i taget, och sedan nästa cue
        g->slide_pairs = false; g->playlist_loop = false; g->playlist_still = 0.3; g->playlist_fade = 0.05; g->cont = Continue::AutoFollow;
        s.e.start(g);
        std::vector<uint32_t> shown;
        size_t most = 0;
        for (int k = 0; k < 40 && !s.of(after); ++k) {
            s.run(0.05);
            size_t now = 0;
            for (const auto& i : s.e.instances()) if (i->slideshow && !i->leaving_to) { ++now; if (shown.empty() || shown.back() != i->cue->id) shown.push_back(i->cue->id); }
            most = std::max(most, now);
        }
        CHECK(most == 1 && shown == (std::vector<uint32_t>{a->id, b->id, wide->id, c->id}) && s.of(after));
        // Slumpad ordning: alla en gång per varv, aldrig samma två gånger i rad, och en stående bild får sällskap av en annan
        s.e.stop_all(0); s.run(0.02);
        g->slide_random = g->slide_pairs = g->playlist_loop = true; g->playlist_still = 0.12; g->playlist_fade = 0.02;
        s.e.start(g);
        std::vector<uint64_t> seen;
        std::map<uint32_t, int> times;
        std::vector<uint32_t> order;
        for (const double end = s.e.now() + 2.5; s.e.now() < end;) {
            s.run(0.01);
            for (const auto& i : s.e.instances())
                if (i->slideshow && std::find(seen.begin(), seen.end(), i->serial) == seen.end()) { seen.push_back(i->serial); order.push_back(i->cue->id); ++times[i->cue->id]; }
        }
        CHECK(times.size() == 4 && order.size() >= 16);
        for (size_t k = 0; k + 4 <= order.size(); k += 4) CHECK((std::set<uint32_t>(order.begin() + ptrdiff_t(k), order.begin() + ptrdiff_t(k + 4)).size() == 4));
        for (size_t k = 1; k < order.size(); ++k) CHECK(order[k] != order[k - 1]);
        // En vanlig cue ersätter hela bildspelet
        s.ws.settings.crossfade_stops = true; g->cont = Continue::None;
        s.e.start(after); s.run(0.6);
        CHECK(!s.of(g) && s.e.instances().size() == 1 && s.of(after));
        // En trasig bild hoppas över, och bara trasiga avslutar gruppen
        s.e.stop_all(0); s.run(0.02);
        a->file = "/finns/inte.jpg"; g->slide_random = false; g->playlist_still = 0.3;
        s.e.start(g); s.run(0.05);
        CHECK(!s.of(a) && s.of(b));
        s.e.stop_all(0); g->children = {a}; s.e.start(g); s.run(0.05);
        CHECK(s.e.instances().empty());
        // Tomt bildspel
        g->children.clear(); s.e.start(g); s.run(0.05);
        CHECK(s.e.instances().empty());
    }
    {   // Auto-follow med minustid: nästa startar innan den förra är slut, och övergången är lika lång
        Show s;
        auto a = s.add(CueType::Text), b = s.add(CueType::Text), c = s.add(CueType::Text, 3);
        a->duration = 0.6; a->cont = Continue::AutoFollow; a->post_wait = -0.3;
        b->duration = 0.4; b->cont = Continue::AutoFollow; b->post_wait = -5;   // längre än cuen: direkt
        s.e.go(); s.run(0.2);
        CHECK(!s.of(b));
        s.run(0.2);
        CHECK(s.of(a) && s.of(b) && std::abs(s.of(b)->crossfade - 0.3) < 0.03 && s.of(a)->leaving_to);
        CHECK(s.of(c));
        s.run(0.4);
        CHECK(!s.of(a) && s.of(c) && s.e.instances().size() <= 2);
        // En grupp som spelar allt samtidigt räknas från den som slutar sist
        s.e.stop_all(0); s.run(0.02);
        auto g = s.ws.make(CueType::Group);
        g->group_mode = GroupMode::Together;
        auto x = s.ws.make(CueType::Text), y = s.ws.make(CueType::Text);
        x->duration = 0.2; y->duration = 0.6;
        g->children = {x, y}; g->cont = Continue::AutoFollow; g->post_wait = -0.2;
        s.ws.cues().insert(s.ws.cues().begin() + 2, g);
        s.e.start(g); s.run(0.3);
        CHECK(!s.of(c));
        s.run(0.2);
        CHECK(s.of(c) && s.of(y));
    }
    {   // Fade, stopp och vänta på grupper och listor, och fade av allt en cue har
        Show s;
        s.ws.settings.crossfade = false;
        auto g = s.add(CueType::Group), loose = s.add(CueType::Text, 2), after = s.add(CueType::Text, 3);
        auto a = s.ws.make(CueType::Text), b = s.ws.make(CueType::Text);
        g->group_mode = GroupMode::Together; g->children = {a, b};
        b->scale = 0.5;
        const auto main = s.ws.list(), ctl = s.ws.add_list("Control");
        auto put = [&](CueType t, uint32_t target) { auto c = s.ws.make(t); c->target = target; ctl->children.push_back(c); return c; };
        auto move = put(CueType::Fade, g->id), out = put(CueType::Fade, main->id), stop = put(CueType::Stop, main->id), wait = put(CueType::Wait, main->id), done = put(CueType::Text, 0);
        move->fade_time = 0.2; move->curve = Curve::Linear; move->fade_opacity = move->fade_level = move->stop_when_done = false;
        move->fade_advanced = move->fade_scale = move->fade_position = move->fade_rotation = move->fade_pan = true;
        move->target_scale = 2; move->target_x = 100; move->target_y = -50; move->target_rotation = 90; move->target_pan = -1;
        s.e.start(g); s.e.start(loose); s.run(0.02);
        s.e.start(move); s.run(0.1);
        CHECK(s.of(b)->live.scale > 0.8 && s.of(b)->live.scale < 1.7);
        s.run(0.2);
        CHECK(s.of(a)->live.scale == 2 && s.of(b)->live.scale == 2 && s.of(a)->live.pos_x == 100 && s.of(a)->live.pos_y == -50 && s.of(a)->live.rotation == 90 && s.of(a)->live.pan == -1);
        CHECK(s.of(loose)->live.scale == 1 && a->scale == 1);
        a->scale = 1.5; s.run(0.02);
        CHECK(s.of(a)->live.scale == 1.5 && s.of(a)->live.pos_x == 100);
        wait->wait_for_target = true; wait->cont = Continue::AutoFollow;
        s.e.start(wait); s.run(0.1);
        CHECK(s.of(wait) && !s.of(done));
        out->fade_time = 0.2;
        s.e.start(out); s.run(0.1);
        CHECK(s.of(a)->out_opacity < 1 && s.of(loose)->out_opacity < 1);
        s.run(0.2);
        CHECK(!s.of(a) && !s.of(g) && !s.of(loose) && !s.of(wait) && s.of(done));
        s.e.start(loose); s.e.start(g); s.run(0.02);
        stop->fade_time = 0.1; s.e.start(stop); s.run(0.2);
        CHECK(!s.of(loose) && !s.of(g) && !s.of(a) && s.of(done));
        // En stopp-cue i listan som den stoppar stannar inte sig själv, och kedjan går vidare
        auto self = s.ws.make(CueType::Stop);
        self->target = main->id; self->cont = Continue::AutoFollow;
        s.ws.cues().insert(s.ws.cues().begin() + 2, self);
        s.e.start(loose); s.run(0.02); s.e.start(self); s.run(0.05);
        CHECK(!s.of(loose) && s.of(after));
    }
    {   // Varje lista har sin egen standby
        Show s;
        auto a = s.add(CueType::Text), b = s.add(CueType::Text);
        const auto one = s.ws.list(), two = s.ws.add_list("Two");
        auto x = s.ws.make(CueType::Text);
        two->children.push_back(x);
        s.e.go(); s.run(0.02);
        s.e.show_list(two->id);
        CHECK(s.e.playhead == x->id && s.of(a) && s.e.list_playing(one->id) && !s.e.list_playing(two->id));
        s.e.go(); s.run(0.02);
        CHECK(s.e.playhead == 0 && s.of(x));
        s.e.show_list(one->id); CHECK(s.e.playhead == b->id);
        s.e.show_list(two->id); CHECK(s.e.playhead == 0);
        s.e.set_playhead(a->id); CHECK(s.ws.list() == one && s.e.playhead == a->id);
        // GO i en lista som inte visas flyttar bara den listans standby
        auto y = s.ws.make(CueType::Text);
        two->children.push_back(y);
        s.e.show_list(two->id); s.e.set_playhead(x->id); s.e.show_list(one->id);
        CHECK(s.e.standby_of(two->id) == x->id);
        s.e.go(two->id); s.run(0.02);
        CHECK(s.of(x) && s.ws.list() == one && s.e.playhead == a->id && s.e.standby_of(two->id) == y->id);
        s.e.go(two->id); s.run(0.02);
        CHECK(s.of(y) && s.e.standby_of(two->id) == 0);
        s.e.go(two->id); s.e.show_list(two->id); CHECK(s.e.playhead == 0);
    }
    {   // Spola i ett klipp som spelar, som är pausat och som loopar. Ljudets egen toning, och start en bit in
        Show s;
        // Ljudet måste mixas för att ta slut. Utan ljudkort görs det för hand, i takt med klockan.
        int64_t mixed = 0;
        auto play = [&](double seconds) {
            std::vector<float> out;
            for (const double end = s.e.now() + seconds; s.e.now() < end;) {
                const int n = int(int64_t(s.e.now() * audio::Mixer::RATE) - mixed);
                out.resize(size_t(n) * 2);
                if (n > 0) s.mixer.render(out.data(), n);
                mixed += n;
                s.run(0.004);
            }
        };
        s.ws.settings.crossfade = true;
        auto a = s.add(CueType::Audio), b = s.add(CueType::Audio), l = s.add(CueType::Audio);
        a->file = wav(4); b->file = wav(4); l->file = wav(1);
        l->loops = 3; b->in = 1; b->out = 3;
        a->sound_out = 1;
        s.e.start(a); play(0.1);
        CHECK(s.of(a) && s.of(a)->out_gain > 0.99);
        s.e.seek(s.of(a), 3.5); CHECK(s.e.seeking(*s.of(a)) == 3.5);
        play(0.2);
        CHECK(s.e.seeking(*s.of(a)) < 0 && s.of(a)->elapsed(s.e.now()) > 3.5 && s.of(a)->elapsed(s.e.now()) < 3.75);
        CHECK(s.of(a)->out_gain < 0.6 && s.of(a)->out_gain > 0.05);
        s.e.toggle_pause(s.of(a));
        s.e.seek(s.of(a), 1); s.e.seek(s.of(a), 2); play(0.2);           // den sista platsen gäller
        for (int k = 0; k < 20 && s.e.seeking(*s.of(a)) >= 0; ++k) play(0.1);     // en hårt belastad dator
        CHECK(s.of(a)->state == RunState::Paused && std::abs(s.of(a)->elapsed(s.e.now()) - 2) < 0.01 && s.of(a)->out_gain > 0.99);
        s.e.toggle_pause(s.of(a)); play(0.1);
        CHECK(s.of(a)->elapsed(s.e.now()) > 2.05 && s.of(a)->elapsed(s.e.now()) < 2.3);
        s.e.start_from(b, 1.5); play(0.15);                               // övergången börjar från noll fast klippet börjar en bit in
        CHECK(s.of(b) && s.of(b)->elapsed(s.e.now()) > 1.5 && s.of(b)->mix > 0 && s.of(b)->mix < 0.7 && s.of(a) && s.of(a)->leaving_to);
        play(0.7);
        CHECK(!s.of(b) && !s.of(a));                                      // slut efter två sekunder
        s.e.start(l); play(0.1);
        s.e.seek(s.of(l), 2.7); play(0.15);
        CHECK(s.of(l) && s.of(l)->elapsed(s.e.now()) > 2.7);
        play(0.5); CHECK(!s.of(l));
        s.e.start(l); play(0.02); s.e.seek(s.of(l), 1.8); s.e.stop_all(0); play(0.1);
        CHECK(!s.of(l));
    }
    {   // En pausad cue står still medan den tonar ut, vare sig den stoppas ensam eller med Stoppa allt
        for (const bool all : {false, true}) {
            Show s;
            auto a = s.add(CueType::Audio), t = s.add(CueType::Text, 2);
            a->file = wav(4);
            s.e.start(a); s.e.start(t); s.run(0.2);
            s.e.pause_all();
            const auto i = s.of(a), k = s.of(t);
            const double at = i->elapsed(s.e.now());
            if (all) s.e.stop_all(0.3); else { s.e.stop(a, 0.3); s.e.stop(t, 0.3); }
            s.e.resume_all();                        // P under uttoningen startar den inte heller
            s.run(0.15);
            CHECK(i->state == RunState::Paused && i->voice && i->voice->paused && i->elapsed(s.e.now()) == at);
            CHECK(k->state == RunState::Paused && k->out_opacity > 0.05 && k->out_opacity < 0.95);
            s.run(0.3);
            CHECK(!s.of(a) && !s.of(t));
        }
    }
    {   // Stoppa allt tonar ut även det som ligger i grupper, och grupper i grupper
        Show s;
        auto g = s.add(CueType::Group), loose = s.add(CueType::Text, 5);
        auto a = s.ws.make(CueType::Text), in = s.ws.make(CueType::Group), b = s.ws.make(CueType::Text);
        g->group_mode = in->group_mode = GroupMode::Together;
        b->layer = 2;
        g->children = {a, in}; in->children = {b};
        s.e.start(g); s.e.start(loose); s.run(0.05);
        CHECK(s.of(a) && s.of(b));
        s.e.stop_all(0.4); s.run(0.2);
        for (const auto& c : {a, b, loose}) CHECK(s.of(c) && s.of(c)->out_opacity > 0.1 && s.of(c)->out_opacity < 0.9);
        s.run(0.35);
        CHECK(!s.of(a) && !s.of(b) && !s.of(loose) && !s.of(g));
        // En lång uttoning som redan pågår kortas, den klipps inte
        s.e.start(loose); s.run(0.02);
        s.e.stop(loose, 30); s.run(0.05);
        s.e.stop_all(0.3); s.run(0.1);
        CHECK(s.of(loose) && s.of(loose)->out_opacity < 0.95);
        s.run(0.3); CHECK(!s.of(loose));
    }
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "engine test ok\n";
    return 0;
}
