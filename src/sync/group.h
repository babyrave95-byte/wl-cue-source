#pragma once
// Flera datorer i samma visning. Huvuddatorn har visningen, klockan och filerna. Följarna ansluter till den.
//  - TCP, ett JSON-dokument per rad: hälsning, visningen, läget (allt som spelar) och följarens status.
//  - UDP på samma port: klockan, och frågan "vem är huvuddator här?" till hela nätverket.
//  - TCP, en egen anslutning per följare: filerna.
// Ingen följare får visningen eller filer förrän den har godkänts på huvuddatorn.
#include "sync/clock.h"
#include "sync/files.h"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace netsync {

enum class Role { Alone, Main, Follower };

struct Known { std::string id, name, token; bool backup = false, edit = false; };     // edit: får styra och ändra visningen

struct Config {
    bool prepare = false;                // extra dator: arbetar på en egen kopia, som inte syns för någon
    Role role = Role::Alone;
    std::string id, name, token;         // den här datorn. 'token' är hemlig och visar att det är samma följare nästa gång
    int port = 4880;
    std::string host;                    // följare: huvuddatorns adress
    std::string folder;                  // följare: hit kommer filerna
    std::vector<Known> allowed;          // huvuddator: godkända följare
    std::map<std::string, std::string> local;    // följare som nyss var huvuddator: filer som redan finns, namn -> plats
};

struct Peer {
    std::string id, name, address, version, problem;
    bool allowed = false, connected = false, live = false, backup = false, edit = false;
    int files = 0, files_total = 0;
    uint64_t bytes = 0, bytes_total = 0;
    double rate = 0;                     // MB/s
    double clock_ms = 0, rtt_ms = 0;     // senaste rättelsen av klockan, och tiden fram och tillbaka
    uint64_t dropped = 0;
    double fps = 0;
    bool same_show = false;              // har den visning som gäller nu
};

struct Found { std::string id, name, host; int port = 0; double heard = 0; };

// Ett besked om något som löser sig av sig självt, inte ett fel.
inline bool only_waiting(const std::string& problem) { return problem.find(" is in use here") != std::string::npos; }

struct Status {                          // följarens
    bool connected = false, waiting = false, refused = false;
    std::string main_name, error;
    int files = 0, files_total = 0;
    uint64_t bytes = 0, bytes_total = 0;
    double rate = 0, clock_ms = 0, rtt_ms = 0;
    std::string current;                 // filen som kommer nu
};

class Group {
public:
    ~Group() { stop(); }
    void start(const Config& c);
    void stop();
    Config config() const { std::lock_guard<std::mutex> l(m_); return config_; }
    Role role() const { return role_; }
    std::string error() const;

    // Huvuddator
    void set_clock(std::function<double()> now) { clock_ = std::move(now); }     // får anropas från en annan tråd
    void set_show(const std::string& json, const std::vector<File>& files, uint64_t edit = 0);     // märkena räknas ut i bakgrunden
    void set_state(const std::string& json);
    void set_busy(bool playing) { busy_ = playing; }    // filer skickas långsamt medan något spelar
    std::vector<Peer> peers() const;
    void allow(const std::string& id);
    void forget(const std::string& id);
    void set_backup(const std::string& id, bool on);           // högst en
    void set_edit(const std::string& id, bool on);
    bool take_order(std::string& json);                        // ett tryck från en extra dator
    // Ändringar från en extra dator. Svara med edit_done när de är inlagda, efter att den nya visningen har lämnats till set_show.
    struct Edit { uint64_t id = 0; std::string from, changes; std::map<std::string, std::string> files; };     // files: namn -> plats
    bool take_edit(Edit& e);
    void edit_done(uint64_t id, const std::string& error);
    bool take_step_down(std::string& host);                    // reservdatorn har tagit över
    bool config_changed() { return changed_.exchange(false); }

