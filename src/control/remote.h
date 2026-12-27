#pragma once
// Fjärrstyrningen: översätter kommandon från Companion till åtgärder i programmet, och berättar vad programmet gör.
#include "control/control_server.h"
#include <chrono>
#include <string>

struct App;

namespace control {

// Hör till datorn, inte till arbetsfilen: porten ska inte ändras när man öppnar en annan visning.
struct Config {
    Access access = Access::ThisComputer;
    int port = 4873;                     // 4870-4872 används av WL TIMER
};

class Remote {
public:
    void init(int port_override);        // läser inställningarna och startar. port_override > 0 används i tester och sparas inte.
    void update(App& app);               // varje bildruta: utför kommandon och skicka det som ändrats
    void set_config(const Config& c);    // sparar och startar om länken
    void stop() { server_.stop(); }
    const Config& config() const { return config_; }
    const Server& server() const { return server_; }

private:
    void publish(App& app);
    void restart();

    Config config_;
    Server server_;
    bool temporary_ = false;
    std::chrono::steady_clock::time_point next_state_{}, next_show_{}, last_master_{};
    uint64_t show_hash_ = 0;
};

}
