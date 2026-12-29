#include "control/remote.h"
#include "app.h"
#include "media/probe.h"
#include <nlohmann/json.hpp>
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>

using nlohmann::json;
using show::CuePtr;
using show::CueType;
using show::RunState;

namespace control {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Så gammalt får ett kommando vara. Står programmet still (en filruta är öppen) ska ett GO inte komma långt efteråt.
static constexpr auto TOO_OLD = milliseconds(1500);

// Filnamn och felmeddelanden kan innehålla ogiltig UTF-8, och det får inte stoppa länken.
static std::string text(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

static const char* access_key(Access a) { return a == Access::Off ? "off" : a == Access::Network ? "network" : "computer"; }

static std::filesystem::path config_path() {
    char* dir = SDL_GetPrefPath("Widelane", "WL Cue");
    if (!dir) return {};
    const std::string s = dir;
    SDL_free(dir);
    return std::filesystem::u8path(s) / "companion.json";
}

void Remote::init(int port_override) {
    if (port_override > 0) {
        temporary_ = true;
        config_.port = port_override;
    } else {
        std::ifstream f(config_path(), std::ios::binary);
        const json j = f ? json::parse(f, nullptr, false) : json();
        if (j.is_object()) {
            if (j.contains("access") && j["access"].is_string())
                for (Access a : {Access::Off, Access::ThisComputer, Access::Network}) if (j["access"] == access_key(a)) config_.access = a;
            if (j.contains("port") && j["port"].is_number_integer()) config_.port = std::clamp(j["port"].get<int>(), 1, 65535);
        }
    }
    restart();
}

void Remote::set_config(const Config& c) {
    config_ = c;
    if (!temporary_) {
        std::ofstream f(config_path(), std::ios::binary | std::ios::trunc);
        f << json{{"access", access_key(c.access)}, {"port", c.port}}.dump(2) << "\n";
    }
    restart();
}

void Remote::restart() {
    server_.start(config_.access, config_.port, text({{"type", "hello"}, {"protocol", 1}, {"app", "WL Cue"}, {"version", WLCUE_VERSION}}));
}

// ---------- kommandon ----------

static double number(const json& a, const char* key) {
    const auto it = a.find(key);
    if (it == a.end() || !it->is_number() || !std::isfinite(it->get<double>())) throw std::runtime_error(std::string(key) + " must be a number");
    return it->get<double>();
}

// on: true, false eller "toggle"
static bool on_off(const json& a, bool now) {
    const auto it = a.find("on");
    if (it != a.end() && it->is_boolean()) return it->get<bool>();
    if (it != a.end() && *it == "toggle") return !now;
    throw std::runtime_error("on must be true, false or toggle");
}

static std::string trimmed(const std::string& s) {
    const size_t from = s.find_first_not_of(' ');
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(' ') - from + 1);
}

// Alla cuer i en lista, även de i grupper.
static void walk(const CuePtr& list, const std::function<void(const CuePtr&, int)>& fn, int depth = 0) {
    for (const auto& c : list->children) { fn(c, depth); walk(c, fn, depth + 1); }
}

// Listan med ett visst namn. "#12" är listan med id 12, och en siffra är listans plats bland flikarna.
static CuePtr list_named(const App& app, const json& a) {
    const auto it = a.find("list");
    if (it == a.end() || !it->is_string()) throw std::runtime_error("list must be the name of a cue list");
    const std::string s = trimmed(it->get<std::string>());
    for (const auto& l : app.ws.lists) if (s[0] == '#' ? s == "#" + std::to_string(l->id) : s == trimmed(l->name)) return l;
    for (size_t k = 0; k < app.ws.lists.size(); ++k) if (s == std::to_string(k + 1)) return app.ws.lists[k];
    throw std::runtime_error("There is no cue list " + s);
}

// Cuen med ett visst nummer. "#12" är cuen med id 12, för cuer utan nummer. "Lista/3" är cue 3 i den listan, när flera listor har samma nummer.
static CuePtr cue_of(const App& app, const json& a) {
    const auto it = a.find("cue");
    if (it == a.end() || !it->is_string()) throw std::runtime_error("cue must be a cue number");
    const std::string s = trimmed(it->get<std::string>());
    CuePtr found;
    app.ws.for_each([&](const CuePtr& c, int) {
        if (!found && !s.empty() && (s[0] == '#' ? s == "#" + std::to_string(c->id) : s == c->number)) found = c;
    });
    for (const auto& l : app.ws.lists) {
        const std::string name = trimmed(l->name) + "/";
        if (found || s.size() <= name.size() || s.compare(0, name.size(), name) != 0) continue;
        walk(l, [&](const CuePtr& c, int) { if (!found && s.substr(name.size()) == c->number) found = c; });
    }
    if (!found) throw std::runtime_error("There is no cue " + s);
    return found;
}

// Allt som en cue spelar just nu. För en grupp även det som gruppen har startat.
static std::vector<show::InstancePtr> playing(const show::Engine& eng, const CuePtr& cue) {
    std::vector<show::InstancePtr> out;
    std::vector<uint64_t> serials;
    for (const auto& i : eng.instances())
        if (i->state != RunState::Done && i->cue->id == cue->id) { out.push_back(i); serials.push_back(i->serial); }
    for (size_t k = 0; k < serials.size(); ++k)
        for (const auto& i : eng.instances())
            if (i->state != RunState::Done && i->parent_group == serials[k]) { out.push_back(i); serials.push_back(i->serial); }
    return out;
}

static bool any_in(const show::Engine& eng, RunState s) {
    return std::any_of(eng.instances().begin(), eng.instances().end(), [&](const auto& i) { return i->state == s; });
}

static void run(App& app, const std::string& cmd, const json& a, Clock::time_point& last_master) {
    show::Engine& eng = *app.engine;
    if (cmd == "go") {
        if (!eng.playhead) throw std::runtime_error("No cue is standing by");
        eng.go();
    }
    else if (cmd == "stopAll") app.panic();
    else if (cmd == "stopNow") { eng.stop_all(0); app.set_status("Stopped everything"); }
    else if (cmd == "pauseAll") {
        // on = pausat läge. Växla gör som tangenten P.
        if (on_off(a, !any_in(eng, RunState::Running))) eng.pause_all(); else eng.resume_all();
    }
    else if (cmd == "standby.move") { eng.move_playhead(int(std::clamp(number(a, "by"), -10000.0, 10000.0))); app.select(eng.playhead); }
    else if (cmd == "standby.set") { eng.set_playhead(cue_of(app, a)->id); app.select(eng.playhead); }
    else if (cmd == "standby.first") { if (!app.ws.cues().empty()) { eng.set_playhead(app.ws.cues().front()->id); app.select(eng.playhead); } }
    else if (cmd == "list.show") app.show_list(list_named(app, a)->id);
    else if (cmd == "list.move") {
        const auto& lists = app.ws.lists;
        const double at = double(std::find(lists.begin(), lists.end(), app.ws.list()) - lists.begin());
        app.show_list(lists[size_t(std::clamp(at + std::round(number(a, "by")), 0.0, double(lists.size() - 1)))]->id);
    }
    else if (cmd == "list.go") {
        const CuePtr l = list_named(app, a);
        if (!eng.standby_of(l->id)) throw std::runtime_error("No cue is standing by in " + l->name);
        eng.go(l->id);
    }
    else if (cmd == "list.stop") eng.stop(list_named(app, a), std::clamp(number(a, "fade"), 0.0, 3600.0));
    else if (cmd == "list.pause") {
        const CuePtr l = list_named(app, a);
        std::vector<show::InstancePtr> all;
        for (const auto& i : eng.instances()) if (i->state != RunState::Done && app.ws.home_of(i->cue->id) == l) all.push_back(i);
        const bool pause = on_off(a, !std::any_of(all.begin(), all.end(), [](const auto& i) { return i->state == RunState::Running; }));
        for (const auto& i : all) if (i->state == (pause ? RunState::Running : RunState::Paused)) eng.toggle_pause(i);
    }
    else if (cmd == "cue.start") {
        const CuePtr c = cue_of(app, a);
        if (!c->armed) throw std::runtime_error("Cue " + c->number + " is disarmed");
        eng.start(c);
    }
    else if (cmd == "cue.stop") eng.stop(cue_of(app, a), std::clamp(number(a, "fade"), 0.0, 3600.0));
    else if (cmd == "cue.pause") {
        const auto list = playing(eng, cue_of(app, a));
        const bool running = std::any_of(list.begin(), list.end(), [](const auto& i) { return i->state == RunState::Running; });
        const bool pause = on_off(a, !running);
        for (const auto& i : list) if (i->state == (pause ? RunState::Running : RunState::Paused)) eng.toggle_pause(i);
    }
    else if (cmd == "cue.arm") {
        const CuePtr c = cue_of(app, a);
        const bool on = on_off(a, c->armed);
        if (on != c->armed) { app.checkpoint(); c->armed = on; eng.prepare_around_playhead(); }
    }
    else if (cmd == "live") app.outputs.set_live(on_off(a, app.outputs.live()));
    else if (cmd == "test") {
        const double n = number(a, "output");
        if (n < 1 || n > double(app.ws.outputs.size())) throw std::runtime_error("There is no output " + std::to_string(int(std::clamp(n, -1e6, 1e6))));
        show::Output& o = app.ws.outputs[size_t(n) - 1];
        o.test_pattern = on_off(a, o.test_pattern);
    }
    else if (cmd == "master" || cmd == "masterStep") {
        double& db = app.ws.settings.master_db;
        const double to = std::clamp(cmd == "master" ? number(a, "db") : db + number(a, "by"), -60.0, 12.0);
        // En ratt ger många små steg. De ska gå att ångra som en ändring.
        const auto t = Clock::now();
        if (to != db && t - last_master > std::chrono::seconds(1)) app.checkpoint();
        last_master = t;
        if (to != db) { db = to; app.ws.dirty = true; }
    }
    else if (cmd == "save") {
        // Aldrig en filruta: den skulle stoppa visningen på en dator där ingen sitter.
        if (app.ws.path.empty()) throw std::runtime_error("Save the show once in WL Cue first, so that it has a file");
        std::string error;
        if (!app.ws.save(app.ws.path, error)) throw std::runtime_error(error);
        app.set_status("Saved " + media::utf8_filename(app.ws.path));
    }
    else throw std::runtime_error("Unknown command " + cmd);
}

// ---------- det som visas på knapparna ----------

static std::string hex(const float c[3]) {
    char s[8];
    auto v = [](float f) { return int(std::lround(std::clamp(f, 0.0f, 1.0f) * 255)); };
    std::snprintf(s, sizeof s, "#%02x%02x%02x", v(c[0]), v(c[1]), v(c[2]));
    return s;
}

// Kortar en text utan att dela ett tecken.
static std::string shorten(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    while (max > 0 && (uint8_t(s[max]) & 0xC0) == 0x80) --max;
    return s.substr(0, max);
}

static json show_topic(const App& app) {
    json cues = json::array(), outputs = json::array(), lists = json::array();
    for (const auto& l : app.ws.lists) {
        lists.push_back({{"id", l->id}, {"name", l->name}});
        walk(l, [&](const CuePtr& c, int depth) {
        cues.push_back({{"id", c->id}, {"number", c->number}, {"name", c->name}, {"type", show::type_name(c->type)}, {"depth", depth}, {"list", l->id},
                        {"armed", c->armed}, {"notes", shorten(c->notes, 500)},
                        {"color", c->color[0] || c->color[1] || c->color[2] ? hex(c->color) : ""}});
        });
    }
    for (const auto& o : app.ws.outputs) outputs.push_back({{"name", o.name}, {"test", o.test_pattern}});
    std::string name = app.ws.path.empty() ? "Untitled" : media::utf8_filename(app.ws.path);
    if (name.size() > 6 && name.substr(name.size() - 6) == ".wlcue") name.resize(name.size() - 6);
    return {{"type", "show"}, {"data", {{"name", name}, {"saved", !app.ws.path.empty()}, {"dirty", app.ws.dirty}, {"lists", lists}, {"cues", cues}, {"outputs", outputs}}}};
}

// Billig kontroll av om något i show_topic har ändrats, så att en lång cuelista inte skrivs om i onödan.
static uint64_t show_hash(const App& app) {
    uint64_t h = 1469598103934665603ull;
    auto add = [&](const void* p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull; };
    auto str = [&](const std::string& s) { const size_t n = s.size(); add(&n, sizeof n); add(s.data(), n); };
    str(app.ws.path);
    add(&app.ws.dirty, sizeof app.ws.dirty);
    app.ws.for_each([&](const CuePtr& c, int depth) {
        add(&c->id, sizeof c->id); add(&c->type, sizeof c->type); add(&c->armed, sizeof c->armed); add(c->color, sizeof c->color);
        add(&depth, sizeof depth); str(c->number); str(c->name); str(c->notes);
    });
    for (const auto& l : app.ws.lists) { const size_t n = l->children.size(); add(&l->id, sizeof l->id); add(&n, sizeof n); str(l->name); }
    for (const auto& o : app.ws.outputs) { str(o.name); add(&o.test_pattern, sizeof o.test_pattern); }
    return h;
}

static json state_topic(const App& app) {
    const show::Engine& eng = *app.engine;
    const double t = eng.now();
    json running = json::array();
    for (const auto& i : eng.instances()) {
        if (i->state == RunState::Done) continue;
        const bool pre = i->state == RunState::PreWait;
        const double len = pre ? i->cue->pre_wait : i->action_length();
        const double e = pre ? t - i->triggered : i->elapsed(t);
        // Hela sekunder och hela procent: skickas bara när något som syns har ändrats.
        json r = {{"serial", i->serial}, {"cue", i->cue->id}, {"state", pre ? "waiting" : i->state == RunState::Paused ? "paused" : "running"},
                  {"elapsed", int64_t(std::max(0.0, e))}, {"fading", i->stop_fade > 0 || i->leaving_to}, {"signal", !i->ndi || i->ndi->connected()}};
        if (len > 0) {
            r["length"] = std::llround(len);
            r["left"] = int64_t(std::ceil(std::max(0.0, len - e) - 0.001));
            r["progress"] = int(std::clamp(e / len, 0.0, 1.0) * 100);
        }
        running.push_back(r);
    }
    json lists = json::array();
    for (const auto& l : app.ws.lists) lists.push_back({{"id", l->id}, {"standby", eng.standby_of(l->id)}});
    const bool error = !eng.last_error.empty() && t - eng.last_error_time < 8;     // lika länge som i statusraden
    return {{"type", "state"}, {"data", {{"standby", eng.playhead}, {"list", app.ws.list()->id}, {"lists", lists}, {"running", running}, {"live", app.outputs.live()},
            {"master", std::round(app.ws.settings.master_db * 10) / 10}, {"error", error ? eng.last_error : ""}}}};
}

void Remote::publish(App& app) {
    const auto t = Clock::now();
    if (t >= next_show_) {
        next_show_ = t + milliseconds(200);
        const uint64_t h = show_hash(app);
        if (h != show_hash_) { show_hash_ = h; server_.publish("show", text(show_topic(app))); }
    }
    if (t >= next_state_) {
        next_state_ = t + milliseconds(100);
        server_.publish("state", text(state_topic(app)));
    }
}

void Remote::update(App& app) {
    if (config_.access == Access::Off) return;
    const auto requests = server_.take();
    for (const auto& r : requests) {
        const json j = json::parse(r.line, nullptr, false);
        const std::string cmd = j["cmd"].get<std::string>();
        json reply = {{"type", "reply"}, {"id", j.contains("id") ? j["id"] : json()}, {"ok", true}};
        try {
            // Stopp utförs alltid, hur sent det än kommer.
            if (Clock::now() - r.at > TOO_OLD && cmd != "stopAll" && cmd != "stopNow") throw std::runtime_error("WL Cue was busy, so " + cmd + " was skipped");
            const json args = j.contains("args") && j["args"].is_object() ? j["args"] : json::object();
            run(app, cmd, args, last_master_);
        } catch (const std::exception& e) {
            reply["ok"] = false;
            reply["error"] = e.what();
        }
        server_.reply(r.client, text(reply));
    }
    // Knappen ska svara direkt, inte vid nästa tiondel.
    if (!requests.empty()) next_state_ = next_show_ = {};
    publish(app);
}

}
