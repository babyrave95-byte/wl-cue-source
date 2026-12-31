#include "sync/group.h"
#include "control/sockets.h"
#include <nlohmann/json.hpp>
#define XXH_NAMESPACE LZ4_
#include <xxhash.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

using nlohmann::json;
namespace fs = std::filesystem;

namespace netsync {

namespace {

constexpr int PROTOCOL = 2;                          // höjs när läget eller meddelandena ändras
constexpr size_t MAX_LINE = 64 * 1024 * 1024;            // en stor visning
constexpr size_t MAX_HELLO = 64 * 1024;                  // innan följaren är godkänd
constexpr size_t MAX_CLIENTS = 24;
constexpr char ASK[] = "WLCue who", CLOCK[] = "WLCueclk";       // 8 tecken jämförs

double steady() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::string text(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }
std::string str(const json& j, const char* key) { const auto it = j.find(key); return it != j.end() && it->is_string() ? it->get<std::string>() : std::string(); }
double num(const json& j, const char* key) { const auto it = j.find(key); return it != j.end() && it->is_number() ? it->get<double>() : 0; }

void quick(Socket s) {
    const int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on), sizeof on);
}

void set_blocking(Socket s) {
#if defined(_WIN32)
    u_long off = 0;
    ioctlsocket(s, FIONBIO, &off);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
#endif
}

void blocking(Socket s, int timeout_ms) {
    set_blocking(s);
#if defined(_WIN32)
    const DWORD t = DWORD(timeout_ms);
#else
    const timeval t{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
}

Socket udp(int port) {
    const Socket s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s == NONE) return NONE;
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
#if defined(_WIN32)
    // Ett svar till en dator som har försvunnit får inte stoppa socketen (WSAECONNRESET).
    BOOL off = FALSE;
    DWORD n = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &n, nullptr, nullptr);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { close_socket(s); return NONE; }
    non_blocking(s);
    return s;
}

bool address(const std::string& host, int port, sockaddr_in& out) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &list) != 0 || !list) return false;
    out = *reinterpret_cast<sockaddr_in*>(list->ai_addr);
    out.sin_port = htons(uint16_t(port));
    freeaddrinfo(list);
    return true;
}

std::string ip_of(const sockaddr_in& a) {
    char t[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &a.sin_addr, t, sizeof t);
    return t;
}

Socket connect_to(const std::string& host, int port, const std::atomic<bool>& quit) {
    sockaddr_in a{};
    if (!address(host, port, a)) return NONE;
    const Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == NONE) return NONE;
    non_blocking(s);
    ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    for (int k = 0; k < 40 && !quit; ++k) {
        fd_set w, e;
        FD_ZERO(&w); FD_ZERO(&e);
        FD_SET(s, &w); FD_SET(s, &e);
        timeval t{0, 50000};
        if (::select(int(s) + 1, nullptr, &w, &e, &t) <= 0) continue;
        int err = 0;
        socklen_t n = sizeof err;
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &n);
        if (err || FD_ISSET(s, &e)) break;
        quick(s);
        return s;
    }
    close_socket(s);
    return NONE;
}

bool send_all(Socket s, const char* p, size_t n) {
    // Utan att blockera medan det skickas: efter en sändning som tog för lång tid säger Windows inte hur mycket som kom iväg.
    non_blocking(s);
    double moved = steady();
    bool fine = true;
    while (n && fine) {
        const auto k = ::send(s, p, int(std::min<size_t>(n, 1 << 20)), SEND_FLAGS);
        if (k > 0) { moved = steady(); p += k; n -= size_t(k); continue; }
        fine = k < 0 && would_block() && steady() - moved < 10;
        if (!fine) break;
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        timeval t{0, 100000};
        ::select(int(s) + 1, nullptr, &w, nullptr, &t);
    }
    set_blocking(s);
    return fine;
}

// Har den andra lagt på? Windows svarar med ett fel, inte 0, när anslutningen nekas. Att tiden gick ut är inget fel.
bool gone(Socket s) {
    char c;
    const auto k = ::recv(s, &c, 1, MSG_PEEK);
#if defined(_WIN32)
    return k == 0 || (k < 0 && !would_block() && WSAGetLastError() != WSAETIMEDOUT);
#else
    return k == 0 || (k < 0 && !would_block());
#endif
}
bool send_line(Socket s, const json& j) { const std::string t = text(j) + "\n"; return send_all(s, t.data(), t.size()); }

// En rad från en blockerande socket. Det som kom efter raden blir kvar i 'rest'.
bool read_line(Socket s, std::string& rest, json& out) {
    for (;;) {
        const size_t end = rest.find('\n');
        if (end != std::string::npos) {
            out = json::parse(rest.substr(0, end), nullptr, false);
            rest.erase(0, end + 1);
            return out.is_object();
        }
        if (rest.size() > MAX_HELLO) return false;
        char buf[4096];
        const auto n = ::recv(s, buf, sizeof buf, 0);
        if (n <= 0) return false;
        rest.append(buf, size_t(n));
    }
}

}

namespace {
// Som read_line, men väntar längre än socketens tid och slutar när programmet gör det.
bool wait_line(Socket s, std::string& rest, json& out, double seconds, const std::atomic<bool>& quit) {
    for (const double start = steady(); !quit && steady() - start < seconds;) {
        if (read_line(s, rest, out)) return true;
        if (rest.find('\n') != std::string::npos || rest.size() > MAX_HELLO || (out.is_discarded())) return false;
        if (gone(s)) return false;
    }
    return false;
}
}

std::string random_id(int bytes) {
    static std::random_device dice;
    std::string s;
    for (int i = 0; i < bytes; ++i) { char t[3]; std::snprintf(t, sizeof t, "%02x", dice() & 255u); s += t; }
    return s;
}

std::string Group::error() const { std::lock_guard<std::mutex> l(m_); return error_; }
void Group::set_error(const std::string& e) { std::lock_guard<std::mutex> l(m_); error_ = e; }

