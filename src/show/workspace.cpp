#include "show/workspace.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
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

CuePtr Workspace::make(CueType type) {
    auto c = std::make_shared<Cue>();
    c->id = next_id++;
    c->type = type;
    if (type != CueType::Memo) c->number = next_number();
    c->name = type_name(type);
    if (type == CueType::Fade) c->name = "Fade";
    if (type == CueType::Stop) c->fade_time = 0;
    return c;
}

CuePtr Workspace::find(uint32_t id) const {
    CuePtr found;
    for_each([&](const CuePtr& c, int) { if (c->id == id) found = c; });
    return found;
}

CuePtr Workspace::parent_of(uint32_t id) const {
    CuePtr found;
    for_each([&](const CuePtr& c, int) {
        for (const auto& ch : c->children) if (ch->id == id) found = c;
    });
    return found;
}

std::vector<CuePtr>* Workspace::list_of(uint32_t id) {
    if (CuePtr p = parent_of(id)) return &p->children;
    for (const auto& c : cues) if (c->id == id) return &cues;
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
    walk(cues, 0);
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
    for (const auto& ch : src.children) c->children.push_back(clone(ws, *ch));
    return c;
}

CuePtr Workspace::duplicate(uint32_t id) {
    auto* list = list_of(id);
    CuePtr src = find(id);
    if (!list || !src) return nullptr;
    CuePtr c = clone(*this, *src);
    if (!c->number.empty()) c->number = next_number();
    const int at = index_in_list(id);
    list->insert(list->begin() + at + 1, c);
    dirty = true;
    return c;
}

std::string Workspace::label(uint32_t id) const {
    CuePtr c = id ? find(id) : nullptr;
    if (!c) return "(none)";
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
    }
    return "memo";
}
static CueType type_from(const std::string& s) {
    for (CueType t : {CueType::Group, CueType::Audio, CueType::Video, CueType::Image, CueType::Text, CueType::Fade, CueType::Stop, CueType::Wait, CueType::Memo, CueType::Ndi})
        if (s == type_key(t)) return t;
    return CueType::Memo;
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
    }
    if (c.type == CueType::Video) j["hold_last_frame"] = c.hold_last_frame;
    if (is_visual(c.type)) {
        j["output"] = c.output; j["layer"] = c.layer; j["opacity"] = c.opacity; j["fit"] = fit_key(c.fit);
        j["scale"] = c.scale; j["pos"] = {c.pos_x, c.pos_y}; j["rotation"] = c.rotation; j["fade_in"] = c.fade_in;
        if (c.type != CueType::Video) j["duration"] = c.duration;
    }
    if (c.type == CueType::Text) {
        j["text"] = c.text; j["font"] = c.font; j["font_size"] = c.font_size; j["text_align"] = c.text_align;
        j["text_color"] = {c.text_color[0], c.text_color[1], c.text_color[2], c.text_color[3]};
        j["text_background"] = {c.text_background[0], c.text_background[1], c.text_background[2], c.text_background[3]};
    }
    if (c.type == CueType::Fade) {
        j["target"] = c.target; j["fade_time"] = c.fade_time; j["curve"] = curve_key(c.curve);
        j["fade_level"] = c.fade_level; j["target_level_db"] = c.target_level_db;
        j["fade_opacity"] = c.fade_opacity; j["target_opacity"] = c.target_opacity; j["stop_when_done"] = c.stop_when_done;
    }
    if (c.type == CueType::Stop) {
        j["target"] = c.target; j["fade_time"] = c.fade_time; j["stop_mode"] = c.stop_mode == StopMode::All ? "all" : "target";
    }
    if (c.type == CueType::Wait) j["wait_time"] = c.wait_time;
    if (c.type == CueType::Group) {
        j["expanded"] = c.expanded;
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
    get(j, "wait_time", c->wait_time);
    get(j, "expanded", c->expanded);
    if (j.contains("children"))
        for (const auto& k : j["children"]) c->children.push_back(cue_from_json(ws, k));
    if (c->id == 0 || c->id >= 0x7fffffff) c->id = ws.next_id++;
    ws.next_id = std::max(ws.next_id, c->id + 1);
    return c;
}

std::string Workspace::to_json() const {
    json j;
    j["format"] = "wlcue";
    j["version"] = 1;
    json outs = json::array();
    for (const auto& o : outputs) {
        outs.push_back({{"name", o.name}, {"display", o.display}, {"width", o.width}, {"height", o.height},
                        {"fullscreen", o.fullscreen}, {"enabled", o.enabled},
                        {"background", {o.background[0], o.background[1], o.background[2]}},
                        {"transparent", o.transparent}, {"send_audio", o.send_audio},
                        {"ndi", {{"enabled", o.ndi}, {"name", o.ndi_name}, {"rate", o.ndi_rate}, {"straight_alpha", o.ndi_straight}}},
                        {"decklink", {{"device", o.decklink}, {"mode", o.decklink_mode}, {"key", key_key(o.key)}, {"straight_alpha", o.key_straight}}}});
    }
    j["outputs"] = outs;
    j["settings"] = {{"audio_device", settings.audio_device}, {"master_db", settings.master_db},
                     {"panic_fade", settings.panic_fade}, {"vsync", settings.vsync}};
    json list = json::array();
    for (const auto& c : cues) list.push_back(cue_to_json(*this, *c));
    j["cues"] = list;
    return j.dump(2);
}

bool Workspace::from_json(const std::string& text, std::string& error) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { error = "The file is not a WL Cue workspace"; return false; }
    if (j.value("format", "") != "wlcue") { error = "The file is not a WL Cue workspace"; return false; }
    if (j.value("version", 1) > 1) { error = "The workspace was made by a newer version of WL Cue"; return false; }
    cues.clear();
    outputs.clear();
    next_id = 1;
    try {
        for (const auto& o : j.value("outputs", json::array())) {
            Output out;
            get(o, "name", out.name); get(o, "display", out.display); get(o, "width", out.width); get(o, "height", out.height);
            get(o, "fullscreen", out.fullscreen); get(o, "enabled", out.enabled);
            if (o.contains("background") && o["background"].size() == 3) for (int i = 0; i < 3; ++i) out.background[i] = o["background"][size_t(i)];
            get(o, "transparent", out.transparent); get(o, "send_audio", out.send_audio);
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
            outputs.push_back(out);
        }
        if (outputs.empty()) outputs.push_back(Output{});
        if (j.contains("settings")) {
            const auto& s = j["settings"];
            get(s, "audio_device", settings.audio_device); get(s, "master_db", settings.master_db);
            get(s, "panic_fade", settings.panic_fade); get(s, "vsync", settings.vsync);
        }
        // Id:n först, så att nya id aldrig krockar med sparade.
        std::function<void(const json&)> scan = [&](const json& list) {
            for (const auto& c : list) {
                next_id = std::max(next_id, c.value("id", 0u) + 1);
                if (c.contains("children")) scan(c["children"]);
            }
        };
        scan(j.value("cues", json::array()));
        for (const auto& c : j.value("cues", json::array())) cues.push_back(cue_from_json(*this, c));
    } catch (const std::exception& e) {
        error = std::string("The workspace is damaged: ") + e.what();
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
