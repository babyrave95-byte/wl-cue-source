#pragma once
// Kopplar gruppen av datorer till programmet: huvuddatorn skickar visningen och det som spelar, följaren speglar det.
#include "show/engine.h"
#include "sync/changes.h"
#include "sync/group.h"
#include <map>
#include <string>

struct App;

namespace netsync {

std::string state_to_json(const show::EngineState& s, const std::string& run, bool live, double base = 0);     // base läggs till alla klocktider
bool state_from_json(const std::string& text, show::EngineState& s, std::string& run, bool& live);

class Link {
public:
    void init(const std::string& test_file);     // test_file: inställningarna läses därifrån i stället, i tester
    void stop() { group_.stop(); }
    void update(App& app);                       // varje bildruta, före motorn
    void publish(App& app);                      // varje bildruta, efter motorn

    // Ändrar rollen, namnet eller adressen. false = visningen måste sparas först.
    bool set_config(App& app, const Config& c);
    Config config() const { return group_.config(); }
    bool following() const { return group_.role() == Role::Follower && !preparing_; }
    // En extra dator, som huvuddatorn har sagt ja till: styr och ändrar visningen direkt, eller förbereder i en egen kopia.
    bool controls() const { return following() && !show_.empty() && !base_show_.is_null() && group_.may_edit(); }
    bool preparing() const { return preparing_; }
    bool set_prepare(App& app, bool on, bool discard);       // false = det finns ändringar som inte är skickade
    void send(App& app);                         // lägg in det förberedda i huvuddatorns visning
    void catch_up(App& app);                     // hämta det som har ändrats på huvuddatorn, och behåll det egna
    int unsent() const { return unsent_; }
    bool behind() const { return behind_; }      // huvuddatorns visning har ändrats
    bool touches_playing() const;                // det som ska skickas ändrar en cue som spelar nu
    bool sending() const { return !flying_.is_null() || waiting_edit_; }
    void order_live(bool on);
    void order_save();
    void keep_draft(App& app);                   // det som är förberett finns kvar om programmet stängs
    void take_over(App& app);                    // reservdatorn blir huvuddator, mitt i det som spelar
    Group& group() { return group_; }

private:
    void save();
    void begin(App& app);
    void apply_show(App& app, const std::string& json);
    bool read_show(App& app, json j, show::Workspace& next);
    json named(App& app, const show::Workspace& ws, std::vector<File>* files = nullptr);    // visningen med filernas namn i stället för platser
    void use_show(App& app, show::Workspace&& next, bool forget_undo);
    void rebase(App& app, const std::string& theirs);         // huvuddatorns visning, med det egna som inte är skickat ovanpå
    void count_changes(App& app);
    void deliver(App& app);
    void update_edits(App& app);                 // extra dator
    void take_edits(App& app);                   // huvuddator
    void hook(App& app);
    std::string draft_file() const;
    void keep_outputs(App& app);
    void step_down(App& app, const std::string& host);       // en annan dator har tagit över: följ den, utan avbrott
    std::function<bool(const show::Cue&)> shown_here(App& app) const;

    Group group_;
    std::string file_;                           // tom = datorns vanliga inställningar
    bool started_ = false, own_known_ = false;
    std::string run_;                            // den här starten av programmet
    std::string main_run_;
    std::map<std::string, std::string> names_;   // fil -> namnet som följarna får
    std::string sent_show_, outputs_, own_show_, show_;
    double next_look_ = 0, next_show_ = 0, next_report_ = 0;
    uint64_t sent_edits_ = ~uint64_t(0), sent_serial_ = 0;
    int live_ = -1;
    // Extra dator
    bool preparing_ = false, behind_ = false, draft_kept_ = false;
    json base_show_, flying_;                    // huvuddatorns visning som det egna bygger på, och det som är på väg dit
    std::string latest_;                         // huvuddatorns senaste, när den inte är inlagd än
    uint64_t waiting_edit_ = 0, latest_edit_ = 0, counted_edits_ = ~uint64_t(0);
    int unsent_ = 0;
    std::set<uint32_t> touched_, playing_;
    double next_edit_ = 0;
    uint32_t own_ids_ = 0;                       // nya cuer får nummer långt från huvuddatorns
    // Huvuddator
    uint64_t pending_edit_ = 0;
    double base_ = 0;                            // efter ett övertagande: gruppens klocka minus den egna
};

}