void Group::start(const Config& c) {
    stop();
    { std::lock_guard<std::mutex> l(m_); config_ = c; }
    role_ = c.role;
    quit_ = false;
    control::init_sockets();
    if (c.role == Role::Main) {
        // Det som blev halvt mottaget när programmet stängdes mitt i ett utskick.
        std::error_code ec;
        std::vector<fs::path> old;
        if (!c.folder.empty()) for (fs::directory_iterator i(fs::u8path(c.folder), ec), end; !ec && i != end; i.increment(ec)) {
            const std::string n = i->path().filename().u8string();
            std::error_code e;
            if (n[0] == '.' && i->path().extension() == ".in" && i->is_regular_file(e)) old.push_back(i->path());
        }
        for (const auto& p : old) fs::remove(p, ec);
        net_ = std::thread([this] { run_main(); });
        work_ = std::thread([this] { mark_files(); });
    } else if (c.role == Role::Follower) {
        net_ = std::thread([this] { run_follower(); });
        work_ = std::thread([this] { fetch_files(); });
    }
}

void Group::stop() {
    quit_ = true;
    if (net_.joinable()) net_.join();
    if (work_.joinable()) work_.join();
    if (edit_thread_.joinable()) edit_thread_.join();
    editing_ = false;
    for (auto& t : senders_) t.join();
    senders_.clear();
    if (search_socket_ != ~uintptr_t(0)) { close_socket(Socket(search_socket_)); search_socket_ = ~uintptr_t(0); }
    std::lock_guard<std::mutex> l(m_);
    error_.clear();
    show_text_.clear(); show_line_.clear(); state_line_.clear();
    show_files_.clear(); wanted_files_.clear();
    to_mark_ = new_show_ = new_state_ = false;
    peers_.clear();
    status_ = Status{};
    got_show_.clear(); got_state_.clear(); report_.clear();
    follow_.reset();
    backup_ = edit_ = false;
    to_send_.clear(); sending_.clear(); sent_.clear(); orders_.clear(); edits_.clear(); answers_.clear(); received_.clear();
    next_edit_ = 1;
    show_edit_ = got_edit_ = 0;
    members_.clear();
    backup_host_.clear();
    step_down_.clear();
}

// ---------- huvuddator ----------

void Group::set_show(const std::string& j, const std::vector<File>& files, uint64_t edit) {
    std::lock_guard<std::mutex> l(m_);
    show_text_ = j;
    show_files_ = files;
    show_edit_ = std::max(show_edit_, edit);
    to_mark_ = true;
}

void Group::set_state(const std::string& j) {
    std::lock_guard<std::mutex> l(m_);
    if (j == state_line_) return;
    state_line_ = j;
    ++state_version_;
}

std::vector<Peer> Group::peers() const {
    std::lock_guard<std::mutex> l(m_);
    std::vector<Peer> out;
    for (const auto& [id, p] : peers_) out.push_back(p);
    return out;
}

void Group::allow(const std::string& id) {
    std::lock_guard<std::mutex> l(m_);
    const auto it = peers_.find(id);
    if (it == peers_.end() || !it->second.connected) return;
    it->second.allowed = true;           // nätverkstråden sparar den med dess hemlighet
}

void Group::forget(const std::string& id) {
    std::lock_guard<std::mutex> l(m_);
    auto& a = config_.allowed;
    a.erase(std::remove_if(a.begin(), a.end(), [&](const Known& k) { return k.id == id; }), a.end());
    peers_.erase(id);                    // anslutningen stängs av nätverkstråden
    ++group_version_;
    changed_ = true;
}

void Group::set_backup(const std::string& id, bool on) {
    std::lock_guard<std::mutex> l(m_);
    for (auto& k : config_.allowed) k.backup = on && k.id == id;
    for (auto& [pid, p] : peers_) p.backup = on && pid == id;
    ++group_version_;
    changed_ = true;
}

void Group::set_edit(const std::string& id, bool on) {
    std::lock_guard<std::mutex> l(m_);
    for (auto& k : config_.allowed) if (k.id == id) k.edit = on;
    if (const auto p = peers_.find(id); p != peers_.end()) p->second.edit = on;
    ++group_version_;
    changed_ = true;
}

bool Group::take_order(std::string& j) {
    std::lock_guard<std::mutex> l(m_);
    if (orders_.empty()) return false;
    j = std::move(orders_.front());
    orders_.erase(orders_.begin());
    return true;
}

bool Group::take_edit(Edit& e) {
    std::lock_guard<std::mutex> l(m_);
    if (edits_.empty()) return false;
    e = std::move(edits_.front());
    edits_.erase(edits_.begin());
    return true;
}

void Group::edit_done(uint64_t id, const std::string& error) {
    std::lock_guard<std::mutex> l(m_);
    answers_[id] = error;
}

void Group::order(const std::string& j) {
    std::lock_guard<std::mutex> l(m_);
    if (status_.connected && to_send_.size() < 60000) to_send_ += j + "\n";
}

void Group::set_local(const std::map<std::string, std::string>& local) {
    std::lock_guard<std::mutex> l(m_);
    if (config_.local == local) return;
    config_.local = local;
    changed_ = true;
}

bool Group::take_sent(Sent& s) {
    std::lock_guard<std::mutex> l(m_);
    if (sent_.empty()) return false;
    s = std::move(sent_.front());
    sent_.erase(sent_.begin());
    return true;
}

bool Group::take_step_down(std::string& host) {
    std::lock_guard<std::mutex> l(m_);
    if (step_down_.empty()) return false;
    host = std::move(step_down_);
    step_down_.clear();
    return true;
}

std::string Group::take_in_use() {
    std::lock_guard<std::mutex> l(m_);
    return std::exchange(in_use_, std::string());
}

void Group::say_take_over() {
    if (!status().connected) return;
    const Config c = config();
    std::thread([c] {
        static const std::atomic<bool> never{false};
        const Socket s = connect_to(c.host, c.port, never);
        if (s == NONE) return;
        blocking(s, 1000);
        send_line(s, {{"type", "take_over"}, {"id", c.id}, {"token", c.token}});
        char b[16];
        ::recv(s, b, sizeof b, 0);       // tills huvuddatorn har läst och lagt på
        close_socket(s);
    }).detach();
}

