#pragma once
// Tvåvägslänk till Companion-modulen: ett JSON-dokument per rad över TCP, samma upplägg som i WL TIMER.
// Ut: hello, sedan varje ämne (show, state) när det ändras, och ping så att en död länk märks.
// In: { id, cmd, args }, besvaras med { type: "reply", id, ok, error }.
// Nätverket sköts i en egen tråd. Kommandon hämtas och utförs av huvudtråden, så att motorn aldrig rörs från två håll.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace control {

enum class Access { Off, ThisComputer, Network };

struct Request {
    uint64_t client = 0;
    std::string line;                    // JSON, redan kontrollerad: ett objekt med texten "cmd"
    std::chrono::steady_clock::time_point at;
};

class Server {
public:
    ~Server() { stop(); }
    // hello är första raden till varje ny klient (JSON utan radbrytning).
    void start(Access access, int port, const std::string& hello);
    void stop();

    std::vector<Request> take();                              // kommandon som väntar
    void reply(uint64_t client, const std::string& json);
    void publish(const std::string& topic, const std::string& json); // skickas till alla, och till nya klienter

    int clients() const { return clients_; }
    bool listening() const { return listening_; }
    std::string error() const;           // tom = inget fel

private:
    struct Topic { std::string line; uint64_t version = 0; };
    void run(Access access, int port, std::string hello);
    void set_error(const std::string& e);

    std::thread thread_;
    std::atomic<bool> quit_{false}, listening_{false};
    std::atomic<int> clients_{0};
    mutable std::mutex m_;               // skyddar allt nedanför
    std::vector<Request> requests_;
    std::vector<std::pair<uint64_t, std::string>> replies_;
    std::map<std::string, Topic> topics_;
    std::string error_;
};

// Datorns IPv4-adresser, för att visa vad man skriver in i Companion.
std::vector<std::string> local_addresses();

}
