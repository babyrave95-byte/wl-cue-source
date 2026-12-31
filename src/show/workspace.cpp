#include "show/workspace.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;
using nlohmann::json;

namespace show {

static fs::path u8(const std::string& s) {
#if defined(_WIN32)
    return fs::u8path(s);
#else
    return fs::path(s);
#endif
}
static std::string str(const fs::path& p) {
#if defined(_WIN32)
    return p.u8string();
#else
    return p.string();
#endif
}

Workspace::Workspace() { current = add_list("Main list")->id; }

CuePtr Workspace::list() const {
    for (const auto& l : lists) if (l->id == current) return l;
    return lists.front();
}

CuePtr Workspace::add_list(const std::string& name) {
    auto l = std::make_shared<Cue>();
    l->id = next_id++;
    l->type = CueType::List;
    l->name = name;
    lists.push_back(l);
    return l;
}

CuePtr Workspace::home_of(uint32_t id) const {
    for (const auto& l : lists) if (inside(id, l->id)) return l;
    return nullptr;
}

bool Workspace::inside(uint32_t id, uint32_t container) const {
    if (id == container) return true;
    const CuePtr top = find(container);
    if (!top) return false;
    std::function<bool(const Cue&)> has = [&](const Cue& c) {
        return std::any_of(c.children.begin(), c.children.end(), [&](const CuePtr& ch) { return ch->id == id || has(*ch); });
    };
    return has(*top);
}

CuePtr Workspace::make(CueType type) {
    auto c = std::make_shared<Cue>();
    c->id = next_id++;
    c->type = type;
    if (type != CueType::Memo) c->number = next_number();
    c->name = type_name(type);
    if (type == CueType::Fade) c->name = "Fade";
    if (type == CueType::Stop) c->fade_time = 0;
    if (type == CueType::Group) c->group_mode = GroupMode::FirstEnter;
    return c;
}

CuePtr Workspace::find(uint32_t id) const {
    CuePtr found;
    for (const auto& l : lists) if (l->id == id) return l;
    for_each([&](const CuePtr& c, int) { if (c->id == id) found = c; });
    return found;
}

CuePtr Workspace::parent_of(uint32_t id) const {
    CuePtr found;
    for (const auto& l : lists) for (const auto& ch : l->children) if (ch->id == id) return l;
    for_each([&](const CuePtr& c, int) {
        for (const auto& ch : c->children) if (ch->id == id) found = c;
    });
    return found;
}

std::vector<CuePtr>* Workspace::list_of(uint32_t id) {
    if (CuePtr p = parent_of(id)) return &p->children;
    return nullptr;
}

int Workspace::index_in_list(uint32_t id) const {
    auto* list = const_cast<Workspace*>(this)->list_of(id);
    if (!list) return -1;
    for (size_t i = 0; i < list->size(); ++i) if ((*list)[i]->id == id) return int(i);
    return -1;
}

void Workspace::for_each(const std::function<void(const CuePtr&, int)>& fn) const {
    std::function<void(const std::vector<CuePtr>&, int)> walk = [&](const std::vector<CuePtr>& list, int depth) {
        for (const auto& c : list) {
            fn(c, depth);
            walk(c->children, depth + 1);
        }
    };
    for (const auto& l : lists) walk(l->children, 0);
}

std::string Workspace::next_number() const {
    // Nästa heltal efter det största numret.
    double top = 0;
    for_each([&](const CuePtr& c, int) {
        try {
            size_t used = 0;
            const double v = std::stod(c->number, &used);
            if (used == c->number.size()) top = std::max(top, v);
        } catch (...) {}
    });
    return std::to_string(int(std::floor(top)) + 1);
}

bool Workspace::remove(uint32_t id) {
    auto* list = list_of(id);
    if (!list) return false;
    list->erase(std::remove_if(list->begin(), list->end(), [&](const CuePtr& c) { return c->id == id; }), list->end());
    dirty = true;
    return true;
}

static CuePtr clone(Workspace& ws, const Cue& src) {
    auto c = std::make_shared<Cue>(src);
    c->id = ws.next_id++;
    c->children.clear();
    // En kopia ska inte starta av samma tangent, not eller klockslag som originalet.
    c->hotkey.clear();
    c->midi.on = c->clock_on = false;
    for (const auto& ch : src.children) c->children.push_back(clone(ws, *ch));
    return c;
}

static void renumber(Cue& x, int& number) {      // även cuerna i en grupp får egna nummer
    if (!x.number.empty()) x.number = std::to_string(number++);
    for (const auto& ch : x.children) renumber(*ch, number);
}

CuePtr Workspace::duplicate(uint32_t id) {
    auto* list = list_of(id);
    CuePtr src = find(id);
    if (!list || !src) return nullptr;
    CuePtr c = clone(*this, *src);
    int number = std::stoi(next_number());
    renumber(*c, number);
    const int at = index_in_list(id);
    list->insert(list->begin() + at + 1, c);
    dirty = true;
    return c;
}

std::string Workspace::label(uint32_t id) const {
    CuePtr c = id ? find(id) : nullptr;
    if (!c) return "(none)";
    if (c->type == CueType::List) return "List: " + c->name;
    return (c->number.empty() ? std::string() : c->number + " · ") + c->name;
}

std::string Workspace::resolve(const std::string& file) const {
    if (file.empty()) return file;
    fs::path p = u8(file);
    if (p.is_relative() && !path.empty()) p = u8(path).parent_path() / p;
    return str(p.lexically_normal());
}

std::string Workspace::relative(const std::string& file) const {
    if (file.empty() || path.empty()) return file;
    const fs::path base = u8(path).parent_path(), p = u8(file);
    const fs::path rel = p.lexically_relative(base);
    if (rel.empty() || *rel.begin() == "..") return file; // utanför arbetsmappen: behåll hela sökvägen
    // Alltid snedstreck framåt i filen, så att arbetsfilen fungerar på både Windows och Mac.
#if defined(_WIN32)
    return rel.generic_u8string();
#else
    return rel.generic_string();
#endif
}

// ---- JSON ----

static const char* fit_key(Fit f) { return f == Fit::Fill ? "fill" : f == Fit::Stretch ? "stretch" : f == Fit::Native ? "native" : "fit"; }
static Fit fit_from(const std::string& s) { return s == "fill" ? Fit::Fill : s == "stretch" ? Fit::Stretch : s == "native" ? Fit::Native : Fit::Fit; }
static const char* curve_key(Curve c) { return c == Curve::Linear ? "linear" : c == Curve::Exponential ? "exponential" : "s-curve"; }
static Curve curve_from(const std::string& s) { return s == "linear" ? Curve::Linear : s == "exponential" ? Curve::Exponential : Curve::SCurve; }
static const char* cont_key(Continue c) { return c == Continue::AutoContinue ? "auto-continue" : c == Continue::AutoFollow ? "auto-follow" : "none"; }
static Continue cont_from(const std::string& s) { return s == "auto-continue" ? Continue::AutoContinue : s == "auto-follow" ? Continue::AutoFollow : Continue::None; }
static const char* key_key(KeyOut k) { return k == KeyOut::External ? "external" : k == KeyOut::Internal ? "internal" : "off"; }
static const char* type_key(CueType t) {
    switch (t) {
        case CueType::Group: return "group"; case CueType::Audio: return "audio"; case CueType::Video: return "video";
        case CueType::Image: return "image"; case CueType::Text: return "text"; case CueType::Fade: return "fade";
        case CueType::Stop: return "stop"; case CueType::Wait: return "wait"; case CueType::Memo: return "memo"; case CueType::Ndi: return "ndi";
        case CueType::List: return "list";
    }
    return "memo";
}
static CueType type_from(const std::string& s) {
    for (CueType t : {CueType::Group, CueType::Audio, CueType::Video, CueType::Image, CueType::Text, CueType::Fade, CueType::Stop, CueType::Wait, CueType::Memo, CueType::Ndi})
        if (s == type_key(t)) return t;
    return CueType::Memo;
}

static const char* join_key(Join v) { return v == Join::Crossfade ? "crossfade" : v == Join::Above ? "above" : v == Join::Below ? "below" : "default"; }
static Join join_from(const std::string& s) { return s == "crossfade" ? Join::Crossfade : s == "above" ? Join::Above : s == "below" ? Join::Below : Join::Default; }
static const char* second_key(SecondTrigger v) {
    switch (v) {
        case SecondTrigger::Nothing: return "nothing"; case SecondTrigger::Stop: return "stop"; case SecondTrigger::StopNow: return "stop-now";
        case SecondTrigger::Restart: return "restart"; case SecondTrigger::StartAgain: break;
    }
    return "start-again";
}
static SecondTrigger second_from(const std::string& s) {
    for (SecondTrigger v : {SecondTrigger::Nothing, SecondTrigger::Stop, SecondTrigger::StopNow, SecondTrigger::Restart}) if (s == second_key(v)) return v;
    return SecondTrigger::StartAgain;
}
static const char* midi_key(MidiType v) { return v == MidiType::Control ? "control" : v == MidiType::Program ? "program" : "note" ; }

static const char* slide_key(SlideFit v) { return v == SlideFit::Whole ? "whole" : v == SlideFit::Fill ? "fill" : "auto"; }
static const char* group_key(GroupMode v) {
    switch (v) {
        case GroupMode::Together: return "together"; case GroupMode::Playlist: return "playlist"; case GroupMode::FirstEnter: return "first-enter";
        case GroupMode::FirstNext: return "first-next"; case GroupMode::Random: return "random"; case GroupMode::Slideshow: return "slideshow";
    }
    return "together";
}
static GroupMode group_from(const std::string& s) {
    for (GroupMode v : {GroupMode::Playlist, GroupMode::FirstEnter, GroupMode::FirstNext, GroupMode::Random, GroupMode::Slideshow}) if (s == group_key(v)) return v;
    return GroupMode::Together;
}

static json cue_to_json(const Workspace& ws, const Cue& c) {
    json j;
    j["id"] = c.id;
    j["type"] = type_key(c.type);
    j["number"] = c.number;
    j["name"] = c.name;
    if (!c.notes.empty()) j["notes"] = c.notes;
    if (c.color[0] || c.color[1] || c.color[2]) j["color"] = {c.color[0], c.color[1], c.color[2]};
    j["armed"] = c.armed;
    j["pre_wait"] = c.pre_wait;
    j["post_wait"] = c.post_wait;
    j["continue"] = cont_key(c.cont);
    if (c.type == CueType::Audio || c.type == CueType::Video || c.type == CueType::Image) {
        j["file"] = ws.relative(c.file);
    }
    if (c.type == CueType::Ndi) {
        j["ndi_source"] = c.ndi_source; j["ndi_premultiplied"] = c.ndi_premultiplied;
        j["level_db"] = c.level_db; j["pan"] = c.pan;
    } else if (has_audio(c.type)) {
        j["in"] = c.in; j["out"] = c.out; j["loops"] = c.loops; j["audio_track"] = c.audio_track;
        j["level_db"] = c.level_db; j["pan"] = c.pan; j["fade_in"] = c.fade_in;
        if (c.sound_in > 0) j["sound_in"] = c.sound_in;
        if (c.sound_out > 0) j["sound_out"] = c.sound_out;
    }
    if (c.type == CueType::Video) j["hold_last_frame"] = c.hold_last_frame;
    if (is_visual(c.type)) {
        j["output"] = c.output; j["layer"] = c.layer; j["opacity"] = c.opacity; j["fit"] = fit_key(c.fit);
        j["scale"] = c.scale; j["pos"] = {c.pos_x, c.pos_y}; j["rotation"] = c.rotation; j["fade_in"] = c.fade_in;
        if (c.type != CueType::Video) j["duration"] = c.duration;
    }
    if (is_visual(c.type) || has_audio(c.type)) { j["join"] = join_key(c.join); j["crossfade_time"] = c.crossfade_time; }
    if (!c.hotkey.empty()) j["hotkey"] = c.hotkey;
    if (c.midi.on) j["midi"] = {{"type", midi_key(c.midi.type)}, {"channel", c.midi.channel}, {"number", c.midi.number}, {"value", c.midi.value}};
    if (c.clock_on) j["clock"] = {{"time", clock_text(c.clock_time)}, {"days", c.clock_days}};
    if (c.second != SecondTrigger::StartAgain) { j["second_trigger"] = second_key(c.second); j["second_on_release"] = c.second_on_release; }
    if (c.stop_others != Others::None) { j["stop_others"] = c.stop_others == Others::All ? "all" : "list"; j["stop_others_time"] = c.stop_others_time; }
    if (c.duck) j["duck"] = {{"db", c.duck_db}, {"time", c.duck_time}};
    if (c.type == CueType::Text) {
        j["text"] = c.text; j["font"] = c.font; j["font_size"] = c.font_size; j["text_align"] = c.text_align;
        j["text_color"] = {c.text_color[0], c.text_color[1], c.text_color[2], c.text_color[3]};
        j["text_background"] = {c.text_background[0], c.text_background[1], c.text_background[2], c.text_background[3]};
    }
    if (c.type == CueType::Fade) {
        j["target"] = c.target; j["fade_time"] = c.fade_time; j["curve"] = curve_key(c.curve);
        j["fade_level"] = c.fade_level; j["target_level_db"] = c.target_level_db;
        j["fade_opacity"] = c.fade_opacity; j["target_opacity"] = c.target_opacity; j["stop_when_done"] = c.stop_when_done;
        if (c.fade_advanced)
            j["advanced"] = {{"pan", {c.fade_pan, c.target_pan}}, {"scale", {c.fade_scale, c.target_scale}},
                             {"position", {c.fade_position, c.target_x, c.target_y}}, {"rotation", {c.fade_rotation, c.target_rotation}}};
    }
    if (c.type == CueType::Stop) {
        j["target"] = c.target; j["fade_time"] = c.fade_time; j["stop_mode"] = c.stop_mode == StopMode::All ? "all" : "target";
    }
    if (c.type == CueType::Wait) {
        j["wait_time"] = c.wait_time;
        if (c.wait_for_target) { j["wait_for_target"] = true; j["target"] = c.target; }
    }
    if (c.type == CueType::Group) {
        j["expanded"] = c.expanded;
        j["group_mode"] = group_key(c.group_mode);
        j["playlist"] = {{"loop", c.playlist_loop}, {"fade", c.playlist_fade}, {"still", c.playlist_still}};
        if (c.group_mode == GroupMode::Slideshow)
            j["slideshow"] = {{"random", c.slide_random}, {"pairs", c.slide_pairs}, {"zoom", c.slide_zoom}, {"fit", slide_key(c.slide_fit)}};
        json kids = json::array();
        for (const auto& ch : c.children) kids.push_back(cue_to_json(ws, *ch));
        j["children"] = kids;
    }
    return j;
}

template <class T> static void get(const json& j, const char* key, T& out) {
    auto it = j.find(key);
    if (it != j.end() && !it->is_null()) out = it->get<T>();
}

static CuePtr cue_from_json(Workspace& ws, const json& j) {
    auto c = std::make_shared<Cue>();
    get(j, "id", c->id);
    std::string s;
    get(j, "type", s);
    c->type = type_from(s);
    get(j, "number", c->number);
    get(j, "name", c->name);
    get(j, "notes", c->notes);
    if (j.contains("color") && j["color"].is_array() && j["color"].size() == 3)
        for (int i = 0; i < 3; ++i) c->color[i] = j["color"][size_t(i)].get<float>();
    get(j, "armed", c->armed);
    get(j, "pre_wait", c->pre_wait);
    get(j, "post_wait", c->post_wait);
    s.clear(); get(j, "continue", s); c->cont = cont_from(s);
    std::string file;
    get(j, "file", file);
    c->file = ws.resolve(file);
    get(j, "in", c->in); get(j, "out", c->out); get(j, "loops", c->loops); get(j, "audio_track", c->audio_track);
    get(j, "level_db", c->level_db); get(j, "pan", c->pan); get(j, "fade_in", c->fade_in);
    get(j, "sound_in", c->sound_in); get(j, "sound_out", c->sound_out);
    get(j, "hold_last_frame", c->hold_last_frame);
    get(j, "ndi_source", c->ndi_source); get(j, "ndi_premultiplied", c->ndi_premultiplied);
    get(j, "output", c->output); get(j, "layer", c->layer); get(j, "opacity", c->opacity);
    s.clear(); get(j, "fit", s); c->fit = fit_from(s);
    get(j, "scale", c->scale);
    if (j.contains("pos") && j["pos"].is_array() && j["pos"].size() == 2) { c->pos_x = j["pos"][0]; c->pos_y = j["pos"][1]; }
    get(j, "rotation", c->rotation); get(j, "duration", c->duration);
    get(j, "text", c->text); get(j, "font", c->font); get(j, "font_size", c->font_size); get(j, "text_align", c->text_align);
    if (j.contains("text_color") && j["text_color"].size() == 4) for (int i = 0; i < 4; ++i) c->text_color[i] = j["text_color"][size_t(i)];
    if (j.contains("text_background") && j["text_background"].size() == 4) for (int i = 0; i < 4; ++i) c->text_background[i] = j["text_background"][size_t(i)];
    get(j, "target", c->target); get(j, "fade_time", c->fade_time);
    s.clear(); get(j, "curve", s); c->curve = curve_from(s);
    get(j, "fade_level", c->fade_level); get(j, "target_level_db", c->target_level_db);
    get(j, "fade_opacity", c->fade_opacity); get(j, "target_opacity", c->target_opacity); get(j, "stop_when_done", c->stop_when_done);
    s.clear(); get(j, "stop_mode", s); c->stop_mode = s == "all" ? StopMode::All : StopMode::Target;
    if (j.contains("advanced") && j["advanced"].is_object()) {
        const auto& a = j["advanced"];
        c->fade_advanced = true;
        auto part = [&](const char* key, bool& on, std::initializer_list<double*> values) {
            if (!a.contains(key) || !a[key].is_array() || a[key].size() != values.size() + 1) return;
            on = a[key][0];
            size_t n = 1;
            for (double* v : values) *v = a[key][n++];
        };
        part("pan", c->fade_pan, {&c->target_pan});
        part("scale", c->fade_scale, {&c->target_scale});
        part("position", c->fade_position, {&c->target_x, &c->target_y});
        part("rotation", c->fade_rotation, {&c->target_rotation});
    }
    get(j, "wait_time", c->wait_time); get(j, "wait_for_target", c->wait_for_target);
    s.clear(); get(j, "group_mode", s); c->group_mode = group_from(s);
    if (j.contains("playlist") && j["playlist"].is_object()) {
        const auto& p = j["playlist"];
        get(p, "loop", c->playlist_loop); get(p, "fade", c->playlist_fade); get(p, "still", c->playlist_still);
    }
    if (j.contains("slideshow") && j["slideshow"].is_object()) {
        const auto& p = j["slideshow"];
        get(p, "random", c->slide_random); get(p, "pairs", c->slide_pairs); get(p, "zoom", c->slide_zoom);
        c->slide_zoom = std::clamp(c->slide_zoom, 0.0, 1.0);
        s.clear(); get(p, "fit", s); c->slide_fit = s == "whole" ? SlideFit::Whole : s == "fill" ? SlideFit::Fill : SlideFit::Auto;
    }
    get(j, "expanded", c->expanded);
    s.clear(); get(j, "join", s); c->join = join_from(s);
    get(j, "crossfade_time", c->crossfade_time);
    get(j, "hotkey", c->hotkey);
    if (j.contains("midi") && j["midi"].is_object()) {
        const auto& m = j["midi"];
        c->midi.on = true;
        s.clear(); get(m, "type", s);
        c->midi.type = s == "control" ? MidiType::Control : s == "program" ? MidiType::Program : MidiType::NoteOn;
        get(m, "channel", c->midi.channel); get(m, "number", c->midi.number); get(m, "value", c->midi.value);
    }
    if (j.contains("clock") && j["clock"].is_object()) {
        s.clear(); get(j["clock"], "time", s);
        c->clock_on = clock_from_text(s, c->clock_time);
        get(j["clock"], "days", c->clock_days);
    }
    s.clear(); get(j, "second_trigger", s); c->second = second_from(s);
    get(j, "second_on_release", c->second_on_release);
    s.clear(); get(j, "stop_others", s); c->stop_others = s == "all" ? Others::All : s == "list" ? Others::List : Others::None;
    get(j, "stop_others_time", c->stop_others_time);
    if (j.contains("duck") && j["duck"].is_object()) { c->duck = true; get(j["duck"], "db", c->duck_db); get(j["duck"], "time", c->duck_time); }
    if (j.contains("children"))
        for (const auto& k : j["children"]) c->children.push_back(cue_from_json(ws, k));
    if (c->id == 0 || c->id >= 0x7fffffff) c->id = ws.next_id++;
    ws.next_id = std::max(ws.next_id, c->id + 1);
    return c;
}

// ---- urklipp ----

std::string Workspace::copy(const std::vector<CuePtr>& cues, const std::string& show) const {
    const Workspace anywhere;                      // utan plats på disken, så att sökvägarna blir hela
    json list = json::array();
    for (const auto& c : cues) list.push_back(cue_to_json(anywhere, *c));
    return json{{"format", "wlcue-cues"}, {"show", show}, {"cues", list}}.dump(2);
}

bool Workspace::can_paste(const std::string& text) {
    return text.find("\"wlcue-cues\"") != std::string::npos;
}

std::vector<CuePtr> Workspace::paste(const std::string& text, const std::string& show) {
    std::vector<CuePtr> made;
    if (!can_paste(text)) return made;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("cues") || !j["cues"].is_array()) return made;
    std::vector<CuePtr> read;
    try {
        if (j.value("format", "") != "wlcue-cues") return made;
        Workspace other;                           // läses för sig, så att id:na i texten inte påverkar visningen
        for (const auto& c : j["cues"]) read.push_back(cue_from_json(other, c));
    } catch (const std::exception&) { return made; }
    const bool same_show = j.value("show", json()) == json(show);
    int number = std::stoi(next_number());
    std::map<uint32_t, uint32_t> ids;              // gammalt id -> kopians
    std::function<void(const Cue&, const Cue&)> pair = [&](const Cue& from, const Cue& to) {
        ids[from.id] = to.id;
        for (size_t k = 0; k < from.children.size(); ++k) pair(*from.children[k], *to.children[k]);
    };
    for (const auto& c : read) {
        made.push_back(clone(*this, *c));
        pair(*c, *made.back());
        renumber(*made.back(), number);
    }
    // En fade som kopierades med sitt mål gäller kopian av målet. Annars samma mål som förut, om det finns i den här visningen.
    std::function<void(Cue&)> settle = [&](Cue& c) {
        if (const auto it = ids.find(c.target); it != ids.end()) c.target = it->second;
        else if (!same_show || !find(c.target)) c.target = 0;
        if (c.output < 0 || c.output >= int(outputs.size())) c.output = 0;
        for (const auto& ch : c.children) settle(*ch);
    };
    for (const auto& c : made) settle(*c);
    return made;
}