// Räknar ut filernas märken. Det kan ta en stund första gången, så visningen skickas när de är klara.
void Group::mark_files() {
    while (!quit_) {
        std::string show;
        std::vector<File> files;
        {
            std::lock_guard<std::mutex> l(m_);
            if (to_mark_) { show = show_text_; files = show_files_; }
        }
        if (show.empty()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        json list = json::array();
        for (File& f : files) {
            if (quit_) return;
            f.mark = mark_of(f.path, f.size);
            if (!f.mark.empty()) list.push_back({{"name", f.name}, {"size", f.size}, {"mark", f.mark}});
        }
        std::lock_guard<std::mutex> l(m_);
        if (show != show_text_) continue;                // ändrades under tiden
        show_files_ = files;
        to_mark_ = false;
        ++show_version_;
        show_line_ = text({{"type", "show"}, {"version", show_version_}, {"edit", show_edit_}, {"show", show}, {"files", list}}) + "\n";
    }
}

void Group::run_main() {
    struct Client {
        Socket s;
        std::string id, token, in, out, address;
        double since = steady(), heard = steady();
        uint64_t show = 0, state = 0, group = 0;
        bool told = false, dead = false, taken = false, edits = false;
    };
    std::vector<Client> clients;
    Socket listener = NONE, u = NONE;
    double next_try = 0, next_ping = 0;
    while (!quit_) {
        const double t = steady();
        if (listener == NONE) {
            if (t < next_try) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
            next_try = t + 0.5;
            listener = control::open_listener(control::Access::Network, config_.port);
            const bool used = listener == NONE && in_use();
            if (listener != NONE && (u = udp(config_.port)) == NONE) { close_socket(listener); listener = NONE; }
            if (listener == NONE) { set_error(used ? "Port " + std::to_string(config_.port) + " is used by another program" : "Could not open port " + std::to_string(config_.port)); continue; }
            set_error("");
        }
        {
            std::lock_guard<std::mutex> l(m_);
            for (auto& c : clients) {
                if (c.id.empty()) continue;
                const auto p = peers_.find(c.id);
                if (p == peers_.end()) { c.dead = true; continue; }
                if (!p->second.allowed) continue;
                if (!c.told) {
                    c.told = true;
                    c.out += "{\"type\":\"allowed\"}\n";
                    if (std::none_of(config_.allowed.begin(), config_.allowed.end(), [&](const Known& k) { return k.id == c.id; })) {
                        config_.allowed.push_back({c.id, p->second.name, c.token});
                        ++group_version_;
                        changed_ = true;
                    }
                }
                if (c.group != group_version_) {
                    c.group = group_version_;
                    json g{{"type", "group"}, {"backup", p->second.backup}, {"edit", p->second.edit}, {"host", ""}};
                    for (const auto& [id, o] : peers_) if (o.backup && id != c.id) g["host"] = o.address;
                    // Reservdatorn måste känna igen de andra när den tar över. Ingen annan får hemligheterna.
                    if (p->second.backup) for (const Known& k : config_.allowed) if (k.id != c.id) g["members"].push_back({{"id", k.id}, {"name", k.name}, {"token", k.token}, {"edit", k.edit}});
                    if (p->second.backup) g["main"] = {{"id", config_.id}, {"name", config_.name}, {"token", config_.token}};
                    c.out += text(g) + "\n";
                }
                if (!c.out.empty()) continue;            // har den inte hunnit läsa får den bara det senaste sedan
                if (c.show != show_version_ && !show_line_.empty()) { c.out += show_line_; c.show = show_version_; }
                if (c.state != state_version_) { c.out += state_line_ + "\n"; c.state = state_version_; }
            }
        }
        if (t >= next_ping) { next_ping = t + 1; for (auto& c : clients) if (c.out.empty()) c.out += "{\"type\":\"ping\"}\n"; }

        fd_set r, w;
        FD_ZERO(&r); FD_ZERO(&w);
        FD_SET(listener, &r); FD_SET(u, &r);
        Socket top = std::max(listener, u);
        for (auto& c : clients) { FD_SET(c.s, &r); if (!c.out.empty()) FD_SET(c.s, &w); top = std::max(top, c.s); }
        timeval wait{0, 2000};
        if (::select(int(top) + 1, &r, &w, nullptr, &wait) < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }

        if (FD_ISSET(u, &r)) for (int k = 0; k < 64; ++k) {
            char buf[256];
            sockaddr_in from{};
            socklen_t n = sizeof from;
            const auto got = ::recvfrom(u, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &n);
            if (got < 0) break;
            if (got == 16 && !std::memcmp(buf, CLOCK, 8) && clock_) {
                const double now = clock_();
                std::memcpy(buf + 16, &now, 8);
                ::sendto(u, buf, 24, 0, reinterpret_cast<sockaddr*>(&from), n);
            } else if (got >= 8 && !std::memcmp(buf, ASK, 8)) {
                const std::string a = text({{"app", "WL Cue"}, {"id", config_.id}, {"name", config_.name}, {"port", config_.port}});
                ::sendto(u, a.data(), int(a.size()), 0, reinterpret_cast<sockaddr*>(&from), n);
            }
        }
        for (auto& c : clients) {
            if (FD_ISSET(c.s, &r)) {
                char buf[16384];
                const auto n = ::recv(c.s, buf, sizeof buf, 0);
                if (n == 0 || (n < 0 && !would_block())) c.dead = true;
                else if (n > 0) { c.in.append(buf, size_t(n)); c.heard = t; }
                for (size_t end; !c.dead && !c.taken && (end = c.in.find('\n')) != std::string::npos;) {
                    const json j = json::parse(c.in.substr(0, end), nullptr, false);
                    c.in.erase(0, end + 1);
                    if (!j.is_object()) { c.dead = true; break; }
                    const std::string type = str(j, "type"), id = str(j, "id"), token = str(j, "token");
                    std::lock_guard<std::mutex> l(m_);
                    const bool good = std::any_of(config_.allowed.begin(), config_.allowed.end(), [&](const Known& k) { return k.id == id && k.token == token; });
                    if (type == "files") {
                        if (!good) { c.dead = true; break; }
                        c.taken = true;
                    } else if (type == "edit") {
                        c.edits = c.taken = std::any_of(config_.allowed.begin(), config_.allowed.end(), [&](const Known& k) { return k.id == id && k.token == token && k.edit; });
                        c.id = id;
                        if (!c.taken) { c.id.clear(); c.dead = true; }
                    } else if (type == "order" && !c.id.empty()) {
                        const auto it = peers_.find(c.id);
                        if (it != peers_.end() && it->second.allowed && it->second.edit && orders_.size() < 200) orders_.push_back(text(j));
                    } else if (type == "take_over") {
                        const bool backup = std::any_of(config_.allowed.begin(), config_.allowed.end(), [&](const Known& k) { return k.id == id && k.token == token && k.backup; });
                        if (backup) step_down_ = c.address;
                        c.dead = true;
                    } else if (type == "hello" && c.id.empty()) {
                        if (id.empty() || token.empty() || id.size() > 64 || token.size() > 128 || int(num(j, "protocol")) != PROTOCOL) {
                            c.out += text({{"type", "refused"}, {"error", "The computers have different versions of WL Cue"}}) + "\n";
                            continue;
                        }
                        const auto known = std::find_if(config_.allowed.begin(), config_.allowed.end(), [&](const Known& k) { return k.id == id; });
                        if (known != config_.allowed.end() && !good) { c.dead = true; break; }      // någon annan utger sig för att vara den
                        for (auto& o : clients) if (&o != &c && o.id == id) { if (o.token == token) o.dead = true; else c.dead = true; }
                        if (c.dead) break;
                        c.id = id;
                        c.token = token;
                        Peer p;
                        p.id = id; p.name = str(j, "name").substr(0, 80); p.version = str(j, "version").substr(0, 20); p.address = c.address;
                        p.connected = true;
                        p.allowed = good;
                        p.backup = good && known->backup;
                        p.edit = good && known->edit;
                        if (p.backup) ++group_version_;          // adressen kan vara ny
                        peers_[id] = p;
                        c.out += text({{"type", "hello"}, {"protocol", PROTOCOL}, {"id", config_.id}, {"name", config_.name}}) + "\n";
                    } else if (type == "status" && !c.id.empty()) {
                        const auto it = peers_.find(c.id);
                        if (it == peers_.end()) continue;
                        Peer& p = it->second;
                        p.files = int(num(j, "files")); p.files_total = int(num(j, "files_total"));
                        p.bytes = uint64_t(num(j, "bytes")); p.bytes_total = uint64_t(num(j, "bytes_total"));
                        p.rate = num(j, "rate"); p.clock_ms = num(j, "clock_ms"); p.rtt_ms = num(j, "rtt_ms");
                        p.fps = num(j, "fps"); p.dropped = uint64_t(num(j, "dropped")); p.live = j.value("live", false);
                        p.problem = str(j, "problem").substr(0, 200);
                        p.same_show = uint64_t(num(j, "show")) == show_version_;
                    }
                }
                if (c.in.size() > MAX_HELLO) c.dead = true;
            }
            if (!c.dead && !c.taken && FD_ISSET(c.s, &w)) {
                const auto n = ::send(c.s, c.out.data(), int(std::min<size_t>(c.out.size(), 1 << 20)), SEND_FLAGS);
                if (n > 0) c.out.erase(0, size_t(n));
                else if (n < 0 && !would_block()) c.dead = true;
            }
            if (t - c.heard > 6 || (c.id.empty() && t - c.since > 5)) c.dead = c.dead || !c.taken;
        }
        if (FD_ISSET(listener, &r)) {
            sockaddr_in from{};
            socklen_t n = sizeof from;
            const Socket s = ::accept(listener, reinterpret_cast<sockaddr*>(&from), &n);
            if (s != NONE) {
                if (clients.size() >= MAX_CLIENTS) close_socket(s);
                else {
                    non_blocking(s);
                    quick(s);
                    Client c;
                    c.s = s;
                    c.address = ip_of(from);
                    clients.push_back(std::move(c));
                }
            }
        }
        for (auto& c : clients) {
            if (c.edits) { senders_.emplace_back([this, s = uintptr_t(c.s), rest = c.in, id = c.id] { receive_edit(s, rest, id); }); continue; }
            if (c.taken) { senders_.emplace_back([this, s = uintptr_t(c.s), rest = c.in] { send_files(s, rest); }); continue; }
            if (!c.dead) continue;
            close_socket(c.s);
            std::lock_guard<std::mutex> l(m_);
            const auto it = peers_.find(c.id);
            const bool again = std::any_of(clients.begin(), clients.end(), [&](const Client& o) { return &o != &c && !o.dead && !c.id.empty() && o.id == c.id; });
            if (it != peers_.end() && !again) { if (it->second.allowed) it->second.connected = false; else peers_.erase(it); }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(), [](const Client& c) { return c.dead || c.taken; }), clients.end());
    }
    for (auto& c : clients) close_socket(c.s);
    if (listener != NONE) close_socket(listener);
    if (u != NONE) close_socket(u);
}

