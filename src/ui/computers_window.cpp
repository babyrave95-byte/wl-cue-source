// Fönstret för flera datorer i samma visning, och raden om dem i statusraden.
#include "ui/computers_window.h"
#include "app.h"
#include "control/control_server.h"
#include "ui/theme.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

using netsync::Config;
using netsync::Role;

namespace ui {

namespace {

std::string size_text(double bytes) {
    char s[32];
    if (bytes >= 1e9) std::snprintf(s, sizeof s, "%.1f GB", bytes / 1e9);
    else std::snprintf(s, sizeof s, "%.0f MB", std::ceil(bytes / 1e6));
    return s;
}

std::string time_text(double s) {
    if (s < 60) return "less than a minute left";
    if (s < 3600) return "about " + std::to_string(int(std::ceil(s / 60))) + " min left";
    return "about " + std::to_string(int(s / 3600)) + " h " + std::to_string(int(s / 60) % 60) + " min left";
}

void row(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(150 * ImGui::GetFontSize() / 15);
}

// Ett textfält som gäller när man är klar med det.
bool field(const char* id, std::string& value, float w) {
    static ImGuiID typing = 0;
    static char buf[1024];
    const ImGuiID me = ImGui::GetID(id);
    char show[1024];
    std::snprintf(show, sizeof show, "%s", value.c_str());
    ImGui::SetNextItemWidth(w);
    ImGui::InputText(id, typing == me ? buf : show, sizeof show);
    if (ImGui::IsItemActive() && typing != me) { typing = me; std::memcpy(buf, show, sizeof buf); }
    if (!ImGui::IsItemDeactivated()) return false;
    const bool changed = typing == me && value != buf;
    if (changed) value = buf;
    typing = 0;
    return changed;
}

void files_text(int have, int total, uint64_t bytes, uint64_t all, double rate) {
    if (!total) { ImGui::TextDisabled("No files in the show"); return; }
    if (have >= total) { ImGui::TextColored(color::running, "Has all %d files", total); return; }
    const double left = double(all > bytes ? all - bytes : 0);
    ImGui::ProgressBar(all ? float(double(bytes) / double(all)) : 0.0f, ImVec2(-1, 0), (std::to_string(have) + " of " + std::to_string(total) + " files").c_str());
    if (rate > 0.05) ImGui::TextDisabled("%s left, %.0f MB/s, %s", size_text(left).c_str(), rate, time_text(left / 1e6 / rate).c_str());
    else ImGui::TextDisabled("%s left", size_text(left).c_str());
}

void draw_main(App& app) {
    auto& g = app.sync.group();
    ImGui::SeparatorText("Computers that follow this one");
    if (const std::string e = g.error(); !e.empty()) { ImGui::TextColored(color::danger, "%s", e.c_str()); return; }
    for (const auto& f : g.search()) {
        ImGui::TextColored(color::standby, "%s is also a main computer on this network.", f.name.c_str());
        ImGui::SameLine();
        ImGui::PushID(f.id.c_str());
        if (ImGui::SmallButton("Follow it")) { Config n = app.sync.config(); n.role = Role::Follower; n.host = f.host; if (!app.sync.set_config(app, n)) app.set_status("Save the show first"); ImGui::PopID(); return; }
        ImGui::PopID();
    }
    const auto peers = g.peers();
    std::vector<netsync::Known> away;
    const Config mine = app.sync.config();
    for (const auto& k : mine.allowed)
        if (std::none_of(peers.begin(), peers.end(), [&](const auto& p) { return p.id == k.id; })) away.push_back(k);
    if (peers.empty() && away.empty()) {
        ImGui::TextWrapped("None yet. Open WL Cue on the other computer, choose Window > Computers, and let it follow this computer.");
        return;
    }
    if (!ImGui::BeginTable("peers", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) return;
    ImGui::TableSetupColumn("Computer", ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn("Files", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("Picture", ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn("##do", ImGuiTableColumnFlags_WidthStretch, 0.7f);
    ImGui::TableHeadersRow();
    for (const auto& p : peers) {
        ImGui::PushID(p.id.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(p.name.c_str());
        if (!p.connected) ImGui::TextColored(color::danger, "Not connected");
        else if (!p.allowed) ImGui::TextColored(color::standby, "Wants to follow");
        else ImGui::TextColored(color::running, "Connected");
        ImGui::TextDisabled("%s", p.address.c_str());
        ImGui::TableNextColumn();
        if (p.allowed && p.connected) {
            if (p.same_show) files_text(p.files, p.files_total, p.bytes, p.bytes_total, p.rate);
            else ImGui::TextDisabled("Getting the show");
            if (!p.problem.empty()) ImGui::TextColored(netsync::only_waiting(p.problem) ? color::standby : color::danger, "%s", p.problem.c_str());
        } else if (!p.allowed) ImGui::TextWrapped("It gets the show and its files when you say yes.");
        ImGui::TableNextColumn();
        if (p.allowed && p.connected) {
            ImGui::Text("%s, %.0f fps", p.live ? "Live" : "Not live", p.fps);
            if (p.dropped) ImGui::TextColored(color::standby, "%llu dropped", static_cast<unsigned long long>(p.dropped));
            const bool distant = std::abs(p.clock_ms) > 5 || p.rtt_ms > 20;
            ImGui::TextColored(distant ? color::standby : color::muted, "Clock within %.1f ms", std::max(0.1, std::max(std::abs(p.clock_ms), p.rtt_ms / 2)));
            if (distant) ImGui::SetItemTooltip("The network is slow or uneven. Use a cable instead of wifi.");
        }
        ImGui::TableNextColumn();
        if (p.allowed) {
            bool backup = p.backup;
            if (ImGui::Checkbox("Backup", &backup)) g.set_backup(p.id, backup);
            ImGui::SetItemTooltip("This computer can take over with one press if the main computer stops working");
            bool edit = p.edit;
            if (ImGui::Checkbox("May edit", &edit)) g.set_edit(p.id, edit);
            ImGui::SetItemTooltip("This computer can run the show, change it, and prepare the next part without anyone seeing it");
        }
        if (!p.allowed && ImGui::Button("Allow", ImVec2(-1, 0))) g.allow(p.id);
        if (ImGui::Button(p.allowed ? "Remove" : "No", ImVec2(-1, 0))) g.forget(p.id);
        ImGui::PopID();
    }
    for (const auto& k : away) {
        ImGui::PushID(k.id.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(k.name.c_str());
        ImGui::TextDisabled("Not connected");
        ImGui::TableSetColumnIndex(3);
        if (ImGui::Button("Remove", ImVec2(-1, 0))) g.forget(k.id);
        ImGui::PopID();
    }
    ImGui::EndTable();
    ImGui::TextDisabled("The show and its files are sent by themselves when you change something.\nWhile a cue is playing, files are sent slowly so that the show comes first.");
}

// Knapparna för en extra dator: styr visningen, eller förbered i en egen kopia.
void draw_editor(App& app) {
    auto& link = app.sync;
    auto& g = link.group();
    const bool preparing = link.preparing();
    if (!preparing && !g.may_edit()) return;
    const std::string main = g.status().main_name.empty() ? "the main computer" : g.status().main_name;
    ImGui::Spacing();
    ImGui::SeparatorText("Work from this computer");
    int mode = preparing ? 1 : 0;
    static double leave = -100;
    const bool leaving = preparing && link.unsent() && ImGui::GetTime() - leave < 5;
    if (ImGui::RadioButton("Run the show", &mode, 0) && preparing) {
        if (!link.set_prepare(app, false, false) && !link.sending()) leave = ImGui::GetTime();
    }
    ImGui::SetItemTooltip("GO, stop and every change happen on the main computer at once");
    ImGui::SameLine();
    ImGui::BeginDisabled(!preparing && (g.is_backup() || link.sending() || link.unsent()));
    if (ImGui::RadioButton("Prepare without showing", &mode, 1) && !preparing) link.set_prepare(app, true, false);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(g.is_backup() ? "The backup must follow the show the whole time" : "Work on a copy. Nothing is seen or heard until you send it.");
    if (!preparing) return;
    if (leaving) {
        ImGui::TextColored(color::standby, "Send what you have prepared first, or throw it away:");
        ImGui::SameLine();
        if (ImGui::SmallButton("Throw away")) { leave = -100; link.set_prepare(app, false, true); return; }
    }
    static double sure = -100;
    const int n = link.unsent();
    const bool playing = link.touches_playing(), again = ImGui::GetTime() - sure < 5;
    const std::string label = link.sending() ? g.sending().empty() ? "Sending" : g.sending() : !n ? "Nothing to send" : !g.may_edit() ? "Not connected to " + main
        : playing && again ? "Press again: this changes a cue that is playing" : "Send " + std::to_string(n) + (n == 1 ? " change" : " changes") + " to " + main;
    ImGui::BeginDisabled(!n || link.sending() || !g.may_edit());
    if (ImGui::Button((label + "###send").c_str(), ImVec2(-1, 40 * app.ui_scale))) {
        if (playing && !again) sure = ImGui::GetTime();
        else { sure = -100; link.send(app); }
    }
    ImGui::EndDisabled();
    if (link.behind() && !link.sending()) {
        ImGui::TextColored(color::standby, "The show has changed on %s.", main.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Get the changes")) link.catch_up(app);
        ImGui::SetItemTooltip("What you have prepared stays");
    }
}

void draw_follower(App& app) {
    const Config c = app.sync.config();
    auto& g = app.sync.group();
    const auto st = g.status();
    ImGui::SeparatorText("Main computer");
    if (st.connected && !st.waiting) {
        ImGui::TextColored(color::running, app.sync.preparing() ? "Connected to %s" : "Following %s", st.main_name.c_str());
        ImGui::TextDisabled("Clock within %.1f ms", std::max(0.1, std::max(std::abs(st.clock_ms), st.rtt_ms / 2)));
        ImGui::Spacing();
        files_text(st.files, st.files_total, st.bytes, st.bytes_total, st.rate);
        if (!st.current.empty()) ImGui::TextDisabled("%s", st.current.c_str());
    } else if (st.connected) ImGui::TextColored(color::standby, "Waiting for a yes on %s, in Window > Computers", st.main_name.c_str());
    else if (!c.host.empty()) ImGui::TextColored(color::standby, "Looking for the main computer at %s", c.host.c_str());
    if (!st.error.empty()) ImGui::TextColored(netsync::only_waiting(st.error) ? color::standby : color::danger, "%s", st.error.c_str());
    if (g.is_backup()) {
        ImGui::Spacing();
        static double asked = -100;
        const bool sure = !st.connected || ImGui::GetTime() - asked < 4;
        ImGui::PushStyleColor(ImGuiCol_Button, st.connected ? ImGui::GetStyleColorVec4(ImGuiCol_Button) : color::danger);
        const std::string label = !st.connected ? "Take over now###over" : sure ? "Press again to take over from " + st.main_name + "###over" : "Take over from " + st.main_name + "###over";
        const bool pressed = ImGui::Button(label.c_str(), ImVec2(-1, 40 * app.ui_scale));
        ImGui::PopStyleColor();
        if (pressed && sure) { asked = -100; app.sync.take_over(app); return; }
        if (pressed) asked = ImGui::GetTime();
        ImGui::TextWrapped("This computer is the backup. When it takes over it goes on where the show is, with sound, and the other computers follow it.");
    }
    draw_editor(app);
    if (!st.connected && !g.is_backup()) {
        ImGui::Spacing();
        const auto found = g.search();
        for (const auto& f : found) {
            ImGui::PushID(f.id.c_str());
            if (ImGui::Button(("Follow " + f.name).c_str())) { Config n = c; n.host = f.host; app.sync.set_config(app, n); ImGui::PopID(); return; }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", f.host.c_str());
            ImGui::PopID();
        }
        if (found.empty()) ImGui::TextDisabled("No main computer found on the network yet. You can also write its address:");
    }
    Config n = c;
    row("Address");
    if (field("##host", n.host, 220 * app.ui_scale)) { app.sync.set_config(app, n); return; }
    row("Save files in");
    if (field("##folder", n.folder, -1) && !n.folder.empty()) { app.sync.set_config(app, n); return; }
    ImGui::Spacing();
    if (app.sync.preparing()) ImGui::TextWrapped("You can play cues here to try them, with sound. The main computer is not affected.");
    else if (g.may_edit()) ImGui::TextWrapped("What you do here happens on the main computer at once. The screens in Window > Outputs are this computer's own. This computer plays no sound.");
    else ImGui::TextWrapped("The show is changed and started on the main computer. Here you choose the screens, in Window > Outputs. This computer plays no sound.\nTo work from here, tick May edit for this computer on the main computer.");
}

}

void draw_computers_window(App& app) {
    if (!app.sync_window) return;
    ImGui::SetNextWindowSize(ImVec2(720 * app.ui_scale, 460 * app.ui_scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("Computers", &app.sync_window)) {
        Config c = app.sync.config();
        int role = int(c.role);
        const int before = role;
        ImGui::RadioButton("Only this computer", &role, int(Role::Alone));
        ImGui::SameLine();
        ImGui::RadioButton("Main computer", &role, int(Role::Main));
        ImGui::SetItemTooltip("Others can follow this computer: same show, same GO, in sync");
        ImGui::SameLine();
        ImGui::RadioButton("Follow another computer", &role, int(Role::Follower));
        ImGui::SetItemTooltip("Gets the show and the files from the main computer and plays along on its own screens");
        static bool unsaved = false;
        if (role != before) {
            c.role = Role(role);
            unsaved = !app.sync.set_config(app, c);
        }
        if (unsaved && app.ws.dirty) ImGui::TextColored(color::standby, "Save the show first. It is put away while this computer follows another one.");
        else unsaved = false;
        c = app.sync.config();
        row("This computer");
        if (field("##name", c.name, 220 * app.ui_scale) && !c.name.empty()) app.sync.set_config(app, c);
        ImGui::Spacing();
        if (app.sync.config().role == Role::Main) {
            static std::string where;
            static double read_at = -100;
            if (ImGui::GetTime() - read_at > 5) {
                read_at = ImGui::GetTime();
                where.clear();
                for (const auto& a : control::local_addresses()) where += (where.empty() ? "" : ", ") + a;
            }
            row("Address");
            ImGui::TextUnformatted(where.empty() ? "no network" : where.c_str());
            draw_main(app);
        } else if (app.sync.config().role == Role::Follower) draw_follower(app);
        else ImGui::TextWrapped("Play one show on several computers. One is the main computer, where you build and run the show. The others follow it and show their own screens.");
    }
    ImGui::End();
}

void draw_computers_status(App& app) {
    const Role role = app.sync.config().role;
    if (role == Role::Alone) return;
    char label[160];
    bool warn = false;
    auto& g = app.sync.group();
    if (role == Role::Main) {
        int on = 0, asks = 0, busy = 0, all = int(app.sync.config().allowed.size());
        for (const auto& p : g.peers()) {
            if (!p.allowed) ++asks;
            else if (p.connected) { ++on; if (!p.same_show || p.files < p.files_total) ++busy; }
        }
        warn = asks || busy || on < all || !g.error().empty();
        if (asks) std::snprintf(label, sizeof label, "%d computer(s) want to follow###sync", asks);
        else std::snprintf(label, sizeof label, "%d of %d computers follow%s###sync", on, std::max(on, all), busy ? ", sending files" : "");
    } else {
        const auto st = g.status();
        warn = !st.connected || st.waiting || st.files < st.files_total || app.sync.unsent() || app.sync.behind();
        const int n = app.sync.unsent();
        if (app.sync.preparing()) {
            if (app.sync.sending()) std::snprintf(label, sizeof label, "%s###sync", g.sending().empty() ? "Sending" : g.sending().c_str());
            else if (n) std::snprintf(label, sizeof label, "Preparing: %d change%s not sent###sync", n, n == 1 ? "" : "s");
            else std::snprintf(label, sizeof label, "Preparing a copy%s###sync", app.sync.behind() ? ", the show has changed" : "");
        }
        else if (app.sync.controls()) std::snprintf(label, sizeof label, "Running the show on %s%s###sync", st.main_name.c_str(), app.sync.sending() ? ", sending" : "");
        else if (!st.connected && g.is_backup()) std::snprintf(label, sizeof label, "Main computer lost: take over###sync");
        else if (!st.connected) std::snprintf(label, sizeof label, app.sync.config().host.empty() ? "Choose a main computer###sync" : "Main computer not found###sync");
        else if (st.waiting) std::snprintf(label, sizeof label, "Waiting for a yes on %s###sync", st.main_name.c_str());
        else std::snprintf(label, sizeof label, "Following %s%s###sync", st.main_name.c_str(), st.files < st.files_total ? ", getting files" : "");
    }
    ImGui::SameLine(0, 24 * app.ui_scale);
    if (warn) ImGui::PushStyleColor(ImGuiCol_Text, color::standby);
    if (ImGui::SmallButton(label)) app.sync_window = true;
    if (warn) ImGui::PopStyleColor();
}

}
