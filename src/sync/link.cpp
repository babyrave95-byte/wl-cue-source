#include "sync/link.h"
#include "app.h"
#include "computer_settings.h"
#include "control/sockets.h"
#include "imgui.h"
#include <algorithm>
#include <functional>

using nlohmann::json;
namespace fs = std::filesystem;

namespace netsync {

// Fält i samma ordning på båda sidor. Läget skickas ofta, så posterna är listor i stället för namngivna fält.
std::string state_to_json(const show::EngineState& s, const std::string& run, bool live, double base) {
    auto values = [](const show::Values& v) { return json::array({v.level_db, v.opacity, v.pan, v.scale, v.pos_x, v.pos_y, v.rotation}); };
    json items = json::array();
    for (const auto& i : s.items) {
        json fades = json::array();
        for (const auto& [serial, from] : i.fades) fades.push_back({serial, values(from)});
        items.push_back({i.serial, i.cue, int(i.state), i.root, i.parent, i.leaving_to, i.slide, i.last_child, i.triggered + base, i.action_start + base, i.paused_at + base, i.paused_total,
                         i.crossfade, i.still, i.mix, i.opacity, i.mate, i.zoom, i.order, i.slot, i.fit, i.jumps,
                         int(i.slideshow) | int(i.chains) << 1 | int(i.follow_fired) << 2 | int(i.child_ended) << 3 | int(i.replaced) << 4 | int(i.media_ended) << 5, i.seeking,
                         values(i.live), i.deck, i.together, i.chain, i.follows, i.current, i.overlap,
                         i.stop_fade, i.stop_fade_start + base, i.stop_from_db, i.stop_from_opacity, i.duck_db, fades});
    }
    json next = json::array();
    for (const auto& n : s.scheduled) next.push_back({n.at + base, n.overlap, n.cue, n.together, n.chain, n.follows, n.beside, n.parent});
    return json{{"#", 1}, {"run", run}, {"live", live}, {"serial", s.serial}, {"next", next}, {"items", items}, {"playhead", s.playhead}, {"list", s.list}, {"standby", s.standby}, {"dealt", s.dealt}}.dump();
}

bool state_from_json(const std::string& text, show::EngineState& s, std::string& run, bool& live) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return false;
    try {
        run = j.at("run"); live = j.at("live");
        s.serial = j.at("serial");
        for (const auto& a : j.at("next")) {
            show::EngineState::Next n;
            n.at = a.at(0); n.overlap = a.at(1); n.cue = a.at(2); n.together = a.at(3); n.chain = a.at(4); n.follows = a.at(5); n.beside = a.at(6); n.parent = a.at(7);
            s.scheduled.push_back(n);
        }
        auto values = [](const json& v, show::Values& out) {
            size_t n = 0;
            for (double show::Values::*p : {&show::Values::level_db, &show::Values::opacity, &show::Values::pan, &show::Values::scale, &show::Values::pos_x, &show::Values::pos_y, &show::Values::rotation}) out.*p = v.at(n++);
        };
        s.playhead = j.at("playhead"); s.list = j.at("list");
        j.at("standby").get_to(s.standby);
        j.at("dealt").get_to(s.dealt);
        for (const auto& a : j.at("items")) {
            show::EngineState::Item i;
            size_t k = 0;
            auto next = [&](auto& v) { a.at(k++).get_to(v); };
            int state = 0, flags = 0;
            next(i.serial); next(i.cue); next(state); next(i.root); next(i.parent); next(i.leaving_to); next(i.slide); next(i.last_child);
            next(i.triggered); next(i.action_start); next(i.paused_at); next(i.paused_total);
            next(i.crossfade); next(i.still); next(i.mix); next(i.opacity); next(i.mate); next(i.zoom); next(i.order); next(i.slot); next(i.fit); next(i.jumps);
            next(flags); next(i.seeking);
            i.state = show::RunState(std::clamp(state, 0, int(show::RunState::Done)));
            i.slideshow = flags & 1; i.chains = flags & 2; i.follow_fired = flags & 4;
            i.child_ended = flags & 8; i.replaced = flags & 16; i.media_ended = flags & 32;
            values(a.at(k++), i.live);
            next(i.deck); next(i.together); next(i.chain); next(i.follows); next(i.current); next(i.overlap);
            next(i.stop_fade); next(i.stop_fade_start); next(i.stop_from_db); next(i.stop_from_opacity); next(i.duck_db);
            for (const auto& f : a.at(k++)) { i.fades.emplace_back(); i.fades.back().first = f.at(0); values(f.at(1), i.fades.back().second); }
            s.items.push_back(std::move(i));
        }
    } catch (const std::exception&) { return false; }
    return true;
}