// En följare hämtar filer på en egen anslutning, en i taget.
void Group::send_files(uintptr_t socket, std::string rest) {
    const Socket s = Socket(socket);
    blocking(s, 1000);
    std::vector<char> buf(1 << 20);
    int idle = 0;
    while (!quit_) {
        json ask;
        if (!read_line(s, rest, ask)) {
            if (rest.empty() && ++idle < 5) continue;    // följaren hör av sig minst var tredje sekund
            break;
        }
        idle = 0;
        const std::string name = str(ask, "get");
        if (name.empty()) continue;
        File f;
        {
            std::lock_guard<std::mutex> l(m_);
            for (const File& k : show_files_) if (k.name == name && k.mark == str(ask, "mark")) f = k;
        }
        const uint64_t from = uint64_t(num(ask, "from"));
        std::ifstream in;
        if (!f.path.empty()) in.open(fs::u8path(f.path), std::ios::binary);
        if (!in || from > f.size) { if (!send_line(s, {{"ok", false}})) break; continue; }
        in.seekg(std::streamoff(from));
        if (!send_line(s, {{"ok", true}, {"bytes", f.size - from}})) break;
        XXH64_state_t* h = XXH64_createState();
        XXH64_reset(h, 0);
        bool fine = true;
        for (uint64_t left = f.size - from; left && fine && !quit_;) {
            const double t = steady();
            const size_t n = size_t(std::min<uint64_t>(left, buf.size()));
            fine = bool(in.read(buf.data(), std::streamsize(n))) && send_all(s, buf.data(), n);
            XXH64_update(h, buf.data(), n);
            left -= n;
            // Medan något spelar går disken och nätet först till visningen: högst cirka 20 MB/s.
            if (busy_) { const double rest_s = double(n) / 20e6 - (steady() - t); if (rest_s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(rest_s)); }
        }
        const std::string sum = std::to_string(XXH64_digest(h));
        XXH64_freeState(h);
        if (!fine || quit_ || !send_line(s, {{"sum", sum}})) break;
    }
    close_socket(s);
}

