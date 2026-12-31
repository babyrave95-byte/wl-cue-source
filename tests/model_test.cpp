// Test av visningsmodellen: nya cuer, grupper, sparning och läsning, relativa sökvägar.
#include "render/cards.h"
#include "perf/capacity_result.h"
#include "control/midi.h"
#include "render/delay_line.h"
#include "show/mapping.h"
#include "show/workspace.h"
#include "show/slideshow.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>

using namespace show;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

// Fördröjd utgång: rätt bild i tid, ingen bild två gånger eller överhoppad fast takten varierar lite, och ett tak på minnet.
static void delay_test() {
    for (double fps : {50.0, 60.0, 144.0}) for (double delay : {0.020, 0.033, 0.050, 0.125, 0.500}) {
        render::DelayLine line;
        std::vector<double> at;          // när bilden på varje plats ritades
        std::vector<int> number;
        int before = -1, uneven = 0;
        double worst = 0;
        for (int f = 0; f < 400; ++f) {
            const double now = 10 + f / fps + ((f * 7919) % 11 - 5) * 0.0004;    // upp till 2 ms fel åt varje håll
            const int slot = line.push(now, delay, 1000);
            if (slot >= int(at.size())) { at.resize(size_t(slot) + 1); number.resize(size_t(slot) + 1); }
            at[size_t(slot)] = now;
            number[size_t(slot)] = f;
            const size_t s = size_t(line.show(now, delay));
            if (f > 100) {
                worst = std::max(worst, std::abs(now - at[s] - delay));
                uneven += number[s] != before + 1;
            }
            before = number[s];
        }
        CHECK(uneven == 0);
        CHECK(worst < 1.0 / fps);
        CHECK(line.slots() <= int(delay * fps) + 5);
    }
    // Ändrad fördröjning medan den går, och för lite minne: tiden stämmer ändå ungefär.
    render::DelayLine line;
    std::vector<double> at;
    for (int f = 0; f < 900; ++f) {
        const double now = 5 + f / 60.0, delay = f < 300 ? 0.1 : f < 600 ? 0.4 : 0.05;
        const int slot = line.push(now, delay, 12);
        if (slot >= int(at.size())) at.resize(size_t(slot) + 1);
        if (slot >= 0) at[size_t(slot)] = now;
        const double error = std::abs(now - at[size_t(line.show(now, delay))] - delay);
        if (f % 300 > 60) CHECK(error < 0.04);
    }
    CHECK(line.slots() <= 14);
}