// Går igenom alla cuer i en visning som JSON.
static void each_cue(json& list, const std::function<void(json&)>& fn) {
    if (!list.is_array()) return;
    for (auto& c : list) { fn(c); if (c.contains("children")) each_cue(c["children"], fn); }
}
static void each_cue_in_show(json& j, const std::function<void(json&)>& fn) {
    if (j.contains("cues")) each_cue(j["cues"], fn);
    if (j.contains("lists")) for (auto& l : j["lists"]) if (l.contains("cues")) each_cue(l["cues"], fn);
}

// Det hos en utgång som hör till datorn: skärmen och korten. Storleken och mappningen hör till visningen.

void Link::init(const std::string& test_file) {
    file_ = test_file;
    json j;
    if (file_.empty()) j = load_computer_settings("computers.json");
    else { std::ifstream f(fs::u8path(file_), std::ios::binary); j = json::parse(f, nullptr, false); if (!j.is_object()) j = json::object(); }
    Config c;
    const std::string role = j.value("role", "");
    c.role = role == "main" ? Role::Main : role == "follower" ? Role::Follower : Role::Alone;
    c.id = j.value("id", ""); c.name = j.value("name", ""); c.token = j.value("token", "");
    c.port = std::clamp(j.value("port", 4880), 1, 65535);
    c.host = j.value("host", ""); c.folder = j.value("folder", "");
    if (j.contains("allowed") && j["allowed"].is_array())
        for (const auto& a : j["allowed"]) if (a.is_object()) c.allowed.push_back({a.value("id", ""), a.value("name", ""), a.value("token", ""), a.value("backup", false), a.value("edit", false)});
    c.prepare = j.value("prepare", false) && c.role == Role::Follower;
    if (j.contains("local") && j["local"].is_object()) for (const auto& [name, path] : j["local"].items()) if (path.is_string()) c.local[name] = path;
    outputs_ = j.contains("outputs") && j["outputs"].is_object() ? j["outputs"].dump() : "{}";
    if (c.id.empty() || c.token.empty()) { c.id = random_id(8); c.token = random_id(24); }
    if (c.name.empty()) {
        control::init_sockets();
        char host[256] = "";
        gethostname(host, sizeof host - 1);
        c.name = host;
        c.name = c.name.substr(0, c.name.find('.'));
        if (c.name.empty()) c.name = "WL Cue";
    }
    if (c.folder.empty()) {
        std::string home;
#if defined(_WIN32)
        if (const wchar_t* h = _wgetenv(L"USERPROFILE")) home = (fs::path(h) / "Videos").u8string();
#elif defined(__APPLE__)
        if (const char* h = std::getenv("HOME")) home = std::string(h) + "/Movies";
#else
        if (const char* h = std::getenv("HOME")) home = h;
#endif
        c.folder = (fs::u8path(home) / "WL Cue").u8string();
    }
    run_ = random_id(4);
    group_.start(Config(c));
}