// ---------- ändringar från en extra dator ----------

// Huvuddatorn: tar emot filer och ändringar på en egen anslutning.
void Group::receive_edit(uintptr_t socket, std::string rest, std::string from) {
    const Socket s = Socket(socket);
    blocking(s, 1000);
    std::map<std::string, std::string> files;
    auto body = [&](uint64_t left, const std::function<bool(const char*, size_t)>& take) {
        std::vector<char> buf(1 << 20);
        for (int idle = 0; left && !quit_;) {
            size_t n = 0;
            const double t = steady();
            if (!rest.empty()) { n = size_t(std::min<uint64_t>({left, rest.size(), buf.size()})); std::memcpy(buf.data(), rest.data(), n); rest.erase(0, n); }
            else {
                const auto k = ::recv(s, buf.data(), int(std::min<uint64_t>(left, buf.size())), 0);
                if (k == 0 || (k < 0 && (++idle > 20 || gone(s)))) return false;
                if (k < 0) continue;
                n = size_t(k);
            }
            idle = 0;
            if (!take(buf.data(), n)) return false;
            left -= n;
            // Som när filer skickas ut: medan något spelar går disken och nätet först till visningen.
            if (busy_) { const double wait = double(n) / 20e6 - (steady() - t); if (wait > 0) std::this_thread::sleep_for(std::chrono::duration<double>(wait)); }
        }
        return !left;
    };
    const fs::path folder = fs::u8path(config().folder);
    for (int idle = 0; !quit_ && idle < 30;) {
        json ask;
        if (!read_line(s, rest, ask)) { if (rest.find('\n') != std::string::npos || rest.size() > MAX_HELLO) break; ++idle; if (gone(s)) break; continue; }
        idle = 0;
        std::error_code ec;
        if (std::string name = str(ask, "put"); !name.empty()) {
            const std::string mark = str(ask, "mark");
            const uint64_t size = uint64_t(num(ask, "size"));
            if (!safe_name(name) || !safe_name(mark)) break;
            bool have = false;
            const fs::path stem = fs::u8path(name).stem(), ext = fs::u8path(name).extension();
            fs::path to;
            for (int n = 1; n < 1000; ++n) {
                name = stem.u8string() + (n > 1 ? " (" + std::to_string(n) + ")" : "") + ext.u8string();
                to = folder / fs::u8path(name);
                std::string path, known;
                {
                    std::lock_guard<std::mutex> l(m_);
                    for (const File& f : show_files_) if (f.name == name) { path = f.path; known = f.mark; }
                    if (const auto r = received_.find(name); path.empty() && r != received_.end()) path = r->second;
                }
                if (path.empty()) { if (!fs::exists(to, ec)) break; path = to.u8string(); }
                uint64_t there = 0;
                if (known.empty()) known = mark_of(path, there);
                if (known == mark) { have = true; to = fs::u8path(path); break; }        // finns redan
            }
            if (!have) {
                fs::create_directories(folder, ec);
                const auto space = fs::space(folder, ec);
                if (!ec && space.available < size + (uint64_t(1) << 30)) { send_line(s, {{"error", "The disk on the main computer is full"}}); break; }
                const fs::path part = folder / fs::u8path("." + name + "." + mark + "." + std::to_string(next_part_++) + ".in");     // egen fil: en gammal, bruten mottagning kan leva kvar en stund
                if (!send_line(s, {{"send", true}})) break;
                XXH64_state_t* h = XXH64_createState();
                XXH64_reset(h, 0);
                std::ofstream file(part, std::ios::binary | std::ios::trunc);
                bool fine = body(size, [&](const char* p, size_t n) { XXH64_update(h, p, n); return bool(file.write(p, std::streamsize(n))); });
                file.close();
                const std::string sum = std::to_string(XXH64_digest(h));
                XXH64_freeState(h);
                json end;
                std::string problem;
                if (!file) problem = name + " could not be saved on the main computer";
                else if (!fine || !wait_line(s, rest, end, 20, quit_)) problem = "The connection was lost while " + name + " was sent";
                else if (str(end, "sum") != sum) problem = name + " was damaged on the way";
                else {
                    std::lock_guard<std::mutex> l(place_m_);
                    ec.clear();
                    uint64_t there = 0;
                    if (!fs::exists(to, ec)) { ec.clear(); fs::rename(part, to, ec); if (ec) problem = name + " could not be saved on the main computer"; }
                    else if (mark_of(to.u8string(), there) == mark) fs::remove(part, ec);         // samma film kom fram en annan väg under tiden
                    else problem = "Another file named " + name + " arrived at the same time. Send again";
                }
                if (!problem.empty()) { fs::remove(part, ec); send_line(s, {{"error", problem}}); break; }
            }
            files[name] = to.u8string();
            { std::lock_guard<std::mutex> l(m_); received_[name] = to.u8string(); }
            if (!send_line(s, {{"ok", true}, {"name", name}})) break;
        } else if (ask.contains("changes")) {
            const uint64_t size = uint64_t(num(ask, "changes"));
            Edit e;
            if (size > MAX_LINE || !body(size, [&](const char* p, size_t n) { e.changes.append(p, n); return true; })) break;
            e.files = files;
            uint64_t id = 0;
            {
                std::lock_guard<std::mutex> l(m_);
                const auto p = peers_.find(from);
                if (p == peers_.end() || !p->second.edit) break;
                e.from = p->second.name;
                id = e.id = next_edit_++;
                edits_.push_back(std::move(e));
            }
            for (const double start = steady(); !quit_;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                std::unique_lock<std::mutex> l(m_);
                const auto a = answers_.find(id);
                if (a == answers_.end()) {
                    if (steady() - start < 60) continue;
                    // Någon håller i ett reglage på huvuddatorn hela tiden. Då ska ändringen inte dyka upp senare.
                    const auto w = std::find_if(edits_.begin(), edits_.end(), [&](const Edit& o) { return o.id == id; });
                    if (w == edits_.end()) continue;
                    edits_.erase(w);
                    answers_[id] = "The main computer is busy";
                    continue;
                }
                const std::string error = a->second;
                answers_.erase(a);
                l.unlock();
                send_line(s, {{"done", error.empty()}, {"error", error}, {"edit", id}});
                break;
            }
        } else break;
    }
    close_socket(s);
}

