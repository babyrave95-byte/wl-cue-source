#include "control/control_server.h"
#include "control/sockets.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstring>


namespace control {

using Clock = std::chrono::steady_clock;

static constexpr size_t MAX_CLIENTS = 16;                // ryms i select på alla system
static constexpr size_t MAX_LINE = 65536;
static constexpr size_t MAX_WAITING = 256;               // kommandon som huvudtråden inte hunnit med
static constexpr size_t MAX_UNSENT = 4 * 1024 * 1024;    // en mottagare som slutat läsa får inte fylla minnet
static constexpr auto PING = std::chrono::seconds(2);
static constexpr auto RETRY = std::chrono::seconds(3);

std::vector<std::string> local_addresses() {
    init_sockets();
    std::vector<std::string> out;
    auto add = [&](const sockaddr* a) {
        char text[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a)->sin_addr, text, sizeof text);
        const std::string s = text;
        if (!s.empty() && s.rfind("127.", 0) != 0 && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
#if defined(_WIN32)
    char host[256] = "";
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    if (gethostname(host, sizeof host) == 0 && getaddrinfo(host, nullptr, &hints, &list) == 0) {
        for (auto* a = list; a; a = a->ai_next) add(a->ai_addr);
        freeaddrinfo(list);
    }
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (auto* a = list; a; a = a->ifa_next)
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && (a->ifa_flags & IFF_UP)) add(a->ifa_addr);
        freeifaddrs(list);
    }
#endif
    return out;
}

void Server::start(Access access, int port, const std::string& hello) {
    stop();
    if (access == Access::Off) return;
    init_sockets();
    quit_ = false;
    thread_ = std::thread([this, access, port, hello] { run(access, port, hello); });
}

void Server::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    listening_ = false;
    clients_ = 0;
    std::lock_guard<std::mutex> lock(m_);
    requests_.clear();
    replies_.clear();
    error_.clear();
}

std::string Server::error() const {
    std::lock_guard<std::mutex> lock(m_);
    return error_;
}

void Server::set_error(const std::string& e) {
    std::lock_guard<std::mutex> lock(m_);
    error_ = e;
}

std::vector<Request> Server::take() {
    std::lock_guard<std::mutex> lock(m_);
    std::vector<Request> out;
    out.swap(requests_);
    return out;
}

void Server::reply(uint64_t client, const std::string& json) {
    std::lock_guard<std::mutex> lock(m_);
    replies_.push_back({client, json + "\n"});
}

void Server::publish(const std::string& topic, const std::string& json) {
    std::lock_guard<std::mutex> lock(m_);
    Topic& t = topics_[topic];
    const std::string line = json + "\n";
    if (t.line == line) return;
    t.line = line;
    ++t.version;
}

void Server::run(Access access, int port, std::string hello) {
    struct Client {
        uint64_t id;
        Socket socket;
        std::string in, out;
        std::map<std::string, uint64_t> sent;             // senaste versionen av varje ämne
        bool dead = false;
    };
    std::vector<Client> clients;
    Socket listener = NONE;
    uint64_t next_id = 1;
    auto next_try = Clock::now();
    auto next_ping = Clock::now() + PING;

    auto read = [&](Client& c) {
        char buf[8192];
        for (;;) {
            const auto n = ::recv(c.socket, buf, sizeof buf, 0);
            if (n == 0 || (n < 0 && !would_block())) { c.dead = true; return; }
            if (n < 0) break;
            c.in.append(buf, size_t(n));
            if (c.in.size() > MAX_LINE * 4) break;        // resten får vänta till nästa varv
        }
        size_t from = 0;
        for (size_t end; (end = c.in.find('\n', from)) != std::string::npos; from = end + 1) {
            std::string line = c.in.substr(from, end - from);
            if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
            // Allt annat än vårt eget format är inte till oss, till exempel en webbsida som försöker nå porten.
            const auto j = nlohmann::json::parse(line, nullptr, false);
            if (line.size() > MAX_LINE || !j.is_object() || !j.contains("cmd") || !j["cmd"].is_string()) { c.dead = true; return; }
            std::lock_guard<std::mutex> lock(m_);
            if (requests_.size() >= MAX_WAITING) { c.dead = true; return; }
            requests_.push_back({c.id, std::move(line), Clock::now()});
        }
        c.in.erase(0, from);
        if (c.in.size() > MAX_LINE) c.dead = true;
    };

    while (!quit_) {
        const auto t = Clock::now();
        if (listener == NONE && t >= next_try) {
            listener = open_listener(access, port);
            next_try = t + RETRY;
            if (listener != NONE) set_error("");
            else set_error(in_use() ? "Port " + std::to_string(port) + " is used by another program" : "Could not open port " + std::to_string(port));
            listening_ = listener != NONE;
        }
        if (listener == NONE) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }

        // Det som ska ut
        {
            std::lock_guard<std::mutex> lock(m_);
            for (auto& [id, text] : replies_)
                for (auto& c : clients) if (c.id == id) c.out += text;
            replies_.clear();
            for (auto& c : clients) {
                // Den som inte hunnit läsa förra läget får bara det senaste när den är ikapp.
                if (!c.out.empty()) continue;
                for (const auto& [name, topic] : topics_) {
                    uint64_t& sent = c.sent[name];
                    if (sent != topic.version) { c.out += topic.line; sent = topic.version; }
                }
            }
        }
        if (t >= next_ping) {
            next_ping = t + PING;
            for (auto& c : clients) c.out += "{\"type\":\"ping\"}\n";
        }

        fd_set readable, writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        FD_SET(listener, &readable);
        Socket top = listener;
        for (auto& c : clients) {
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
                const auto n = ::send(c.socket, c.out.data(), int(std::min<size_t>(c.out.size(), 1 << 20)), SEND_FLAGS);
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
                    c.id = next_id++;
                    c.socket = s;
                    c.out = hello + "\n";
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