void Link::save() {
    const Config c = config();
    json allowed = json::array();
    for (const auto& k : c.allowed) allowed.push_back({{"id", k.id}, {"name", k.name}, {"token", k.token}, {"backup", k.backup}, {"edit", k.edit}});
    const json j{{"role", c.role == Role::Main ? "main" : c.role == Role::Follower ? "follower" : "alone"}, {"id", c.id}, {"name", c.name}, {"token", c.token},
                 {"port", c.port}, {"host", c.host}, {"folder", c.folder}, {"allowed", allowed}, {"prepare", c.prepare}, {"local", c.local}, {"outputs", json::parse(outputs_, nullptr, false)}};
    if (file_.empty()) save_computer_settings("computers.json", j);
    else { std::ofstream f(fs::u8path(file_), std::ios::binary | std::ios::trunc); f << j.dump(2) << "\n"; }
}

bool Link::set_config(App& app, const Config& wanted) {
    Config c = wanted;
    if (preparing_) { keep_draft(app); preparing_ = false; app.ws.dirty = false; if (c.role != Role::Follower) c.prepare = false; else started_ = false; own_known_ = true; }
    if (c.role == Role::Follower && !following() && app.ws.dirty) return false;
    if (following() && c.role != Role::Follower) {
        // Tillbaka till den egna visningen.
        app.engine->follow(nullptr, nullptr);
        const std::string own = own_known_ ? own_show_ : "";
        own_known_ = false;
        app.new_workspace();
        if (!own.empty()) app.open_workspace(own);
    }
    if (c.role == Role::Follower && !following() && !own_known_) { own_show_ = app.ws.path; own_known_ = true; }
    Config n = c;
    if (n.role != Role::Follower) n.local.clear();
    base_ = 0;
    group_.start(n);
    started_ = false;
    save();
    return true;
}

void Link::begin(App& app) {
    started_ = true;
    sent_show_.clear();
    show_.clear();
    main_run_.clear();
    next_show_ = next_report_ = 0;
    live_ = -1;
    if (config().role == Role::Main) group_.set_clock([&app, b = base_] { return app.mixer.now() + b; });
    base_show_ = flying_ = nullptr;
    latest_.clear();
    waiting_edit_ = latest_edit_ = pending_edit_ = 0;
    unsent_ = 0;
    behind_ = false;
    touched_.clear();
    playing_.clear();
    counted_edits_ = ~uint64_t(0);
    own_ids_ = 0x100000u + uint32_t(std::stoul(random_id(4), nullptr, 16)) % 0x50000000u;
    if (group_.role() == Role::Follower) {
        preparing_ = config().prepare;
        if (!own_known_) { own_show_ = app.ws.path; own_known_ = true; }
        app.select(0);
        app.undo.clear();
        app.redo.clear();
        if (preparing_) {
            app.engine->follow(nullptr, nullptr);
            app.engine->remote = nullptr;
            app.outputs.set_live(false);
            // Det som var förberett när programmet stängdes
            std::ifstream f(fs::u8path(draft_file()), std::ios::binary);
            const json d = f ? json::parse(f, nullptr, false) : json();
            show::Workspace next;
            if (d.is_object() && d.contains("base") && d.contains("mine") && read_show(app, d["mine"], next)) { base_show_ = d["base"]; use_show(app, std::move(next), true); draft_kept_ = true; }
        } else { app.engine->follow([this] { return group_.main_now(); }, shown_here(app)); hook(app); }
    }
}

std::function<bool(const show::Cue&)> Link::shown_here(App& app) const {
    return [&app](const show::Cue& c) {
        const auto& outs = app.ws.outputs;
        auto shown = [&](int o) {
            if (o < 0 || o >= int(outs.size())) return false;
            const auto& out = outs[size_t(o)];
            return out.enabled && (out.display >= 0 || out.ndi || !out.decklink.empty());
        };
        if (c.output < 0 || c.output >= int(outs.size())) return false;
        const auto& out = outs[size_t(c.output)];
        if (!out.stage) return shown(c.output);
        return out.enabled && std::any_of(out.regions.begin(), out.regions.end(), [&](const auto& r) { return r.enabled && shown(r.output); });
    };
}

