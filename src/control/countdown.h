#pragma once
// Nedräkning till WL TIMER. WL Cue svarar på samma frågor som QLab 5 (OSC över TCP med SLIP), så att WL TIMER
// kan räkna ner cuerna utan att ändras. Bara läsning: inget som kommer den här vägen kan starta, stoppa eller ändra något.
#include "control/control_server.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct App;

namespace control {

struct PlayingCue {
    std::string id, number, name, type;
    bool paused = false;
    bool active = true;                  // själva handlingen pågår (inte pre-wait, inte stillastående sista bild)
    bool endless = false;
    double length = 0;                   // sekunder, alla varv. 0 = har inget slut
    double elapsed = 0;                  // vid tiden at
    std::chrono::steady_clock::time_point at;
};

struct CountdownConfig {
    Access access = Access::ThisComputer;
    int port = 53000;                    // samma som QLab, och det som WL TIMER har från början
};

class Countdown {
public:
    ~Countdown() { stop(); }
    void init(int port_override);        // läser inställningarna och startar. port_override > 0 används i tester och sparas inte.
    void set_config(const CountdownConfig& c);
    const CountdownConfig& config() const { return config_; }
    void update(const App& app);         // varje bildruta
    void stop();
    int clients() const { return clients_; }
    std::string error() const;

private:
    void restart();
    void run(Access access, int port);
    std::string answer(const std::string& address, const std::vector<std::string>& args);   // JSON, tomt = inget svar
    void set_error(const std::string& e);

    CountdownConfig config_;
    bool temporary_ = false;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> clients_{0};
    mutable std::mutex m_;               // skyddar allt nedanför
    std::string show_, error_;
    std::vector<PlayingCue> cues_;
    uint64_t version_ = 0;               // ökar när en cue startar, stoppas eller pausas
};

}