    // Följare
    double main_now() const;
    bool clock_ready() const { return follow_.ready(); }
    bool may_edit() const { std::lock_guard<std::mutex> l(m_); return edit_ && status_.connected && !status_.waiting; }
    void order(const std::string& json);                       // skicka ett tryck till huvuddatorn
    // Skickar ändringar, först filerna och sedan 'changes'. En i taget. En fil kan få ett annat namn hos huvuddatorn.
    struct Sent { bool ok = false; std::string error; uint64_t edit = 0; std::map<std::string, std::string> renamed; };
    void send_edit(const std::string& changes, const std::vector<File>& files);
    bool take_sent(Sent& s);
    std::string sending() const { std::lock_guard<std::mutex> l(m_); return sending_; }     // "film.mp4 43%"
    void set_prepare(bool on) { std::lock_guard<std::mutex> l(m_); config_.prepare = on; }
    void set_local(const std::map<std::string, std::string>& local);                          // filer som inte behöver hämtas
    // true = en ny visning, eller en fil i den har kommit fram. edit: den senaste ändringen som finns med i just den visningen.
    bool take_show(std::string& json, uint64_t* edit = nullptr);
    bool take_state(std::string& json);
    void report(double fps, uint64_t dropped, bool live);
    Status status() const;
    std::string take_in_use();           // en fil här som är öppen och ska bytas mot en ny
    bool is_backup() const { std::lock_guard<std::mutex> l(m_); return backup_; }
    std::vector<Known> members() const { std::lock_guard<std::mutex> l(m_); return members_; }
    void say_take_over();                // berättar för huvuddatorn, om den lever
    std::vector<Found> search();         // svaren hittills. Frågar nätverket högst en gång i sekunden

private:
    void run_main();
    void run_follower();
    void send_files(uintptr_t socket, std::string rest);
    void fetch_files();
    void receive_edit(uintptr_t socket, std::string rest, std::string id);
    void deliver_edit(std::string changes, std::vector<File> files);
    void mark_files();
    void set_error(const std::string& e);

    Config config_;
    std::atomic<Role> role_{Role::Alone};
    std::atomic<bool> quit_{false}, busy_{false}, changed_{false};
    std::thread net_, work_;
    mutable std::mutex m_;
    std::string error_;
    std::function<double()> clock_;
    // Huvuddator
    std::string show_text_, show_line_, state_line_;
    std::vector<File> show_files_;       // med märken
    bool to_mark_ = false;
    uint64_t show_version_ = 0, state_version_ = 0;
    std::map<std::string, Peer> peers_;
    std::vector<std::thread> senders_;
    uint64_t group_version_ = 1;         // vem som är reserv, och vilka som är med
    std::string step_down_;
    std::vector<std::string> orders_;
    std::vector<Edit> edits_;
    std::map<uint64_t, std::string> answers_;                         // "" = inlagd
    std::map<std::string, std::string> received_;                      // namn -> plats
    uint64_t next_edit_ = 1, show_edit_ = 0;
    // Följare
    FollowClock follow_;
    bool backup_ = false, edit_ = false;
    std::string to_send_, sending_;
    std::thread edit_thread_;
    std::atomic<bool> editing_{false};
    std::vector<Sent> sent_;
    uint64_t got_edit_ = 0;
    std::vector<Known> members_;         // bara hos reservdatorn
    std::string backup_host_, in_use_;
    std::atomic<uint64_t> next_part_{1};
    std::mutex place_m_;                 // en mottagen film i taget får sitt riktiga namn
    Status status_;
    std::string got_show_, got_state_, main_mark_;
    std::vector<File> wanted_files_;
    uint64_t wanted_version_ = 0;
    bool new_show_ = false, new_state_ = false;
    std::string report_;
    // Sökning
    uintptr_t search_socket_ = ~uintptr_t(0);
    double searched_ = -10;
    std::vector<Found> found_;
};

std::string random_id(int bytes);

}