// Klockan och numren fortsätter där huvuddatorn var, så att de andra datorerna inte märker något annat än en ny adress.
void Link::take_over(App& app) {
    if (!following() || !group_.is_backup() || main_run_.empty()) return;
    Config c = config();
    const auto members = group_.members();
    group_.say_take_over();
    const std::string run = main_run_;
    base_ = app.engine->take_over();
    run_ = run;
    c.role = Role::Main;
    c.allowed = members;
    // Den gamla huvuddatorn, som ligger sist, blir reserv när den kommer tillbaka.
    if (!c.allowed.empty()) c.allowed.back().backup = true;
    // Filerna behåller sina namn, så att ingen behöver hämta dem igen.
    names_.clear();
    app.ws.for_each([&](const show::CuePtr& q, int) {
        if (q->file.empty()) return;
        const std::string name = fs::u8path(q->file).filename().u8string();
        const auto l = std::find_if(c.local.begin(), c.local.end(), [&](const auto& k) { return k.second == q->file; });
        names_[q->file] = l != c.local.end() ? l->first : name;
    });
    c.local.clear();
    own_known_ = false;
    app.ws.path.clear();                         // Save frågar var visningen ska ligga
    app.ws.dirty = true;
    ++app.show_serial;
    group_.start(c);
    begin(app);
    save();
    app.update_title();
    app.set_status("This is now the main computer");
}

void Link::step_down(App& app, const std::string& host) {
    own_show_ = app.ws.path;
    own_known_ = true;
    if (app.ws.dirty) {                          // osparat arbete får inte försvinna
        std::string error;
        char when[40] = "";
        const std::time_t t = std::time(nullptr);
        std::strftime(when, sizeof when, "%Y-%m-%d %H.%M.%S", std::localtime(&t));
        std::error_code ec;
        fs::create_directories(fs::u8path(config().folder), ec);
        const std::string path = (fs::u8path(config().folder) / fs::u8path("Before handover " + std::string(when) + ".wlcue")).u8string();
        if (app.ws.save(path, error)) own_show_ = path;
    }
    Config c = config();
    c.role = Role::Follower;
    c.host = host;
    c.local.clear();
    for (const auto& [path, name] : names_) c.local[name] = path;
    const std::string run = run_;
    const double before = base_;
    app.end_edit();
    app.undo.clear();
    app.redo.clear();
    group_.start(c);
    started_ = true;
    app.engine->follow([this, &app, before] { return group_.clock_ready() ? group_.main_now() : app.mixer.now() + before; }, shown_here(app), true);
    hook(app);
    base_show_ = flying_ = nullptr;
    if (before != 0) app.engine->shift_times(before);
    main_run_ = run;
    show_ = "-";
    live_ = app.outputs.live();
    base_ = 0;
    run_ = random_id(4);
    save();
    app.set_status("Another computer has taken over. This one follows it now.");
}

bool Link::read_show(App& app, json j, show::Workspace& next) {
    if (!j.is_object()) return false;
    // Skärmarna och ljudkortet är den här datorns egna.
    const json mine = json::parse(outputs_, nullptr, false);
    if (j.contains("outputs") && j["outputs"].is_array())
        for (auto& o : j["outputs"]) {
            const std::string name = o.value("name", "");
            if (mine.is_object() && mine.contains(name)) for (const auto& [k, v] : mine[name].items()) o[k] = v;
            else { if (o.contains("ndi")) o["ndi"]["enabled"] = false; if (o.contains("decklink")) o["decklink"]["device"] = ""; }
        }
    if (j.contains("settings")) { j["settings"]["audio_device"] = app.ws.settings.audio_device; j["settings"]["vsync"] = app.ws.settings.vsync; }
    // En väg någon annanstans på disken har inget här att göra.
    each_cue_in_show(j, [](json& c) { if (c.contains("file") && c["file"].is_string() && !safe_name(c["file"].get<std::string>())) c["file"] = ""; });
    std::string error;
    const Config here = config();
    next.path = (fs::u8path(here.folder) / "Show.wlcue").u8string();
    next.current = app.ws.current;
    if (!next.from_json(j.dump(), error)) { app.set_status(error); return false; }
    // Finns filen någon annanstans på den här datorn används den, i stället för en kopia.
    next.for_each([&](const show::CuePtr& c, int) {
        if (c->file.empty()) return;
        const std::string name = fs::u8path(c->file).filename().u8string();
        const auto l = here.local.find(name);
        std::error_code ec;
        if (l != here.local.end() && !fs::exists(fs::u8path(c->file), ec)) c->file = l->second;
        names_[c->file] = name;
    });
    return true;
}