std::string Workspace::to_json() const {
    json j;
    j["format"] = "wlcue";
    j["version"] = lists.size() > 1 ? 2 : 1;       // 0.4.0 och äldre kan bara en lista, och ska säga ifrån i stället för att tappa de andra
    json outs = json::array();
    for (const auto& o : outputs) {
        outs.push_back({{"name", o.name}, {"display", o.display}, {"width", o.width}, {"height", o.height},
                        {"fullscreen", o.fullscreen}, {"enabled", o.enabled},
                        {"background", {o.background[0], o.background[1], o.background[2]}},
                        {"transparent", o.transparent}, {"send_audio", o.send_audio}, {"delay_ms", o.delay_ms},
                        {"ndi", {{"enabled", o.ndi}, {"name", o.ndi_name}, {"rate", o.ndi_rate}, {"straight_alpha", o.ndi_straight}}},
                        {"decklink", {{"device", o.decklink}, {"mode", o.decklink_mode}, {"key", key_key(o.key)}, {"straight_alpha", o.key_straight}}}});
    }
    for (size_t k = 0; k < outputs.size(); ++k) {
        if (!outputs[k].stage) continue;
        json regions = json::array();
        for (const auto& r : outputs[k].regions) {
            json corners = json::array();
            for (const auto& c : r.corner) corners.push_back({c[0], c[1]});
            regions.push_back({{"output", r.output}, {"enabled", r.enabled}, {"rect", {r.x, r.y, r.w, r.h}}, {"corners", corners},
                               {"blend", {r.blend[0], r.blend[1], r.blend[2], r.blend[3]}}, {"gamma", r.gamma}, {"brightness", r.brightness}});
        }
        outs[k]["stage"] = true;
        outs[k]["regions"] = regions;
    }
    j["outputs"] = outs;
    j["settings"] = {{"audio_device", settings.audio_device}, {"master_db", settings.master_db},
                     {"crossfade", settings.crossfade}, {"crossfade_time", settings.crossfade_time}, {"crossfade_stops", settings.crossfade_stops},
                     {"panic_fade", settings.panic_fade}, {"vsync", settings.vsync}};
    auto cues_of = [&](const Cue& l) {
        json list = json::array();
        for (const auto& c : l.children) list.push_back(cue_to_json(*this, *c));
        return list;
    };
    if (lists.size() == 1) {
        j["list"] = {{"id", lists[0]->id}, {"name", lists[0]->name}};
        j["cues"] = cues_of(*lists[0]);
    } else {
        j["lists"] = json::array();
        for (const auto& l : lists) j["lists"].push_back({{"id", l->id}, {"name", l->name}, {"cues", cues_of(*l)}});
    }
    return j.dump(2);
}