int main() {
    delay_test();
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "wlcue-test";
    fs::create_directories(dir / "media");
    const std::string clip = (dir / "media" / "clip.mov").lexically_normal().string();
    const std::string file = (dir / "show.wlcue").string();
    Workspace ws;
    auto a = ws.make(CueType::Video);
    a->file = clip;
    a->loops = 0;
    a->pos_x = 12.5;
    a->sound_in = 0.5;
    a->sound_out = 2;
    ws.cues().push_back(a);
    auto g = ws.make(CueType::Group);
    ws.cues().push_back(g);
    auto t = ws.make(CueType::Text);
    t->text = "Hej på er, åäö!";
    g->children.push_back(t);
    auto f = ws.make(CueType::Fade);
    f->target = a->id;
    f->cont = Continue::AutoFollow;
    ws.cues().push_back(f);
    auto live = ws.make(CueType::Ndi);
    live->ndi_source = "STUDIO (Kamera 1)";
    live->ndi_premultiplied = true;
    live->duration = 4;
    ws.cues().push_back(live);
    CHECK(!ws.outputs[0].has_alpha());
    ws.outputs[0].display = -1;
    ws.outputs[0].ndi = true;
    ws.outputs[0].ndi_name = "Åska";
    ws.outputs[0].ndi_rate = "59.94";
    ws.outputs[0].key = KeyOut::External;
    CHECK(!ws.outputs[0].has_alpha()); // key räknas bara när ett kort är valt
    ws.outputs[0].decklink = "DeckLink Duo (1)";
    ws.outputs[0].decklink_mode = "Hi50";
    CHECK(ws.outputs[0].has_alpha());
    CHECK(a->number == "1");
    CHECK(g->number == "2");
    CHECK(t->number == "3");
    CHECK(ws.find(t->id) == t);
    CHECK(ws.parent_of(t->id) == g);
    CHECK(ws.index_in_list(f->id) == 2);
    CHECK(ws.label(a->id) == "1 · Video");
    {   // En kopia av en grupp ger även cuerna i den egna nummer
        const auto d = ws.duplicate(g->id);
        CHECK(d->children.size() == 1 && std::stoi(d->number) > 3 && std::stoi(d->children[0]->number) == std::stoi(d->number) + 1);
        ws.remove(d->id);
    }

    std::string err;
    CHECK(ws.save(file, err));
    Workspace back;
    CHECK(back.load(file, err));
    CHECK(back.cues().size() == 4);
    CHECK(back.cues()[3]->type == CueType::Ndi && back.cues()[3]->ndi_source == "STUDIO (Kamera 1)" && back.cues()[3]->ndi_premultiplied && back.cues()[3]->duration == 4);
    const Output& o = back.outputs[0];
    CHECK(o.display == -1 && o.ndi && o.ndi_name == "Åska" && o.ndi_straight && frame_rate(o.ndi_rate).n == 60000);
    CHECK(o.key == KeyOut::External && o.decklink == "DeckLink Duo (1)" && o.decklink_mode == "Hi50" && !o.key_straight && o.has_alpha());
    // Äldre arbetsfiler saknar fälten: allt är av
    Workspace older;
    CHECK(older.from_json("{\"format\":\"wlcue\",\"version\":1,\"outputs\":[{\"name\":\"A\",\"display\":1}]}", err));
    CHECK(!older.outputs[0].ndi && older.outputs[0].decklink.empty() && !older.outputs[0].has_alpha() && older.outputs[0].display == 1);
    CHECK(fs::path(back.cues()[0]->file) == fs::path(clip));
    CHECK(back.cues()[0]->loops == 0);
    CHECK(back.cues()[0]->pos_x == 12.5);
    CHECK(back.cues()[0]->sound_in == 0.5 && back.cues()[0]->sound_out == 2 && back.cues()[2]->sound_out == 0);
    CHECK(back.cues()[1]->children.size() == 1);
    CHECK(back.cues()[1]->children[0]->text == "Hej på er, åäö!");
    CHECK(back.cues()[2]->target == a->id);
    CHECK(back.cues()[2]->cont == Continue::AutoFollow);
    // Relativ sökväg i filen
    CHECK(back.to_json().find("\"media/clip.mov\"") != std::string::npos);
    // Nya id krockar inte med lästa
    auto n = back.make(CueType::Memo);
    CHECK(n->id > f->id);
    // Dubblering ger nytt id och nummer
    auto d = back.duplicate(back.cues()[0]->id);
    CHECK(d && d->id != a->id && d->number == "6");
    CHECK(back.remove(d->id));
    CHECK(back.cues().size() == 4);
    // En lista sparas så att 0.4.0 kan läsa den, flera inte. Gamla grupper spelar allt samtidigt, nya går in i gruppen.
    {
        CHECK(older.lists.size() == 1 && older.cues().empty() && !older.settings.crossfade_stops && Settings{}.crossfade_stops);
        Workspace old;
        CHECK(old.from_json(R"({"format":"wlcue","version":1,"settings":{"crossfade":true},"cues":[{"id":5,"type":"group","children":[{"id":9,"type":"text"}]}]})", err));
        CHECK(old.cues()[0]->group_mode == GroupMode::Together && !old.settings.crossfade_stops && old.settings.crossfade);
        CHECK(old.lists[0]->id > 9 && old.home_of(9) == old.lists[0] && old.inside(9, 5) && !old.inside(5, 9) && old.parent_of(5) == old.lists[0]);
        CHECK(old.to_json().find("\"version\": 1") != std::string::npos);
        Workspace w;
        auto grp = w.make(CueType::Group), fd = w.make(CueType::Fade), wt = w.make(CueType::Wait);
        CHECK(grp->group_mode == GroupMode::FirstEnter);
        grp->group_mode = GroupMode::Playlist; grp->playlist_loop = true; grp->playlist_fade = 2.5; grp->playlist_still = 7;
        fd->fade_advanced = fd->fade_position = true; fd->target_x = 10; fd->target_y = -4; fd->target_scale = 3; fd->post_wait = -3;
        const auto two = w.add_list("Två");
        wt->wait_for_target = true; wt->target = two->id;
        w.cues() = {grp};
        two->children = {fd, wt};
        w.current = two->id;
        Workspace r;
        CHECK(w.to_json().find("\"version\": 2") != std::string::npos && r.from_json(w.to_json(), err));
        CHECK(r.lists.size() == 2 && r.lists[1]->name == "Två" && r.lists[1]->id == two->id && r.list() == r.lists[0]);
        const Cue &p = *r.lists[0]->children[0], &q = *r.lists[1]->children[0], &z = *r.lists[1]->children[1];
        CHECK(p.group_mode == GroupMode::Playlist && p.playlist_loop && p.playlist_fade == 2.5 && p.playlist_still == 7);
        CHECK(q.fade_advanced && q.fade_position && !q.fade_scale && q.target_x == 10 && q.target_y == -4 && q.target_scale == 3 && q.post_wait == -3);
        CHECK(z.wait_for_target && z.target == two->id && r.label(two->id) == "List: Två" && uses_target(z));
        CHECK(w.from_json(w.to_json(), err) && w.list()->id == two->id);      // ångra byter inte lista
        CHECK(w.next_id == r.next_id);
    }
    // Triggers, lager och övergångar sparas
    auto k = ws.make(CueType::Video);
    k->join = Join::Below; k->crossfade_time = 2.5; k->layer = 7;
    k->hotkey = "Ctrl+Å";
    k->midi = {true, MidiType::Control, 3, 20, 100};
    k->clock_on = true; k->clock_time = 19 * 3600 + 30 * 60; k->clock_days = 0x1F;
    k->second = SecondTrigger::Stop; k->second_on_release = true;
    k->stop_others = Others::List; k->stop_others_time = 3;
    k->duck = true; k->duck_db = -20; k->duck_time = 0.25;
    ws.cues().push_back(k);
    ws.settings.crossfade_time = 1.75;
    Workspace again;
    CHECK(again.from_json(ws.to_json(), err));
    const Cue& r = *again.cues().back();
    CHECK(r.join == Join::Below && r.crossfade_time == 2.5 && r.layer == 7 && r.hotkey == "Ctrl+Å");
    CHECK(r.midi.on && r.midi.type == MidiType::Control && r.midi.channel == 3 && r.midi.number == 20 && r.midi.value == 100);
    CHECK(r.clock_on && r.clock_time == 70200 && r.clock_days == 0x1F && r.second == SecondTrigger::Stop && r.second_on_release);
    CHECK(r.stop_others == Others::List && r.stop_others_time == 3 && r.duck && r.duck_db == -20 && r.duck_time == 0.25);
    CHECK(again.settings.crossfade && again.settings.crossfade_time == 1.75);
    CHECK(Settings{}.crossfade && !older.settings.crossfade);   // på i nya visningar, av i äldre
    const auto copy = again.duplicate(r.id);
    CHECK(copy->hotkey.empty() && !copy->midi.on && !copy->clock_on && copy->join == Join::Below);

    int sec = -1;
    CHECK(clock_from_text("19:30", sec) && sec == 70200);
    CHECK(clock_from_text("7.05.09", sec) && sec == 25509 && clock_text(sec) == "07:05:09");
    for (const char* wrong : {"", "19", "24:00", "12:60", "12:30:", "12:30:99", "12:30 x", "-1:20"}) CHECK(!clock_from_text(wrong, sec));
    CHECK(clock_matches(r, 70200, 0) && !clock_matches(r, 70200, 5) && !clock_matches(r, 70201, 0));

    MidiTrigger note{true, MidiType::NoteOn, 0, 60, -1};
    CHECK(midi_matches(note, {MidiType::NoteOn, 9, 60, 1}, 0) && !midi_matches(note, {MidiType::NoteOn, 9, 61, 1}, 0));
    note.channel = 2;
    CHECK(!midi_matches(note, {MidiType::NoteOn, 9, 60, 1}, 0));
    MidiTrigger knob{true, MidiType::Control, 0, 20, -1};       // en ratt ger en start, inte hundra
    CHECK(!midi_matches(knob, {MidiType::Control, 1, 20, 63}, 10) && midi_matches(knob, {MidiType::Control, 1, 20, 64}, 63) && !midi_matches(knob, {MidiType::Control, 1, 20, 65}, 64));
    control::MidiEvent ev;
    CHECK(control::decode_midi(0x7F3C91, ev) && !ev.release && ev.message.channel == 2 && ev.message.number == 60 && ev.message.value == 127);
    CHECK(control::decode_midi(0x003C90, ev) && ev.release);
    CHECK(control::decode_midi(0x403C80, ev) && ev.release);
    {   // CoreMIDI: flera meddelanden i rad, status som gäller två noter, klocka mitt i, sysex emellan, programbyte
        const uint8_t bytes[] = {0x90, 60, 100, 61, 0xF8, 0, 0xF0, 0x7E, 1, 2, 0xF7, 0xC3, 5, 0xB1, 20, 127, 0x90, 62};
        std::vector<control::MidiEvent> got;
        control::decode_midi_bytes(bytes, sizeof bytes, got);
        CHECK(got.size() == 4 && got[0].message.number == 60 && got[0].message.value == 100 && !got[0].release);
        CHECK(got[1].message.number == 61 && got[1].release);
        CHECK(got[2].message.type == MidiType::Program && got[2].message.number == 5 && got[2].message.channel == 4);
        CHECK(got[3].message.type == MidiType::Control && got[3].message.channel == 2 && got[3].message.value == 127);
    }
    CHECK(control::decode_midi(0x0005C0, ev) && ev.message.type == MidiType::Program && ev.message.number == 5);
    CHECK(!control::decode_midi(0xF8, ev));

    // Virtuell utgång över två skärmar
    Workspace v;
    v.outputs[0].width = 1920;
    v.outputs.push_back(Output{});
    v.outputs[1].width = 1280; v.outputs[1].height = 720;
    const int st = add_stage(v);
    CHECK(st == 2 && v.outputs[2].stage && v.outputs[2].width == 3200 && v.outputs[2].height == 1080 && v.outputs[2].regions.size() == 2);
    CHECK(v.outputs[2].regions[1].x == 1920 && v.outputs[2].regions[1].w == 1280 && v.outputs[2].regions[1].output == 1);
    v.outputs[2].regions[1].x = 1720;
    blend_overlaps(v.outputs[2]);
    CHECK(v.outputs[2].regions[0].blend[2] == 200 && v.outputs[2].regions[1].blend[0] == 200 && v.outputs[2].regions[0].blend[0] == 0);
    auto uv = [](const Region& reg, int sw, int sh, double x, double y, double& a, double& b) {
        Homography hm;
        if (!region_to_uv(reg, sw, sh, hm)) return false;
        const double z = hm.m[2][0] * x + hm.m[2][1] * y + hm.m[2][2];
        a = (hm.m[0][0] * x + hm.m[0][1] * y + hm.m[0][2]) / z;
        b = (hm.m[1][0] * x + hm.m[1][1] * y + hm.m[1][2]) / z;
        return true;
    };
    auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    Region m;
    double ua = 0, ub = 0;
    CHECK(uv(m, 1920, 1080, 480, 270, ua, ub) && near(ua, 0.25) && near(ub, 0.25));
    rotate_right(m);                                            // bildens övre vänstra hörn hamnar uppe till höger
    CHECK(uv(m, 1920, 1080, 1920, 0, ua, ub) && near(ua, 0) && near(ub, 0));
    CHECK(uv(m, 1920, 1080, 1920, 1080, ua, ub) && near(ua, 1) && near(ub, 0));
    fill_screen(m); flip(m, true);
    CHECK(uv(m, 1920, 1080, 480, 270, ua, ub) && near(ua, 0.75) && near(ub, 0.25));
    fill_screen(m); flip(m, false);
    CHECK(uv(m, 1920, 1080, 480, 270, ua, ub) && near(ua, 0.25) && near(ub, 0.75));
    fill_screen(m);
    m.corner[1][0] = 0.8; m.corner[1][1] = 0.1; m.corner[2][0] = 0.9;       // fri fyrhörning: alla hörn ska stämma
    for (int i = 0; i < 4; ++i)
        CHECK(uv(m, 1920, 1080, m.corner[i][0] * 1920, m.corner[i][1] * 1080, ua, ub) && near(ua, i == 1 || i == 2) && near(ub, i >= 2));
    m.corner[2][0] = 0.1; m.corner[2][1] = 0.1;
    CHECK(!uv(m, 1920, 1080, 0, 0, ua, ub));
    v.outputs[2].regions[1].corner[2][0] = 0.9;
    v.outputs[2].regions[1].brightness = 0.5;
    auto on = v.make(CueType::Image);
    on->output = 2;
    v.cues().push_back(on);
    Workspace w;
    v.outputs[1].delay_ms = 40;
    CHECK(w.from_json(v.to_json(), err) && w.outputs[1].delay_ms == 40 && w.outputs[0].delay_ms == 0);
    CHECK(w.from_json(v.to_json(), err) && w.outputs[2].stage && w.outputs[2].regions.size() == 2);
    const Region& k1 = w.outputs[2].regions[1];
    CHECK(k1.x == 1720 && k1.w == 1280 && k1.corner[2][0] == 0.9 && k1.blend[0] == 200 && k1.brightness == 0.5 && k1.gamma == 2.2);
    remove_output(w, 0);
    CHECK(w.outputs.size() == 2 && w.outputs[1].regions.size() == 1 && w.outputs[1].regions[0].output == 0 && w.cues()[0]->output == 1);

    {   // Bildspel: sparas, och bilderna hamnar rätt på utgången
        Workspace s, r;
        auto g = s.make(CueType::Group);
        g->group_mode = GroupMode::Slideshow; g->slide_random = true; g->slide_pairs = false; g->slide_zoom = 0.25; g->slide_fit = SlideFit::Whole;
        s.cues().push_back(g);
        CHECK(r.from_json(s.to_json(), err));
        const Cue& b = *r.cues()[0];
        CHECK(b.group_mode == GroupMode::Slideshow && b.slide_random && !b.slide_pairs && b.slide_zoom == 0.25 && b.slide_fit == SlideFit::Whole && b.runs_itself());
        const double wide = 16.0 / 9, tall = 9.0 / 16;
        CHECK(pair_up(2.0 / 3, 2.0 / 3, wide) == Pair::Beside && pair_up(tall, 0.75, wide) == Pair::Beside);
        CHECK(pair_up(1.5, 1.5, wide) == Pair::None && pair_up(tall, 1.5, wide) == Pair::None && pair_up(0, tall, wide) == Pair::None);
        CHECK(pair_up(1.5, wide, tall) == Pair::Stacked && pair_up(tall, tall, tall) == Pair::None);
        CHECK(pair_up(wide, wide, 2 * wide) == Pair::Beside);              // en bred LED-vägg
        for (const double out_w : {1920.0, 1080.0, 3840.0}) for (const double shape : {wide, 1.5, 4.0 / 3, 1.0, 0.75, 2.0 / 3, tall, 3.0})
            for (uint64_t seed = 1; seed < 9; ++seed) for (const double at : {0.0, 0.5, 1.0}) for (const SlideFit fit : {SlideFit::Auto, SlideFit::Whole, SlideFit::Fill}) {
                const double out_h = 1080, zoom = 0.1;
                Slide one; one.picture = shape; one.progress = at; one.seed = seed;
                const SlideBox a = slide_box(one, fit, zoom, out_w, out_h);
                CHECK(std::abs(a.w / a.h - shape) < 1e-6);                 // aldrig utdragen
                const double left = a.x - a.w / 2 + out_w / 2, right = out_w / 2 - a.x - a.w / 2, up = a.y - a.h / 2 + out_h / 2, down = out_h / 2 - a.y - a.h / 2;
                const bool fills = left < 1e-6 && right < 1e-6 && up < 1e-6 && down < 1e-6, inside = left > -1e-6 && right > -1e-6 && up > -1e-6 && down > -1e-6;
                CHECK(fit == SlideFit::Fill ? fills : fit == SlideFit::Whole ? inside : fills || inside);
                if (pair_up(shape, 0.7, out_w / out_h) == Pair::None) continue;
                Slide first = one, second = one;
                first.mate = 0.7; second.picture = 0.7; second.mate = shape; second.slot = 1;
                const SlideBox p = slide_box(first, fit, zoom, out_w, out_h), q = slide_box(second, fit, zoom, out_w, out_h);
                const bool apart = p.x + p.w / 2 < q.x - q.w / 2 || p.y + p.h / 2 < q.y - q.h / 2;
                CHECK(apart && p.x - p.w / 2 > -out_w / 2 && q.x + q.w / 2 < out_w / 2 && p.y - p.h / 2 > -out_h / 2 && q.y + q.h / 2 < out_h / 2);
                CHECK(std::abs((p.x - p.w / 2) + (q.x + q.w / 2)) < 1e-6 || std::abs(p.x) < 1e-6);        // de två tillsammans ligger mitt på
            }
        Slide still; still.picture = 1.5; still.seed = 3;
        const SlideBox s0 = slide_box(still, SlideFit::Auto, 0, 1920, 1080);
        still.progress = 1;
        const SlideBox s1 = slide_box(still, SlideFit::Auto, 0, 1920, 1080);
        CHECK(s0.w == s1.w && s0.x == s1.x && s0.y == s1.y);                // utan zoom står den still
    }
    {   // Kopiera och klistra in
        Workspace s;
        auto img = s.make(CueType::Image), g = s.make(CueType::Group), fade = s.make(CueType::Fade), in = s.make(CueType::Fade), v = s.make(CueType::Video);
        img->file = "/media/foto å.jpg"; img->hotkey = "Ctrl+F5"; img->scale = 0.4; img->output = 1;
        s.outputs.push_back(Output{});
        in->target = img->id; g->group_mode = GroupMode::Slideshow; g->children = {img, in};
        fade->target = v->id;
        s.cues() = {g, fade, v};
        s.path = "/media/show.wlcue";
        const std::string text = s.copy({g, fade}, "A");
        CHECK(Workspace::can_paste(text) && !Workspace::can_paste("hello") && s.paste("hello", "A").empty() && s.paste("{\"wlcue-cues\": 3}", "A").empty());
        CHECK(s.paste("{\"format\":\"wlcue-cues\",\"cues\":[{\"id\":\"x\"}]}", "A").empty());
        const auto made = s.paste(text, "A");
        CHECK(made.size() == 2 && made[0]->children.size() == 2 && made[0]->group_mode == GroupMode::Slideshow);
        const Cue& copy = *made[0]->children[0];
        CHECK(copy.id != img->id && std::filesystem::u8path(copy.file) == std::filesystem::u8path(img->file) && copy.scale == 0.4 && copy.output == 1 && copy.hotkey.empty() && std::stoi(copy.number) == std::stoi(made[0]->number) + 1 && std::stoi(made[0]->number) > std::stoi(s.cues()[0]->number));
        CHECK(made[0]->children[1]->target == copy.id && made[1]->target == v->id);     // målet följde med, eller är det gamla
        s.cues().insert(s.cues().end(), made.begin(), made.end());
        const auto again = s.paste(text, "A");
        CHECK(again.size() == 2 && again[0]->id != made[0]->id && std::stoi(again[0]->number) > std::stoi(made[1]->number));
        Workspace other;                                                     // en annan visning, med en enda utgång
        auto x = other.make(CueType::Memo); other.cues().push_back(x);
        for (int k = 0; k < 20; ++k) other.cues().push_back(other.make(CueType::Memo));
        const auto there = other.paste(text, "B");
        CHECK(there.size() == 2 && std::filesystem::u8path(there[0]->children[0]->file) == std::filesystem::u8path("/media/foto å.jpg") && there[0]->children[0]->output == 0);
        CHECK(there[0]->children[1]->target == there[0]->children[0]->id && there[1]->target == 0);
    }

    // Skadad fil
    Workspace bad;
    CHECK(!bad.from_json("{not json", err));
    CHECK(!bad.from_json("{\"format\":\"other\"}", err));
    CHECK(apply_curve(Curve::SCurve, 0.5) == 0.5);
    CHECK(db_to_gain(-60) == 0.0);
    // Det som utlovas för 4K50: aldrig mer än det som gick i verkligheten
    auto promised = [](int films, int clean, const char* remote) { perf::Capacity c; c.known = true; c.films = films; c.clean = clean; c.remote = remote; perf::promise(c); return c.text(); };
    CHECK(promised(4, 8, "") == "4 to 6" && promised(4, 8, "Chrome Remote Desktop") == "3 to 5" && promised(5, 9, "") == "5 to 7");
    CHECK(promised(1, 1, "x") == "1" && promised(0, 2, "") == "0 to 2" && promised(5, 5, "") == "5");
    CHECK(same_file("/a/b/film.mov", "/a//b/./film.mov") && !same_file("/a/film.mov", "/b/film.mov") && !same_file("", "/a"));
#if defined(_WIN32)
    CHECK(same_file("C:/Filmer/Å.mov", "c:\\Filmer\\Å.mov"));
#endif
    // Sitter skärmen på ett annat grafikkort?
    const char* rtx = "NVIDIA GeForce RTX 3070 Laptop GPU/PCIe/SSE2";
    CHECK(render::other_card(rtx, "Intel(R) UHD Graphics"));
    CHECK(!render::other_card(rtx, "NVIDIA GeForce RTX 3070 Laptop GPU"));
    CHECK(render::other_card(rtx, "NVIDIA GeForce GTX 1650"));
    CHECK(!render::other_card(rtx, "") && !render::other_card(rtx, "Microsoft Basic Display Adapter") && !render::other_card("Apple M2 Pro", "Apple M2 Pro"));
    CHECK(!render::other_card("Intel(R) UHD Graphics 770", "Intel(R) UHD Graphics") && !render::other_card("AMD Radeon(TM) Graphics", "AMD Radeon Graphics"));
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "model test ok\n";
    return 0;
}