void Link::use_show(App& app, show::Workspace&& next, bool forget_undo) {
    const uint32_t playhead = app.engine->playhead;
    own_ids_ = std::max(own_ids_, app.ws.next_id >= own_ids_ && app.ws.next_id < own_ids_ + 0x10000 ? app.ws.next_id : 0);
    app.ws = std::move(next);
    if (group_.may_edit() || preparing_) app.ws.next_id = own_ids_;
    app.ws.dirty = false;
    app.end_edit_quietly();
    if (forget_undo) { app.undo.clear(); app.redo.clear(); }
    for (auto it = app.picked.begin(); it != app.picked.end();) it = app.ws.find(*it) ? std::next(it) : app.picked.erase(it);
    if (!app.ws.find(app.selected)) app.select(0);
    app.engine->rebind();
    app.engine->forget_prepared();
    if (preparing_) app.engine->set_playhead(playhead && app.ws.find(playhead) ? playhead : app.ws.cues().empty() ? 0 : app.ws.cues().front()->id);
    app.update_title();
}

void Link::apply_show(App& app, const std::string& text) {
    show::Workspace next;
    if (read_show(app, json::parse(text, nullptr, false), next)) use_show(app, std::move(next), true);
}

json Link::named(App& app, const show::Workspace& ws, std::vector<File>* files) {
    json j = json::parse(ws.to_json(), nullptr, false);
    std::vector<std::string> paths;
    each_cue_in_show(j, [&](json& c) { if (c.contains("file") && c["file"].is_string()) paths.push_back(ws.resolve(c["file"])); });
    const auto list = name_files(paths, names_);
    if (files) *files = list;
    if (group_.role() == Role::Follower) {
        // Nya filer ligger kvar där de är på den här datorn. Platsen måste finnas även efter en omstart.
        const Config c = config();
        auto local = c.local;
        const fs::path folder = fs::u8path(c.folder);
        for (const auto& f : list) if (fs::u8path(f.path).parent_path() != folder) local[f.name] = f.path;
        group_.set_local(local);
    }
    each_cue_in_show(j, [&](json& c) {
        if (!c.contains("file") || !c["file"].is_string()) return;
        const auto it = names_.find(ws.resolve(c["file"]));
        c["file"] = it == names_.end() ? "" : it->second;
    });
    return j;
}

// ---------- extra dator ----------

void Link::hook(App& app) {
    app.engine->remote = [this](const show::Engine::Order& o) {
        if (controls()) group_.order(json{{"type", "order"}, {"what", o.what}, {"cues", o.cues}, {"serial", o.serial}, {"value", o.value}}.dump());
    };
}

void Link::order_live(bool on) { group_.order(json{{"type", "order"}, {"what", "live"}, {"value", on ? 1 : 0}}.dump()); }

void Link::order_save() { group_.order(json{{"type", "order"}, {"what", "save"}}.dump()); }

std::string Link::draft_file() const { return (fs::u8path(config().folder) / ".prepared.json").u8string(); }

bool Link::touches_playing() const { return std::any_of(touched_.begin(), touched_.end(), [&](uint32_t id) { return playing_.count(id) > 0; }); }

