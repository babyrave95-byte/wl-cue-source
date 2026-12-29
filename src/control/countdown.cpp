#include "control/countdown.h"
#include "control/sockets.h"
#include "app.h"
#include "computer_settings.h"
#include "media/probe.h"
#include <nlohmann/json.hpp>
#include <algorithm>

using nlohmann::json;
using show::CueType;
using show::RunState;

namespace control {

using Clock = std::chrono::steady_clock;

static constexpr size_t MAX_CLIENTS = 16;
static constexpr size_t MAX_PACKET = 65536;
static constexpr size_t MAX_UNSENT = 1024 * 1024;
static constexpr auto RETRY = std::chrono::seconds(3);
static const char* WORKSPACE = "WLCUE";

static std::string text(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

// ---------- OSC och SLIP ----------

static const char END = '\xC0', ESC = '\xDB', ESC_END = '\xDC', ESC_ESC = '\xDD';

static std::string padded(std::string s) { s.append(4 - s.size() % 4, '\0'); return s; }

static std::string packet(const std::string& address, const std::string& arg) {
    const std::string osc = padded(address) + (arg.empty() ? padded(",") : padded(",s") + padded(arg));
    std::string out(1, END);
    for (char c : osc) {
        if (c == END) { out += ESC; out += ESC_END; }
        else if (c == ESC) { out += ESC; out += ESC_ESC; }
        else out += c;
    }
    return out + END;
}

static std::string unescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == ESC && i + 1 < s.size()) out += s[++i] == ESC_END ? END : ESC;
        else out += s[i];
    }
    return out;
}

static bool read_string(const std::string& s, size_t& at, std::string& out) {
    const size_t end = s.find('\0', at);
    if (at >= s.size() || end == std::string::npos) return false;
    out = s.substr(at, end - at);
    at = (end + 4) & ~size_t(3);
    return true;
}

// Bara text-argument behövs här. Efter ett argument av annan sort läses inget mer.
static bool decode(const std::string& s, std::string& address, std::vector<std::string>& args) {
    size_t at = 0;
    std::string tags, arg;
    if (!read_string(s, at, address) || address[0] != '/') return false;
    if (!read_string(s, at, tags)) return true;
    for (size_t i = 1; i < tags.size() && tags[i] == 's' && read_string(s, at, arg); ++i) args.push_back(arg);
    return true;
}

// ---------- inställningar ----------

static const char* access_key(Access a) { return a == Access::Off ? "off" : a == Access::Network ? "network" : "computer"; }

void Countdown::init(int port_override) {
    if (port_override > 0) {
        temporary_ = true;
        config_.port = port_override;
    } else {
        const json j = load_computer_settings("countdown.json");
        if (j.contains("access"))
            for (Access a : {Access::Off, Access::ThisComputer, Access::Network}) if (j["access"] == access_key(a)) config_.access = a;
        if (j.contains("port") && j["port"].is_number_integer()) config_.port = std::clamp(j["port"].get<int>(), 1, 65535);
    }
    restart();
}

void Countdown::set_config(const CountdownConfig& c) {
    config_ = c;
    if (!temporary_) save_computer_settings("countdown.json", {{"access", access_key(c.access)}, {"port", c.port}});
    restart();
}

void Countdown::restart() {
    stop();
    if (config_.access == Access::Off) return;
    init_sockets();
    quit_ = false;
    thread_ = std::thread([this, c = config_] { run(c.access, c.port); });
}

void Countdown::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    clients_ = 0;
    set_error("");
}

std::string Countdown::error() const { std::lock_guard<std::mutex> lock(m_); return error_; }
void Countdown::set_error(const std::string& e) { std::lock_guard<std::mutex> lock(m_); error_ = e; }

// ---------- det som spelar ----------