void Group::send_edit(const std::string& changes, const std::vector<File>& files) {
    if (editing_) return;
    if (edit_thread_.joinable()) edit_thread_.join();
    editing_ = true;
    edit_thread_ = std::thread([this, changes, files] { deliver_edit(changes, files); });
}

void Group::deliver_edit(std::string changes, std::vector<File> files) {
    Sent out;
    std::string host, rest;
    const Config c = config();
    { std::lock_guard<std::mutex> l(m_); host = config_.host; }
    auto say = [&](const std::string& t) { std::lock_guard<std::mutex> l(m_); sending_ = t; };
    auto finish = [&](const std::string& error) {
        out.error = error;
        out.ok = error.empty();
        std::lock_guard<std::mutex> l(m_);
        sending_.clear();
        sent_.push_back(out);
        editing_ = false;
    };
    say("Sending");
    const Socket s = connect_to(host, c.port, quit_);
    if (s == NONE) return finish("The main computer does not answer");
    blocking(s, 1000);
    json answer;
    std::string error;
    auto lost = [&] { const std::string e = answer.is_object() ? str(answer, "error") : ""; return e.empty() ? std::string("The connection to the main computer was lost") : e; };
    if (!send_line(s, {{"type", "edit"}, {"id", c.id}, {"token", c.token}})) error = lost();
    std::vector<char> buf(1 << 18);
    for (File& f : files) {
        if (!error.empty() || quit_) break;
        answer = nullptr;
        f.mark = mark_of(f.path, f.size);
        if (f.mark.empty()) { error = f.name + " could not be read"; break; }
        if (!send_line(s, {{"put", f.name}, {"size", f.size}, {"mark", f.mark}}) || !wait_line(s, rest, answer, 20, quit_)) { error = lost(); break; }
        if (answer.value("send", false)) {
            std::ifstream in(fs::u8path(f.path), std::ios::binary);
            XXH64_state_t* h = XXH64_createState();
            XXH64_reset(h, 0);
            bool fine = bool(in);
            for (uint64_t left = f.size; left && fine && !quit_;) {
                const size_t n = size_t(std::min<uint64_t>(left, buf.size()));
                fine = bool(in.read(buf.data(), std::streamsize(n))) && send_all(s, buf.data(), n);
                XXH64_update(h, buf.data(), n);
                left -= n;
                say(f.name + " " + std::to_string(int(100.0 * double(f.size - left) / double(f.size))) + "%");
            }
            const std::string sum = std::to_string(XXH64_digest(h));
            XXH64_freeState(h);
            answer = nullptr;
            // Svaret kan dröja när filen är stor och huvuddatorn spelar.
            if (!fine || quit_ || !send_line(s, {{"sum", sum}}) || !wait_line(s, rest, answer, 60, quit_)) { error = lost(); break; }
        }
        if (!answer.value("ok", false)) { error = lost(); break; }
        const std::string name = str(answer, "name");
        if (!safe_name(name)) { error = lost(); break; }
        if (name != f.name) out.renamed[f.name] = name;
    }
    if (error.empty() && !quit_) {
        say("Waiting for the main computer");
        if (!out.renamed.empty()) {
            json j = json::parse(changes, nullptr, false);
            for (const char* k : {"add", "set"}) if (j.contains(k)) for (auto& o : j[k]) if (o.contains("fields") && o["fields"].contains("file"))
                if (const auto r = out.renamed.find(str(o["fields"], "file")); r != out.renamed.end()) o["fields"]["file"] = r->second;
            changes = text(j);
        }
        answer = nullptr;
        if (!send_line(s, {{"changes", changes.size()}}) || !send_all(s, changes.data(), changes.size()) || !wait_line(s, rest, answer, 65, quit_)) error = lost();
        else if (!answer.value("done", false)) error = lost();
        else out.edit = uint64_t(num(answer, "edit"));
    }
    close_socket(s);
    finish(error);
}

// ---------- följare ----------

double Group::main_now() const { return follow_.now(steady()); }

bool Group::take_show(std::string& j, uint64_t* edit) {
    std::lock_guard<std::mutex> l(m_);
    if (!new_show_) return false;
    new_show_ = false;
    j = got_show_;
    if (edit) *edit = got_edit_;
    return true;
}

bool Group::take_state(std::string& j) {
    std::lock_guard<std::mutex> l(m_);
    if (!new_state_) return false;
    new_state_ = false;
    j = std::move(got_state_);
    return true;
}

void Group::report(double fps, uint64_t dropped, bool live) {
    std::lock_guard<std::mutex> l(m_);
    report_ = text({{"type", "status"}, {"files", status_.files}, {"files_total", status_.files_total}, {"bytes", status_.bytes}, {"bytes_total", status_.bytes_total},
                    {"rate", status_.rate}, {"clock_ms", follow_.error() * 1000}, {"rtt_ms", follow_.rtt() * 1000}, {"fps", fps}, {"dropped", dropped},
                    {"live", live}, {"show", wanted_version_}, {"problem", status_.error}}) + "\n";
}

Status Group::status() const {
    std::lock_guard<std::mutex> l(m_);
    Status s = status_;
    s.clock_ms = follow_.error() * 1000;
    s.rtt_ms = follow_.rtt() * 1000;
    return s;
}