bool Link::set_prepare(App& app, bool on, bool discard) {
    if (group_.role() != Role::Follower || on == preparing_) return true;
    if (on && (!controls() || group_.is_backup() || sending() || unsent_)) return false;
    if (!on) {
        count_changes(app);
        if (sending() || (unsent_ && !discard)) return false;
        std::error_code ec;
        fs::remove(fs::u8path(draft_file()), ec);
        draft_kept_ = false;
    }
    group_.set_prepare(on);
    const std::string text = latest_.empty() ? show_ : latest_;
    if (on) {
        preparing_ = true;
        app.engine->follow(nullptr, nullptr);
        app.engine->remote = nullptr;
        app.outputs.set_live(false);
        app.engine->rebind();
        app.engine->set_playhead(app.ws.cues().empty() ? 0 : app.ws.cues().front()->id);
        app.undo.clear();
        app.redo.clear();
        app.set_status("You work on a copy now. Nothing is seen on the main computer until you send it.");
    } else {
        preparing_ = false;
        begin(app);
        show_ = text;
        if (!text.empty()) rebase(app, text);
    }
    save();
    return true;
}

void Link::rebase(App& app, const std::string& text) {
    const json theirs = json::parse(text, nullptr, false);
    show::Workspace next;
    if (!read_show(app, theirs, next)) return;
    const json fresh = named(app, next);
    behind_ = false;
    latest_.clear();
    counted_edits_ = ~uint64_t(0);
    if (base_show_.is_null()) { base_show_ = fresh; use_show(app, std::move(next), true); return; }
    const json mine = named(app, app.ws), own = changes_between(base_show_, mine);
    json both = fresh;
    if (change_count(own)) {
        if (const std::string error = apply_changes(both, own); !error.empty()) { app.set_status(error); latest_ = text; behind_ = true; return; }
        show::Workspace merged;
        if (!read_show(app, both, merged)) return;
        next = std::move(merged);
    }
    base_show_ = fresh;
    if (!change_count(changes_between(mine, both))) { app.engine->forget_prepared(); return; }       // bara det egna, eller en fil som har kommit fram
    use_show(app, std::move(next), true);
}

void Link::count_changes(App& app) {
    if (base_show_.is_null()) return;
    counted_edits_ = app.edits;
    const json c = changes_between(base_show_, named(app, app.ws));
    unsent_ = change_count(c);
    touched_ = changed_cues(c);
}

void Link::keep_draft(App& app) {
    if (!preparing_ || base_show_.is_null()) return;
    count_changes(app);
    std::error_code ec;
    const fs::path to = fs::u8path(draft_file()), part = fs::u8path(draft_file() + ".part");
    if (!unsent_) { if (draft_kept_) fs::remove(to, ec); draft_kept_ = false; return; }
    fs::create_directories(to.parent_path(), ec);
    { std::ofstream f(part, std::ios::binary | std::ios::trunc); f << json{{"base", base_show_}, {"mine", named(app, app.ws)}}.dump(-1, ' ', false, json::error_handler_t::replace); }
    fs::rename(part, to, ec);
    if (ec) { fs::remove(to, ec); fs::rename(part, to, ec); }
    draft_kept_ = true;
}

void Link::deliver(App& app) {
    if (sending() || base_show_.is_null() || !group_.may_edit()) return;
    app.end_edit();
    std::vector<File> files, needed;
    const json mine = named(app, app.ws, &files);
    json c = changes_between(base_show_, mine);
    if (!change_count(c)) return;
    std::set<std::string> names;
    each_file(c, [&](json& f) { names.insert(f.get<std::string>()); });
    for (const auto& f : files) if (names.count(f.name)) needed.push_back(f);
    flying_ = mine;
    if (app.status.rfind("Not sent", 0) == 0) app.set_status("Sending again");
    group_.send_edit(c.dump(-1, ' ', false, json::error_handler_t::replace), needed);
}

void Link::send(App& app) { if (preparing_) deliver(app); }

void Link::catch_up(App& app) { if (preparing_ && !sending() && !latest_.empty()) { app.end_edit(); rebase(app, std::string(latest_)); } }