// QLabs namn. En stillbild är en Video-cue där, och WL TIMER följer Audio och Video från början.
static const char* type_of(CueType t) {
    switch (t) {
        case CueType::Audio: return "Audio";
        case CueType::Video:
        case CueType::Image:
        case CueType::Ndi: return "Video";
        case CueType::Text: return "Text";
        case CueType::Fade: return "Fade";
        case CueType::Stop: return "Stop";
        case CueType::Group: return "Group";
        case CueType::Wait: return "Wait";
        case CueType::Memo:
        case CueType::List: break;
    }
    return "Memo";
}

void Countdown::update(const App& app) {
    if (config_.access == Access::Off) return;
    const double t = app.engine->now();
    const auto at = Clock::now();
    std::vector<PlayingCue> list;
    for (const auto& i : app.engine->instances()) {
        if (i->state == RunState::Done || i->leaving_to) continue;     // under en övergång gäller den nya cuen
        PlayingCue c;
        c.id = std::to_string(i->cue->id) + "-" + std::to_string(i->serial);
        c.number = i->cue->number;
        c.name = i->cue->name;
        c.type = type_of(i->cue->type);
        c.paused = i->state == RunState::Paused;
        c.endless = (i->cue->type == CueType::Video || i->cue->type == CueType::Audio) && i->cue->loops == 0;
        c.length = std::max(0.0, i->action_length());
        c.elapsed = i->elapsed(t);
        c.active = i->state != RunState::PreWait && (c.length <= 0 || c.elapsed < c.length);
        c.at = at;
        list.push_back(std::move(c));
    }
    std::string name = app.ws.path.empty() ? "Untitled" : media::utf8_filename(app.ws.path);
    if (name.size() > 6 && name.substr(name.size() - 6) == ".wlcue") name.resize(name.size() - 6);
    std::lock_guard<std::mutex> lock(m_);
    const bool same = std::equal(list.begin(), list.end(), cues_.begin(), cues_.end(), [](const PlayingCue& a, const PlayingCue& b) {
        return a.id == b.id && a.paused == b.paused && a.active == b.active && a.length == b.length;
    });
    if (!same) ++version_;
    cues_ = std::move(list);
    show_ = name;
}