void Group::run_follower() {
    bool other = false;                  // försök med reservdatorn varannan gång
    while (!quit_) {
        std::string host;
        { std::lock_guard<std::mutex> l(m_); host = other && !backup_host_.empty() ? backup_host_ : config_.host; }
        other = !other;
        const Socket s = connect_to(host, config_.port, quit_);
        sockaddr_in there{};
        const Socket u = s == NONE ? NONE : udp(0);
        if (s == NONE || u == NONE || !address(host, config_.port, there)) {
            if (s != NONE) close_socket(s);
            if (u != NONE) close_socket(u);
            for (int k = 0; k < 20 && !quit_; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        std::string in, out = text({{"type", "hello"}, {"protocol", PROTOCOL}, {"id", config_.id}, {"name", config_.name}, {"token", config_.token}, {"version", WLCUE_VERSION}}) + "\n";
        double heard = steady(), next_clock = 0, next_report = 0;
        size_t looked = 0;
        int asked = 0;
        bool dead = false;
        { std::lock_guard<std::mutex> l(m_); to_send_.clear(); }           // gamla tryck ska inte göras nu
        while (!quit_ && !dead) {
            const double t = steady();
            if (t >= next_clock) {
                next_clock = t + (asked++ < 20 ? 0.02 : 0.1);
                char q[16];
                std::memcpy(q, CLOCK, 8);
                std::memcpy(q + 8, &t, 8);
                ::sendto(u, q, 16, 0, reinterpret_cast<sockaddr*>(&there), sizeof there);
            }
            if (t >= next_report) {
                next_report = t + 0.5;
                std::lock_guard<std::mutex> l(m_);
                if (out.empty()) out = report_.empty() ? "{\"type\":\"ping\"}\n" : report_;
            }
            { std::lock_guard<std::mutex> l(m_); out += to_send_; to_send_.clear(); }
            fd_set r, w;
            FD_ZERO(&r); FD_ZERO(&w);
            FD_SET(s, &r); FD_SET(u, &r);
            if (!out.empty()) FD_SET(s, &w);
            timeval wait{0, 5000};
            if (::select(int(std::max(s, u)) + 1, &r, &w, nullptr, &wait) < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
            if (FD_ISSET(u, &r)) {
                char a[64];
                while (::recv(u, a, sizeof a, 0) == 24) {
                    double sent, theirs;
                    std::memcpy(&sent, a + 8, 8);
                    std::memcpy(&theirs, a + 16, 8);
                    if (!std::memcmp(a, CLOCK, 8)) follow_.sample(sent, steady(), theirs);
                }
            }
            if (FD_ISSET(s, &w)) {
                const auto n = ::send(s, out.data(), int(out.size()), SEND_FLAGS);
                if (n > 0) out.erase(0, size_t(n));
                else if (n < 0 && !would_block()) dead = true;
            }
            if (FD_ISSET(s, &r)) {
                char buf[65536];
                const auto n = ::recv(s, buf, sizeof buf, 0);
                if (n == 0 || (n < 0 && !would_block())) dead = true;
                else if (n > 0) { in.append(buf, size_t(n)); heard = t; }
                size_t from = 0;
                for (size_t end; (end = in.find('\n', std::max(from, looked))) != std::string::npos; from = end + 1) {
                    std::string line = in.substr(from, end - from);
                    if (line.rfind("{\"#\":", 0) == 0) {                  // läget kommer ofta: tolkas av huvudtråden
                        std::lock_guard<std::mutex> l(m_);
                        got_state_ = std::move(line);
                        new_state_ = true;
                        continue;
                    }
                    const json j = json::parse(line, nullptr, false);
                    if (!j.is_object()) { dead = true; break; }
                    const std::string type = str(j, "type");
                    std::lock_guard<std::mutex> l(m_);
                    if (type == "hello") { status_.connected = status_.waiting = true; status_.refused = false; status_.main_name = str(j, "name"); status_.error.clear(); }
                    else if (type == "allowed") {
                        status_.waiting = false;
                        if (config_.host != host) { config_.host = host; changed_ = true; }     // reservdatorn har tagit över
                    } else if (type == "group") {
                        backup_ = j.value("backup", false);
                        edit_ = j.value("edit", false);
                        backup_host_ = str(j, "host");
                        members_.clear();
                        auto add = [&](const json& k) { if (k.is_object()) members_.push_back({str(k, "id"), str(k, "name"), str(k, "token"), false, k.value("edit", false)}); };
                        if (backup_ && j.contains("members") && j["members"].is_array()) for (const auto& k : j["members"]) add(k);
                        if (backup_ && j.contains("main")) add(j["main"]);
                    }
                    else if (type == "refused") { status_.refused = true; status_.error = str(j, "error"); }
                    else if (type == "show") {
                        got_show_ = str(j, "show");
                        wanted_files_.clear();
                        if (j.contains("files") && j["files"].is_array())
                            for (const auto& f : j["files"]) {
                                File k;
                                k.name = str(f, "name"); k.size = uint64_t(num(f, "size")); k.mark = str(f, "mark");
                                if (safe_name(k.name) && safe_name(k.mark)) wanted_files_.push_back(k);
                            }
                        wanted_version_ = uint64_t(num(j, "version"));
                        got_edit_ = uint64_t(num(j, "edit"));
                        new_show_ = true;
                    }
                }
                in.erase(0, from);
                looked = in.size();
                if (in.size() > MAX_LINE) dead = true;
            }
            if (t - heard > 4) dead = true;
        }
        close_socket(s);
        close_socket(u);
        {
            std::lock_guard<std::mutex> l(m_);
            status_.connected = status_.waiting = false;
        }
        for (int k = 0; k < 10 && !quit_; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// Hämtar det som saknas. En avbruten fil fortsätter där den slutade, och byter namn först när hela är kontrollerad.
void Group::fetch_files() {
    Socket s = NONE;
    std::string rest;
    std::vector<char> buf(1 << 20);
    double asked = 0;
    auto hang_up = [&] { if (s != NONE) close_socket(s); s = NONE; rest.clear(); };
    auto fail = [&](const std::string& e) { std::lock_guard<std::mutex> l(m_); status_.error = e; };
    while (!quit_) {
        std::vector<File> files;
        bool may;
        uint64_t version;
        std::string host;
        {
            std::lock_guard<std::mutex> l(m_);
            files = wanted_files_;
            version = wanted_version_;
            may = status_.connected && !status_.waiting;
            host = config_.host;
        }
        const fs::path folder = fs::u8path(config_.folder);
        std::error_code ec;
        const File* next = nullptr;
        int have = 0;
        uint64_t bytes = 0, total = 0;
        for (const File& f : files) {
            total += f.size;
            uint64_t size = 0;
            std::error_code e;
            const fs::path p = folder / fs::u8path(f.name);
            const uint64_t there = fs::is_regular_file(p, e) ? fs::file_size(p, e) : 0;
            if (fs::exists(p, e) && there == f.size && mark_of(p.u8string(), size) == f.mark) { ++have; bytes += f.size; }
            else if (const auto l = config_.local.find(f.name); l != config_.local.end() && mark_of(l->second, size) == f.mark) { ++have; bytes += f.size; }
            else if (!next) next = &f;
        }
        {
            std::lock_guard<std::mutex> l(m_);
            if (version != wanted_version_) continue;
            status_.files = have;
            status_.files_total = int(files.size());
            status_.bytes = bytes;
            status_.bytes_total = total;
            if (!next) { status_.current.clear(); status_.rate = 0; }
        }
        if (!next || !may) {
            if (s != NONE && steady() - asked > 2.5) { asked = steady(); if (!send_line(s, {{"type", "ping"}})) hang_up(); }
            for (int k = 0; k < 10 && !quit_; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (!may) hang_up();
            continue;
        }
        fs::create_directories(folder, ec);
        const auto space = fs::space(folder, ec);
        const fs::path part = folder / fs::u8path("." + next->name + "." + next->mark + ".part"), to = folder / fs::u8path(next->name);
        uint64_t from = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
        if (from > next->size) { fs::remove(part, ec); from = 0; }
        if (!ec && space.available < next->size - from + (uint64_t(1) << 30)) {
            fail("The disk is full");
            for (int k = 0; k < 40 && !quit_; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (s == NONE) {
            s = connect_to(host, config_.port, quit_);
            if (s == NONE) { std::this_thread::sleep_for(std::chrono::milliseconds(500)); continue; }
            blocking(s, 5000);
            if (!send_line(s, {{"type", "files"}, {"id", config_.id}, {"token", config_.token}})) { hang_up(); continue; }
        }
        { std::lock_guard<std::mutex> l(m_); status_.current = next->name; }
        json answer;
        asked = steady();
        if (!send_line(s, {{"get", next->name}, {"mark", next->mark}, {"from", from}}) || !read_line(s, rest, answer)) { hang_up(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); continue; }
        if (!answer.value("ok", false)) { std::this_thread::sleep_for(std::chrono::milliseconds(500)); continue; }     // visningen håller på att ändras
        std::ofstream file(part, std::ios::binary | std::ios::app);
        XXH64_state_t* h = XXH64_createState();
        XXH64_reset(h, 0);
        bool fine = bool(file);
        double tick = steady();
        uint64_t since = 0;
        for (uint64_t left = uint64_t(num(answer, "bytes")); left && fine && !quit_;) {
            size_t n = 0;
            if (!rest.empty()) { n = size_t(std::min<uint64_t>({left, rest.size(), buf.size()})); std::memcpy(buf.data(), rest.data(), n); rest.erase(0, n); }
            else { const auto k = ::recv(s, buf.data(), int(std::min<uint64_t>(left, buf.size())), 0); if (k <= 0) { fine = false; break; } n = size_t(k); }
            fine = bool(file.write(buf.data(), std::streamsize(n)));
            XXH64_update(h, buf.data(), n);
            left -= n;
            bytes += n;
            since += n;
            if (const double t = steady(); t - tick > 0.25 || !left) {
                std::lock_guard<std::mutex> l(m_);
                status_.bytes = bytes + from;
                status_.rate = double(since) / std::max(0.001, t - tick) / 1e6;
                tick = t;
                since = 0;
            }
        }
        file.close();
        const std::string sum = std::to_string(XXH64_digest(h));
        XXH64_freeState(h);
        if (quit_) break;
        if (!fine || !file || !read_line(s, rest, answer)) { hang_up(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); continue; }
        uint64_t size = 0;
        if (str(answer, "sum") != sum || mark_of(part.u8string(), size) != next->mark) { fs::remove(part, ec); fail(next->name + " was damaged on the way and is sent again"); continue; }
        ec.clear();
        fs::rename(part, to, ec);
        if (ec) { fs::remove(to, ec); ec.clear(); fs::rename(part, to, ec); }        // Windows ersätter inte en fil som finns
        if (ec && fs::exists(to, ec)) {                                               // öppen här: den byts så fort den släpps
            { std::lock_guard<std::mutex> l(m_); in_use_ = to.u8string(); }
            fail(next->name + " is in use here and is replaced when it stops playing");
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        if (!fs::exists(to, ec)) { fail("Could not save " + next->name); std::this_thread::sleep_for(std::chrono::seconds(1)); continue; }
        std::lock_guard<std::mutex> l(m_);
        status_.error.clear();
        new_show_ = !got_show_.empty();  // cuerna kan nu öppna filen
    }
    hang_up();
}

// ---------- sökning ----------

std::vector<Found> Group::search() {
    control::init_sockets();
    if (search_socket_ == ~uintptr_t(0)) { const Socket s = udp(0); if (s == NONE) return found_; search_socket_ = uintptr_t(s); }
    const Socket s = Socket(search_socket_);
    if (steady() - searched_ > 1) {
        searched_ = steady();
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(config_.port));
        std::vector<uint32_t> to{INADDR_BROADCAST, INADDR_LOOPBACK};
        // Varje nätverkskort för sig: datorer med flera skickar annars bara på ett.
        for (const auto& ip : control::local_addresses()) { in_addr v{}; if (inet_pton(AF_INET, ip.c_str(), &v) == 1) to.push_back(ntohl(v.s_addr) | 255u); }
        for (const uint32_t ip : to) { a.sin_addr.s_addr = htonl(ip); ::sendto(s, ASK, 9, 0, reinterpret_cast<sockaddr*>(&a), sizeof a); }
    }
    for (int k = 0; k < 32; ++k) {
        char buf[1024];
        sockaddr_in from{};
        socklen_t n = sizeof from;
        const auto got = ::recvfrom(s, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &n);
        if (got <= 0) break;
        const json j = json::parse(buf, buf + got, nullptr, false);
        if (!j.is_object() || str(j, "app") != "WL Cue" || str(j, "id") == config_.id) continue;
        const Found f{str(j, "id"), str(j, "name").substr(0, 80), ip_of(from), int(num(j, "port")), steady()};
        const auto it = std::find_if(found_.begin(), found_.end(), [&](const Found& o) { return o.id == f.id; });
        if (it == found_.end()) found_.push_back(f);
        else if (f.host != "127.0.0.1") *it = f;
        else it->heard = f.heard;
    }
    // Den som har slutat svara, eller har börjat följa den här datorn, är ingen huvuddator längre.
    found_.erase(std::remove_if(found_.begin(), found_.end(), [](const Found& f) { return steady() - f.heard > 4; }), found_.end());
    std::vector<Found> out;
    std::lock_guard<std::mutex> l(m_);
    for (const auto& f : found_) if (const auto p = peers_.find(f.id); p == peers_.end() || !p->second.connected) out.push_back(f);
    return out;
}

}