void Link::update_edits(App& app) {
    const double t = ImGui::GetTime();
    Group::Sent sent;
    if (group_.take_sent(sent)) {
        if (sent.ok) {
            if (!sent.renamed.empty()) {
                auto local = config().local;
                each_cue_in_show(flying_, [&](json& c) { if (c.contains("file")) if (const auto r = sent.renamed.find(c["file"].get<std::string>()); r != sent.renamed.end()) c["file"] = r->second; });
                for (auto& [path, name] : names_) if (const auto r = sent.renamed.find(name); r != sent.renamed.end()) { local[r->second] = path; name = r->second; }
                group_.set_local(local);
            }
            base_show_ = std::move(flying_);
            waiting_edit_ = sent.edit;
            if (preparing_) app.set_status("Sent to " + group_.status().main_name);
        } else {
            app.set_status("Not sent: " + sent.error);
            next_edit_ = t + 3;
        }
        flying_ = nullptr;
        counted_edits_ = ~uint64_t(0);
    }
    // Den nya visningen är här, med det som skickades.
    if (waiting_edit_ && latest_edit_ >= waiting_edit_ && !latest_.empty()) { waiting_edit_ = 0; rebase(app, std::string(latest_)); }
    const bool busy = ImGui::IsAnyMouseDown() || !app.undo_pending.empty();
    if (app.edits == counted_edits_ || t < next_edit_ || busy || base_show_.is_null()) return;
    next_edit_ = t + 0.25;
    if (preparing_) { keep_draft(app); counted_edits_ = app.edits; }
    else if (controls() && !sending()) { count_changes(app); if (unsent_) { deliver(app); counted_edits_ = ~uint64_t(0); } }
}

// ---------- huvuddatorn tar emot ----------

void Link::take_edits(App& app) {
    std::string text;
    while (group_.take_order(text)) {
        const json j = json::parse(text, nullptr, false);
        try {
            show::Engine::Order o{j.at("what").get<std::string>(), j.value("cues", std::vector<uint32_t>()), j.value("serial", uint64_t(0)), j.value("value", 0.0)};
            if (o.what == "live") app.outputs.set_live(o.value != 0);
            else if (o.what == "save") {
                if (app.ws.path.empty()) app.set_status("Another computer wants to save. Save the show here once first.");
                else app.save_workspace(false);
            }
            else app.engine->obey(o);
        } catch (const std::exception&) {}
    }
    // Inte medan någon här drar i ett reglage eller skriver.
    if (pending_edit_ || ImGui::IsAnyMouseDown() || !app.undo_pending.empty()) return;
    Group::Edit e;
    if (!group_.take_edit(e)) return;
    json changes = json::parse(e.changes, nullptr, false), show = json::parse(app.ws.to_json(), nullptr, false);
    std::string error;
    if (!changes.is_object()) error = "The changes could not be read";
    else {
        each_file(changes, [&](json& f) {
            const std::string name = f.get<std::string>();
            if (name.empty()) return;
            const auto got = e.files.find(name);
            if (got != e.files.end()) { f = got->second; names_.emplace(got->second, name); return; }
            const auto known = std::find_if(names_.begin(), names_.end(), [&](const auto& n) { return n.second == name; });
            f = known == names_.end() ? "" : known->first;
        });
        error = apply_changes(show, changes);
    }
    show::Workspace test;
    if (error.empty()) test.from_json(show.dump(-1, ' ', false, json::error_handler_t::replace), error);      // hellre nej än en halv visning
    if (!error.empty()) { group_.edit_done(e.id, error); return; }
    const uint32_t ids = app.ws.next_id;
    app.replace_show(show.dump(-1, ' ', false, json::error_handler_t::replace));
    app.ws.next_id = ids;                        // den extra datorns nya cuer har egna, höga nummer
    pending_edit_ = e.id;
    app.set_status(e.from + " changed the show");
}

void Link::keep_outputs(App& app) {
    const json show = json::parse(app.ws.to_json(), nullptr, false);
    json all = json::parse(outputs_, nullptr, false);
    for (const auto& o : show.value("outputs", json::array())) all[o.value("name", "")] = hardware_of(o);
    const std::string s = all.dump();
    if (s == outputs_) return;
    outputs_ = s;
    save();
    app.engine->prepare_around_playhead();
}

