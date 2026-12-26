// Test av visningsmodellen: nya cuer, grupper, sparning och läsning, relativa sökvägar.
#include "show/workspace.h"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>

using namespace show;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)

int main() {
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
    ws.cues.push_back(a);
    auto g = ws.make(CueType::Group);
    ws.cues.push_back(g);
    auto t = ws.make(CueType::Text);
    t->text = "Hej på er, åäö!";
    g->children.push_back(t);
    auto f = ws.make(CueType::Fade);
    f->target = a->id;
    f->cont = Continue::AutoFollow;
    ws.cues.push_back(f);
    auto live = ws.make(CueType::Ndi);
    live->ndi_source = "STUDIO (Kamera 1)";
    live->ndi_premultiplied = true;
    live->duration = 4;
    ws.cues.push_back(live);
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

    std::string err;
    CHECK(ws.save(file, err));
    Workspace back;
    CHECK(back.load(file, err));
    CHECK(back.cues.size() == 4);
    CHECK(back.cues[3]->type == CueType::Ndi && back.cues[3]->ndi_source == "STUDIO (Kamera 1)" && back.cues[3]->ndi_premultiplied && back.cues[3]->duration == 4);
    const Output& o = back.outputs[0];
    CHECK(o.display == -1 && o.ndi && o.ndi_name == "Åska" && o.ndi_straight && frame_rate(o.ndi_rate).n == 60000);
    CHECK(o.key == KeyOut::External && o.decklink == "DeckLink Duo (1)" && o.decklink_mode == "Hi50" && !o.key_straight && o.has_alpha());
    // Äldre arbetsfiler saknar fälten: allt är av
    Workspace older;
    CHECK(older.from_json("{\"format\":\"wlcue\",\"version\":1,\"outputs\":[{\"name\":\"A\",\"display\":1}]}", err));
    CHECK(!older.outputs[0].ndi && older.outputs[0].decklink.empty() && !older.outputs[0].has_alpha() && older.outputs[0].display == 1);
    CHECK(fs::path(back.cues[0]->file) == fs::path(clip));
    CHECK(back.cues[0]->loops == 0);
    CHECK(back.cues[0]->pos_x == 12.5);
    CHECK(back.cues[1]->children.size() == 1);
    CHECK(back.cues[1]->children[0]->text == "Hej på er, åäö!");
    CHECK(back.cues[2]->target == a->id);
    CHECK(back.cues[2]->cont == Continue::AutoFollow);
    // Relativ sökväg i filen
    CHECK(back.to_json().find("\"media/clip.mov\"") != std::string::npos);
    // Nya id krockar inte med lästa
    auto n = back.make(CueType::Memo);
    CHECK(n->id > f->id);
    // Dubblering ger nytt id och nummer
    auto d = back.duplicate(back.cues[0]->id);
    CHECK(d && d->id != a->id && d->number == "6");
    CHECK(back.remove(d->id));
    CHECK(back.cues.size() == 4);
    // Skadad fil
    Workspace bad;
    CHECK(!bad.from_json("{not json", err));
    CHECK(!bad.from_json("{\"format\":\"other\"}", err));
    CHECK(apply_curve(Curve::SCurve, 0.5) == 0.5);
    CHECK(db_to_gain(-60) == 0.0);
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "model test ok\n";
    return 0;
}