bool Workspace::from_json(const std::string& text, std::string& error) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { error = "The file is not a WL Cue workspace"; return false; }
    if (j.value("format", "") != "wlcue") { error = "The file is not a WL Cue workspace"; return false; }
    if (j.value("version", 1) > 2) { error = "The workspace was made by a newer version of WL Cue"; return false; }
    lists.clear();
    const uint32_t shown = current;
    outputs.clear();
    next_id = 1;
    try {
        for (const auto& o : j.value("outputs", json::array())) {
            Output out;
            get(o, "name", out.name); get(o, "display", out.display); get(o, "width", out.width); get(o, "height", out.height);
            get(o, "fullscreen", out.fullscreen); get(o, "enabled", out.enabled);
            if (o.contains("background") && o["background"].size() == 3) for (int i = 0; i < 3; ++i) out.background[i] = o["background"][size_t(i)];
            get(o, "transparent", out.transparent); get(o, "send_audio", out.send_audio);
            get(o, "delay_ms", out.delay_ms);
            out.delay_ms = std::clamp(out.delay_ms, 0.0, Output::MAX_DELAY_MS);
            if (o.contains("ndi")) {
                const auto& n = o["ndi"];
                get(n, "enabled", out.ndi); get(n, "name", out.ndi_name); get(n, "rate", out.ndi_rate); get(n, "straight_alpha", out.ndi_straight);
            }
            if (o.contains("decklink")) {
                const auto& d = o["decklink"];
                std::string key;
                get(d, "device", out.decklink); get(d, "mode", out.decklink_mode); get(d, "key", key); get(d, "straight_alpha", out.key_straight);
                out.key = key == "external" ? KeyOut::External : key == "internal" ? KeyOut::Internal : KeyOut::Off;
            }
            out.width = std::clamp(out.width, 16, 16384);
            out.height = std::clamp(out.height, 16, 16384);
            get(o, "stage", out.stage);
            if (out.stage) out.display = -1;
            if (out.stage && o.contains("regions"))
                for (const auto& v : o["regions"]) {
                    Region r;
                    get(v, "output", r.output); get(v, "enabled", r.enabled); get(v, "gamma", r.gamma); get(v, "brightness", r.brightness);
                    if (v.contains("rect") && v["rect"].size() == 4) { r.x = v["rect"][0]; r.y = v["rect"][1]; r.w = v["rect"][2]; r.h = v["rect"][3]; }
                    if (v.contains("corners") && v["corners"].size() == 4) for (size_t i = 0; i < 4; ++i) for (size_t k = 0; k < 2; ++k) r.corner[i][k] = v["corners"][i].at(k);
                    if (v.contains("blend") && v["blend"].size() == 4) for (size_t i = 0; i < 4; ++i) r.blend[i] = v["blend"][i];
                    r.w = std::clamp(r.w, 16, 16384);
                    r.h = std::clamp(r.h, 16, 16384);
                    r.gamma = std::clamp(r.gamma, 1.0, 4.0);
                    out.regions.push_back(r);
                }
            outputs.push_back(out);
        }
        // Ett område får bara peka på en riktig utgång som finns.
        for (auto& s : outputs)
            s.regions.erase(std::remove_if(s.regions.begin(), s.regions.end(), [&](const Region& r) {
                return r.output < 0 || r.output >= int(outputs.size()) || outputs[size_t(r.output)].stage; }), s.regions.end());
        if (outputs.empty()) outputs.push_back(Output{});
        // En visning som är gjord i en äldre version ska låta och se ut som förut tills man själv slår på det.
        settings.crossfade = settings.crossfade_stops = false;
        if (j.contains("settings")) {
            const auto& s = j["settings"];
            get(s, "audio_device", settings.audio_device); get(s, "master_db", settings.master_db);
            get(s, "crossfade", settings.crossfade); get(s, "crossfade_time", settings.crossfade_time);
            get(s, "crossfade_stops", settings.crossfade_stops);
            get(s, "panic_fade", settings.panic_fade); get(s, "vsync", settings.vsync);
        }
        // Id:n först, så att nya id aldrig krockar med sparade.
        std::function<void(const json&)> scan = [&](const json& list) {
            for (const auto& c : list) {
                next_id = std::max(next_id, c.value("id", 0u) + 1);
                if (c.contains("children")) scan(c["children"]);
            }
        };
        const json one = json::array({{{"id", 0}, {"name", "Main list"}, {"cues", j.value("cues", json::array())}}});
        json all = j.contains("lists") && j["lists"].is_array() && !j["lists"].empty() ? j["lists"] : one;
        if (!j.contains("lists") && j.contains("list")) { all[0]["id"] = j["list"].value("id", 0u); all[0]["name"] = j["list"].value("name", "Main list"); }
        for (const auto& l : all) { next_id = std::max(next_id, l.value("id", 0u) + 1); scan(l.value("cues", json::array())); }
        for (const auto& l : all) {
            const CuePtr made = add_list(l.value("name", "List"));
            if (const uint32_t id = l.value("id", 0u); id > 0 && id < 0x7fffffff) made->id = id;
            for (const auto& c : l.value("cues", json::array())) made->children.push_back(cue_from_json(*this, c));
        }
        current = shown;
        current = list()->id;            // finns listan inte längre visas den första
    } catch (const std::exception& e) {
        error = std::string("The workspace is damaged: ") + e.what();
        if (lists.empty()) add_list("Main list");
        return false;
    }
    dirty = false;
    return true;
}

bool Workspace::save(const std::string& p, std::string& error) {
    const std::string old = path;
    path = p; // relativa sökvägar räknas från den nya platsen
    const std::string text = to_json();
    const fs::path target = u8(p), tmp = u8(p + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
        if (!f) { error = "Could not write " + p; path = old; return false; }
    }
    std::error_code ec;
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(target, ec);
        fs::rename(tmp, target, ec);
        if (ec) { error = "Could not save " + p + ": " + ec.message(); path = old; return false; }
    }
    dirty = false;
    return true;
}

bool Workspace::load(const std::string& p, std::string& error) {
    std::ifstream f(u8(p), std::ios::binary);
    if (!f) { error = "Could not open " + p; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string old = path;
    path = p;
    if (!from_json(ss.str(), error)) { path = old; return false; }
    return true;
}

}