void Link::update(App& app) {
    if (group_.role() == Role::Alone) return;
    if (!started_) begin(app);
    if (std::string host; group_.take_step_down(host)) { step_down(app, host); return; }
    if (group_.config_changed()) save();
    if (group_.role() == Role::Main) { take_edits(app); return; }
    app.ws.dirty = false;                        // inget här är ens eget, och det förberedda sparas av sig självt
    update_edits(app);
    std::string text;
    if (const std::string f = group_.take_in_use(); !f.empty()) app.engine->let_go(f);
    if (group_.take_show(text, &latest_edit_)) {
        const bool arrived = text == show_;      // samma visning, men en fil har kommit fram
        show_ = latest_ = text;
        if (preparing_ && !base_show_.is_null() && !waiting_edit_) {
            if (arrived) app.engine->forget_prepared();
            show::Workspace theirs;
            if (flying_.is_null() && read_show(app, json::parse(text, nullptr, false), theirs)) {
                behind_ = change_count(changes_between(base_show_, named(app, theirs))) > 0;
                if (!behind_) latest_.clear();
            }
        } else if (flying_.is_null() && (!waiting_edit_ || latest_edit_ >= waiting_edit_)) { waiting_edit_ = 0; if (app.undo_pending.empty()) rebase(app, text); }
    }
    // Väntade på att någon skulle släppa ett reglage
    if (!preparing_ && !latest_.empty() && flying_.is_null() && !waiting_edit_ && app.undo_pending.empty()) rebase(app, std::string(latest_));
    if (show_.empty()) return;
    if (group_.clock_ready() && group_.take_state(text)) {
        show::EngineState s;
        std::string run;
        bool live = false;
        if (state_from_json(text, s, run, live)) {
            if (run != main_run_) {              // huvuddatorn har startat om: numren börjar från början
                const bool first = main_run_.empty();
                if (preparing_) { main_run_ = run; waiting_edit_ = 0; return; }
                started_ = false;
                const std::string had = show_;
                begin(app);
                main_run_ = run;
                show_ = had;
                rebase(app, had);
                if (!first) app.set_status("The main computer was restarted");
            }
            playing_.clear();
            for (const auto& i : s.items) playing_.insert(i.cue);
            if (preparing_) return;
            if (int(live) != live_) { live_ = live; app.outputs.set_live(live); }
            if (s.list != app.ws.current && app.ws.find(s.list)) app.ws.current = s.list;
            app.engine->mirror(std::move(s));
        }
    }
    const double t = ImGui::GetTime();
    if (t < next_report_) return;
    next_report_ = t + 0.5;
    keep_outputs(app);
    group_.report(app.perf.snap.ui_fps, app.perf.snap.video_dropped, app.outputs.live());
}

void Link::publish(App& app) {
    if (group_.role() != Role::Main) return;
    const auto state = app.engine->state();
    group_.set_busy(!state.items.empty());
    group_.set_state(state_to_json(state, run_, app.outputs.live(), base_));
    const double t = ImGui::GetTime();
    if (!pending_edit_ && (t < next_show_ || ImGui::IsAnyMouseDown())) return;       // inte mitt i ett drag
    // Att skriva ut en stor visning tar flera millisekunder: bara när något har ändrats, och ibland när inget spelar.
    const bool changed = app.edits != sent_edits_ || app.show_serial != sent_serial_ || sent_show_.empty();
    if (!changed && !pending_edit_ && (!state.items.empty() || t < next_look_)) return;
    sent_edits_ = app.edits;
    sent_serial_ = app.show_serial;
    next_show_ = t + 0.4;
    next_look_ = t + 5;
    std::string text = app.ws.to_json();
    const std::string key = text + "\n" + app.ws.path;
    if (key == sent_show_ && !pending_edit_) return;
    sent_show_ = key;
    std::vector<File> files;
    const json j = named(app, app.ws, &files);
    group_.set_show(j.dump(-1, ' ', false, json::error_handler_t::replace), files, pending_edit_);
    if (pending_edit_) { group_.edit_done(pending_edit_, ""); pending_edit_ = 0; }
}

}
