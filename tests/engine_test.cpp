// Test av motorn utan grafik och ljudkort: övergångar mellan cuer, lager, andra starten, och stopp av en cue.
#include "audio/mixer.h"
#include "show/engine.h"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

#undef main      // SDL:s paket döper om main på Windows
using namespace show;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

struct Show {
    Workspace ws;
    audio::Mixer mixer;
    Engine e{ws, mixer};
    Show() { ws.settings.crossfade_time = 0.4; ws.settings.panic_fade = 0.3; e.min_go_interval = 0; }
    CuePtr add(CueType t, int layer = 1) {
        auto c = ws.make(t);
        c->layer = layer;
        ws.cues.push_back(c);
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
        s.ws.cues[0]->opacity = 0.7; s.run(0.02);
        CHECK(std::abs(s.of(s.ws.cues[0])->out_opacity - 0.7) < 1e-9);
    }
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "engine test ok\n";
    return 0;
}
