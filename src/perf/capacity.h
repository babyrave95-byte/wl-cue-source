#pragma once
// Uppskattar hur många WLC1-filmer i 4K50 datorn kan spela samtidigt.
// Mäter samma väg som uppspelningen, i samma takt: en tråd per film läser 50 paket i sekunden från disken där visningens filmer
// ligger och packar upp dem, medan bilder skickas till grafikkortet och avkodas där. En film till läggs på tills något inte hinner.
// (Version 2 läste i full fart i alla trådar. Så ser ingen visning ut, och minnet tog slut för grafikkortet: 2 i stället för 3 till 5.)
// Görs bara när inget spelar, och avbryts så fort något startar.
#include "media/frame.h"
#include "perf/capacity_result.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace perf {

// Är någon ansluten med fjärrskrivbord? Namnet på programmet, eller tomt. Bara Windows. Tar några millisekunder.
std::string remote_desktop();

class CapacityTest {
public:
    ~CapacityTest() { stop(); }
    // Varje bildruta. 'files' = visningens filmer, hämtas bara när 'mark' har ändrats. 'draw' avkodar bilden n gånger
    // på grafikkortet och svarar med tiden i ms.
    using Files = std::function<std::vector<std::string>()>;
    using Draw = std::function<double(const media::FramePtr&, int n)>;
    void update(double now, bool idle, uint64_t mark, const std::string& gpu, const Files& files, const Draw& draw);
    void again();             // mät om, även om det finns ett sparat svar
    void stop();
    bool busy() const { return state_ != State::Rest; }
    bool take_news();         // true en gång när en ny mätning är klar
    Capacity result;

private:
    enum class State { Rest, Testing } state_ = State::Rest;
    void read_test(std::vector<std::string> files, std::string gpu, bool force);
    std::thread thread_;
    std::atomic<bool> quit_{false}, done_{false};
    bool wanted_ = true, force_ = false, news_ = false;
    uint64_t mark_ = ~uint64_t(0);
    double idle_since_ = -1;
    std::string gpu_, remote_;
    double next_look_ = 0;
    // Från tråden, giltigt när done_ är satt
    Capacity measured_;
    std::mutex draw_m_;
    media::FramePtr frame_;              // finns när grafikkortet ska arbeta
    std::vector<double> rounds_;         // ms per bild, i det här steget
    bool saved_ = false, ok_ = false;
    int batch_ = 1;
};

}
