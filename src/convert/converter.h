#pragma once
// Kön för konvertering till WLC1: mäter hur lång tid varje fil tar på den här datorn, och konverterar dem som användaren säger ja till.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace convert {

enum class State { Asking, Queued, Running, Done, Failed, Canceled };

struct Item {
    uint64_t id = 0;
    std::string input, output;           // output bestäms när konverteringen börjar
    std::string codec;
    int width = 0, height = 0;
    double fps = 0, duration = 0;
    std::vector<uint32_t> cues;          // cuerna som ska få den nya filen
    uint64_t show = 0;                   // visningen de hör till

    State state = State::Asking;
    double seconds = -1;                 // Asking, Queued: beräknad tid. Running: tid kvar. -1 = vet inte än
    double original_bytes = 0;           // originalets storlek, 0 = vet inte
    double bytes = -1;                   // beräknad storlek på den nya filen
    bool unknown = false;                // tiden går inte att räkna ut i förväg
    int quality = 0;                     // bestäms när användaren säger ja
    double fraction = 0;
    std::string message;                 // fel, eller anmärkning när den är klar
    bool collected = false;

    double frames() const { return fps > 0 && duration > 0 ? fps * duration : 0; }
    double pixels() const { return frames() * width * height; }
};

class Converter {
public:
    ~Converter() { stop(); }
    void start(const std::string& program);   // programmet som konverterar, normalt WL Cue självt
    void stop();                              // avbryter allt. Halva filer tas bort.

    void ask(Item item);                      // lägg till en fil att fråga om. Mätningen börjar direkt.
    void set_quality(int q);                  // 1-4, som i WLC Batch Transcoder. Gäller det som inte har startat.
    int quality() const;
    void accept();                            // konvertera allt som är frågat om
    void decline();                           // behåll originalen
    void cancel(uint64_t id);
    void cancel_all();
    void clear_finished();

    std::vector<Item> items() const;
    std::vector<Item> collect();              // de som blivit klara sedan sist
    bool busy() const;                        // något konverteras eller väntar på sin tur
    // Ledigt utrymme på disken där filen ligger, i byte. -1 = vet inte
    static double free_space(const std::string& file);

private:
    struct Speed { double pixels_per_second = 0, bytes_per_pixel = 0; };
    void run();
    void measure(Item item, int quality);
    void convert(uint64_t id, int quality);
    void estimate();                          // med låset taget: räkna ut tid och storlek för det som väntar
    Item* find(uint64_t id);

    std::string program_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    mutable std::mutex m_;                    // skyddar allt nedanför
    std::condition_variable wake_;
    std::vector<Item> items_;
    std::map<std::string, Speed> speeds_;     // uppmätt hastighet per sorts fil och kvalitet
    uint64_t next_id_ = 1;
    int quality_ = 2;
};

}