static bool ends_with(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

std::string Countdown::answer(const std::string& address, const std::vector<std::string>& args) {
    json data;
    std::lock_guard<std::mutex> lock(m_);
    if (address == "/workspaces") data = json::array({{{"uniqueID", WORKSPACE}, {"displayName", show_}, {"version", WLCUE_VERSION}}});
    else if (ends_with(address, "/connect")) data = "ok:view";
    else if (ends_with(address, "/runningOrPausedCues/uniqueIDs")) {
        data = json::array();
        for (const auto& c : cues_) data.push_back({{"uniqueID", c.id}, {"cues", json::array()}});
    } else if (ends_with(address, "/valuesForKeys")) {
        const size_t from = address.find("/cue_id/");
        if (from == std::string::npos) return "";
        const std::string id = address.substr(from + 8, address.size() - 14 - from - 8);
        const auto c = std::find_if(cues_.begin(), cues_.end(), [&](const PlayingCue& p) { return p.id == id; });
        if (c == cues_.end()) return "";
        double elapsed = c->elapsed;
        if (!c->paused && c->active) elapsed += std::chrono::duration<double>(Clock::now() - c->at).count();
        const json all = {{"uniqueID", c->id}, {"number", c->number}, {"displayName", c->name}, {"name", c->name}, {"type", c->type},
                          {"isRunning", !c->paused}, {"isPaused", c->paused}, {"isActionRunning", !c->paused && c->active},
                          {"currentDuration", c->length}, {"duration", c->length}, {"actionElapsed", elapsed}, {"infiniteLoop", c->endless}};
        const json keys = args.empty() ? json() : json::parse(args[0], nullptr, false);
        if (!keys.is_array()) return "";
        data = json::object();
        for (const auto& k : keys) if (k.is_string() && all.contains(k.get<std::string>())) data[k.get<std::string>()] = all[k.get<std::string>()];
    } else return "";
    return text({{"workspace_id", WORKSPACE}, {"address", address}, {"status", "ok"}, {"data", data}});
}

// ---------- nätverket, i en egen tråd ----------

void Countdown::run(Access access, int port) {
    struct Client {
        Socket socket;
        std::string in, out;
        bool updates = false, dead = false;
        uint64_t seen = 0;
    };
    std::vector<Client> clients;
    Socket listener = NONE;
    auto next_try = Clock::now();

    auto read = [&](Client& c) {
        char buf[8192];
        const auto n = ::recv(c.socket, buf, sizeof buf, 0);
        if (n == 0 || (n < 0 && !would_block())) { c.dead = true; return; }
        if (n < 0) return;
        c.in.append(buf, size_t(n));
        // Allt annat än SLIP är inte till oss, till exempel en webbsida som försöker nå porten.
        if (c.in[0] != END) { c.dead = true; return; }
        size_t from = 0;
        for (size_t end; (end = c.in.find(END, from + 1)) != std::string::npos; from = end) {
            if (end == from + 1) continue;
            std::string address;
            std::vector<std::string> args;
            if (!decode(unescape(c.in.substr(from + 1, end - from - 1)), address, args)) { c.dead = true; return; }
            if (ends_with(address, "/updates")) { c.updates = true; continue; }
            if (address == "/disconnect") { c.dead = true; return; }
            const std::string a = answer(address, args);
            if (!a.empty()) c.out += packet("/reply" + address, a);
        }
        c.in.erase(0, from);                                // avslutande END får vara kvar som början på nästa
        if (c.in.size() > MAX_PACKET) c.dead = true;
    };

    while (!quit_) {
        const auto t = Clock::now();
        if (listener == NONE) {
            if (t >= next_try) {
                listener = open_listener(access, port);
                next_try = t + RETRY;
                if (listener != NONE) set_error("");
                else set_error(in_use() ? "Port " + std::to_string(port) + " is used by another program" : "Could not open port " + std::to_string(port));
            }
            if (listener == NONE) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
        }
        uint64_t version;
        { std::lock_guard<std::mutex> lock(m_); version = version_; }
        fd_set readable, writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        FD_SET(listener, &readable);
        Socket top = listener;
        for (auto& c : clients) {
            // Något har startat eller stoppats: mottagaren frågar då direkt i stället för vid nästa kvartssekund.
            if (c.updates && c.seen != version) c.out += packet(std::string("/update/workspace/") + WORKSPACE, "");
            c.seen = version;
            FD_SET(c.socket, &readable);
            if (!c.out.empty()) FD_SET(c.socket, &writable);
            top = std::max(top, c.socket);
        }
        timeval wait{0, 20000};
        if (::select(int(top) + 1, &readable, &writable, nullptr, &wait) < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        for (auto& c : clients) {
            if (FD_ISSET(c.socket, &readable)) read(c);
            if (!c.dead && FD_ISSET(c.socket, &writable)) {
                const auto n = ::send(c.socket, c.out.data(), int(c.out.size()), SEND_FLAGS);
                if (n > 0) c.out.erase(0, size_t(n));
                else if (n < 0 && !would_block()) c.dead = true;
            }
            if (c.out.size() > MAX_UNSENT) c.dead = true;
        }
        if (FD_ISSET(listener, &readable)) {
            const Socket s = ::accept(listener, nullptr, nullptr);
            if (s != NONE) {
                if (clients.size() >= MAX_CLIENTS) close_socket(s);
                else {
                    non_blocking(s);
                    const int on = 1;
                    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
                    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof on);
                    Client c;
                    c.socket = s;
                    clients.push_back(std::move(c));
                }
            }
        }
        for (auto& c : clients) if (c.dead) close_socket(c.socket);
        clients.erase(std::remove_if(clients.begin(), clients.end(), [](const Client& c) { return c.dead; }), clients.end());
        clients_ = int(clients.size());
    }
    for (auto& c : clients) close_socket(c.socket);
    if (listener != NONE) close_socket(listener);
}

}
