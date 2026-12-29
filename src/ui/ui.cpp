#include "ui/ui.h"
#include "app.h"
#include "io/decklink.h"
#include "io/ndi.h"
#include "media/probe.h"
#include "render/gl_api.h"
#include "ui/dialogs.h"
#include "ui/keys.h"
#include "ui/logo.h"
#include "ui/mapping_window.h"
#include "show/mapping.h"
#include "ui/theme.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

namespace fs = std::filesystem;
using show::Cue;
using show::CuePtr;
using show::CueType;

namespace ui {

namespace {

// ---------- små hjälpare ----------

std::string fmt_time(double s, bool tenths = true) {
    if (s < 0) return "∞";
    const int total = int(std::floor(s));
    char buf[32];
    if (total >= 3600) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", total / 3600, (total / 60) % 60, total % 60);
    else if (tenths) std::snprintf(buf, sizeof buf, "%d:%02d.%d", total / 60, total % 60, int((s - total) * 10) % 10);
    else std::snprintf(buf, sizeof buf, "%d:%02d", total / 60, total % 60);
    return buf;
}

const char* type_icon(CueType t) {
    switch (t) {
        case CueType::Group: return "▣";
        case CueType::Audio: return "♪";
        case CueType::Video: return "▶";
        case CueType::Image: return "◩";
        case CueType::Text: return "T";
        case CueType::Fade: return "◢";
        case CueType::Stop: return "■";
        case CueType::Wait: return "◔";
        case CueType::Memo: return "✎";
        case CueType::Ndi: return "◉";
    }
    return "?";
}

ImU32 u32(const ImVec4& c, float a = 1.0f) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * a)); }

// Mediainfo per fil, så att inspektören inte läser filen varje bildruta.
const media::MediaInfo& info_for(const std::string& file) {
    static std::map<std::string, media::MediaInfo> cache;
    auto it = cache.find(file);
    if (it != cache.end()) return it->second;
    return cache[file] = media::probe(file);
}

// Om filen finns, kontrollerat högst en gång i sekunden per fil. Listan ritas varje bildruta, och när disken
// läser för fullt (många lager) kan varje fråga till filsystemet ta millisekunder.
bool file_exists(const std::string& f) {
    if (f.empty()) return false;
    struct Entry { bool exists; Uint64 checked; };
    static std::map<std::string, Entry> cache;
    const Uint64 now = SDL_GetTicks64();
    auto it = cache.find(f);
    if (it != cache.end() && now - it->second.checked < 1000) return it->second.exists;
    std::error_code ec;
    const bool exists = fs::exists(fs::u8path(f), ec);
    cache[f] = {exists, now};
    return exists;
}

// Ändringar i inspektören: ett ångra-steg per redigering, inte per bildruta.
struct EditScope {
    App& app;
    bool changed = false;
    explicit EditScope(App& a) : app(a) {}
    void track(bool value_changed) {
        if (ImGui::IsItemActivated()) app.begin_edit();
        if (value_changed) { changed = true; if (app.undo_pending.empty()) app.checkpoint(); }
        if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) app.end_edit();
    }
};

bool input_text(const char* label, std::string& s, ImGuiInputTextFlags flags = 0, ImVec2 size = ImVec2(0, 0)) {
    char buf[4096];
    std::snprintf(buf, sizeof buf, "%s", s.c_str());
    bool changed;
    if (flags & ImGuiInputTextFlags_Multiline) changed = ImGui::InputTextMultiline(label, buf, sizeof buf, size, flags & ~ImGuiInputTextFlags_Multiline);
    else changed = ImGui::InputText(label, buf, sizeof buf, flags);
    if (changed) s = buf;
    return changed;
}

void label_column(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(130.0f * ImGui::GetIO().FontGlobalScale * (ImGui::GetFontSize() / 15.0f));
}

void tooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", text);
}

void meter(float level, ImVec2 size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), u32(ImVec4(0.05f, 0.05f, 0.06f, 1)), 2);
    const float db = level > 0 ? 20.0f * std::log10(level) : -60.0f;
    const float f = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
    const ImVec4 col = db > -3 ? color::danger : db > -12 ? color::standby : color::running;
    dl->AddRectFilled(p, ImVec2(p.x + size.x * f, p.y + size.y), u32(col), 2);
    ImGui::Dummy(size);
}

// ---------- flytta cuer med dra och släpp ----------

void move_cue(App& app, uint32_t id, uint32_t onto, bool into_group) {
    if (id == onto) return;
    CuePtr c = app.ws.find(id), target = app.ws.find(onto);
    if (!c || !target) return;
    // En grupp kan inte läggas i sig själv.
    for (CuePtr p = app.ws.parent_of(onto); p; p = app.ws.parent_of(p->id)) if (p->id == id) return;
    if (into_group && target->id == id) return;
    app.checkpoint();
    auto* from = app.ws.list_of(id);
    from->erase(std::remove_if(from->begin(), from->end(), [&](const CuePtr& x) { return x->id == id; }), from->end());
    if (into_group && target->type == CueType::Group) {
        target->children.push_back(c);
        target->expanded = true;
    } else {
        auto* to = app.ws.list_of(onto);
        const int at = app.ws.index_in_list(onto);
        to->insert(to->begin() + at, c);
    }
}

// ---------- övre delen: GO, standby, transport ----------

void draw_header(App& app) {
    show::Engine& eng = *app.engine;
    const float h = 96.0f * app.ui_scale;
    ImGui::BeginChild("header", ImVec2(0, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    // GO
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.11f, 0.45f, 0.42f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.14f, 0.56f, 0.52f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, color::accent);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);
    ImGui::PushFont(font_big);
    ImGui::SetCursorPos(ImVec2(8, 8));
    if (ImGui::Button("GO", ImVec2(150 * app.ui_scale, h - 16))) eng.go();
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    tooltip("Start the standby cue (Space)");

    // Standby
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::SetCursorPosY(10);
    CuePtr next = eng.playhead ? app.ws.find(eng.playhead) : nullptr;
    ImGui::TextColored(color::standby, "STANDBY");
    ImGui::PushFont(font_big);
    if (next) ImGui::TextUnformatted(((next->number.empty() ? "" : next->number + "   ") + next->name).c_str());
    else ImGui::TextDisabled(app.ws.cues.empty() ? "Drop media files here to make cues" : "End of cue list");
    ImGui::PopFont();
    if (next && !next->notes.empty()) {
        std::string first = next->notes.substr(0, next->notes.find('\n'));
        ImGui::TextDisabled("%s", first.c_str());
    }
    ImGui::EndGroup();

    // Transport till höger
    const float bw = 112 * app.ui_scale, bh = 34 * app.ui_scale;
    const float right = ImGui::GetWindowWidth() - (bw * 3 + 32 * app.ui_scale);
    // Loggan, om fönstret är brett nog för den
    const int logo = int(h - 12);
    if (const GLuint tex = right > 760 * app.ui_scale ? logo_texture(logo) : 0) {
        ImGui::SetCursorPos(ImVec2(std::floor(right - float(logo) - 20 * app.ui_scale), 6));
        ImGui::Image(ImTextureID(intptr_t(tex)), ImVec2(float(logo), float(logo)));
    }
    ImGui::SetCursorPos(ImVec2(right, 12));
    ImGui::BeginGroup();
    bool any_paused = false, any_running = false;
    for (const auto& i : eng.instances()) {
        any_paused = any_paused || i->state == show::RunState::Paused;
        any_running = any_running || i->state == show::RunState::Running;
    }
    if (ImGui::Button(any_paused && !any_running ? "Resume all" : "Pause all", ImVec2(bw, bh))) {
        if (any_paused && !any_running) eng.resume_all(); else eng.pause_all();
    }
    tooltip("Pause or resume every running cue (P)");
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.13f, 0.12f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.60f, 0.18f, 0.16f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, color::danger);
    if (ImGui::Button("Stop all", ImVec2(bw, bh))) app.panic();
    ImGui::PopStyleColor(3);
    tooltip("Fade out everything (Esc). Press again to stop at once.");
    ImGui::SameLine();
    ImGui::BeginGroup();
    float master = float(app.ws.settings.master_db);
    ImGui::SetNextItemWidth(bw);
    EditScope e(app);
    e.track(ImGui::SliderFloat("##master", &master, -60.0f, 12.0f, "Master %.1f dB"));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) { app.checkpoint(); master = 0; }
    app.ws.settings.master_db = master;
    meter(app.mixer.master_peak_l, ImVec2(bw, 4 * app.ui_scale));
    meter(app.mixer.master_peak_r, ImVec2(bw, 4 * app.ui_scale));
    ImGui::EndGroup();
    ImGui::PushFont(font_mono);
    ImGui::TextDisabled("%s", app.mixer.device_name().c_str());
    ImGui::SameLine();
    ImGui::TextColored(app.outputs.live() ? color::running : color::muted, app.outputs.live() ? "  OUTPUTS LIVE" : "  OUTPUTS PREVIEW ONLY");
    ImGui::PopFont();
    ImGui::EndGroup();
    ImGui::EndChild();
}

// ---------- snabbknappar för tomma cuer ----------

struct NewCue { const char* name; const char* key; CueType t; };
const NewCue NEW_CUES[] = {{"Video", "Ctrl+1", CueType::Video}, {"Audio", "Ctrl+2", CueType::Audio}, {"Image", "Ctrl+3", CueType::Image},
                           {"Text", "Ctrl+4", CueType::Text}, {"Fade", "Ctrl+5", CueType::Fade}, {"Stop", "Ctrl+6", CueType::Stop},
                           {"Group", "Ctrl+7", CueType::Group}, {"Wait", "Ctrl+8", CueType::Wait}, {"Memo", "Ctrl+9", CueType::Memo},
                           {"NDI input", "Ctrl+0", CueType::Ndi}};

void draw_quick_row(App& app) {
    // Kvadratiska knappar med tecknet stort och namnet under.
    const float side = 54 * app.ui_scale, gap = 6 * app.ui_scale, pad = 6 * app.ui_scale;
    ImGui::BeginChild("quick", ImVec2(0, side + 2 * pad), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(pad + 2 * app.ui_scale, pad));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    bool first = true;
    for (const auto& n : NEW_CUES) {
        if (!first) ImGui::SameLine(0, gap);
        first = false;
        if (ImGui::Button((std::string("##new") + n.name).c_str(), ImVec2(side, side))) app.add_cue(n.t);
        const ImVec2 at = ImGui::GetItemRectMin();
        auto centred = [&](ImFont* font, float size, const char* text, float middle) {
            const ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, text);
            dl->AddText(font, size, ImVec2(std::floor(at.x + (side - t.x) / 2), std::floor(at.y + middle * app.ui_scale - t.y / 2)), col, text);
        };
        centred(font_big, 24 * app.ui_scale, type_icon(n.t), 20);
        centred(ImGui::GetFont(), 12 * app.ui_scale, n.t == CueType::Ndi ? "NDI" : n.name, 42);
        tooltip((std::string("New empty cue: ") + n.name + " (" + keys(n.key) + ")").c_str());
    }
    ImGui::EndChild();
}

// ---------- cuelistan ----------

void draw_cue_row(App& app, const CuePtr& c, int depth, int& row) {
    show::Engine& eng = *app.engine;
    ImGui::TableNextRow(ImGuiTableRowFlags_None, 26.0f * app.ui_scale);
    ImGui::PushID(int(c->id));
    const bool is_playhead = eng.playhead == c->id;
    const bool is_selected = app.selected == c->id;
    const double prog = eng.progress(c->id);
    const bool running = prog != -1;
    if (c->color[0] + c->color[1] + c->color[2] > 0)
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, u32(ImVec4(c->color[0], c->color[1], c->color[2], 0.22f)));
    if (is_playhead) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, u32(color::standby, 0.16f));

    // Status
    ImGui::TableSetColumnIndex(0);
    if (is_playhead) ImGui::TextColored(color::standby, "▶");
    else if (running) ImGui::TextColored(color::running, "●");
    else if (!c->armed) ImGui::TextDisabled("○");
    else ImGui::TextUnformatted(" ");

    // Nummer (hela raden är valbar)
    ImGui::TableSetColumnIndex(1);
    if (ImGui::Selectable(c->number.empty() ? "##sel" : c->number.c_str(), is_selected,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick)) {
        app.selected = c->id;
        eng.set_playhead(c->id);
        if (ImGui::IsMouseDoubleClicked(0) && c->type == CueType::Group) c->expanded = !c->expanded;
    }
    if (ImGui::BeginPopupContextItem("row")) {
        app.selected = c->id;
        if (ImGui::MenuItem("Start this cue", "V")) eng.start(c);
        if (ImGui::MenuItem("Stop this cue", "S", false, running)) eng.stop_cue(c->id);
        if (ImGui::MenuItem("Set as standby")) eng.set_playhead(c->id);
        ImGui::Separator();
        if (ImGui::MenuItem("Duplicate", keys("Ctrl+D"))) app.duplicate_selected();
        if (ImGui::MenuItem("Put in a group", keys("Ctrl+G"))) app.group_selected();
        if (ImGui::MenuItem(c->armed ? "Disarm" : "Arm")) { app.checkpoint(); c->armed = !c->armed; }
        if (ImGui::MenuItem("Delete", "Del")) app.delete_selected();
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("WLCUE_CUE", &c->id, sizeof c->id);
        ImGui::Text("%s %s", c->number.c_str(), c->name.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("WLCUE_CUE")) {
            const uint32_t id = *static_cast<const uint32_t*>(p->Data);
            move_cue(app, id, c->id, c->type == CueType::Group && ImGui::GetIO().KeyShift);
        }
        ImGui::EndDragDropTarget();
    }

    // Namn med typ och indrag
    ImGui::TableSetColumnIndex(2);
    if (depth > 0) ImGui::Indent(float(depth) * 38.0f * app.ui_scale);   // Indent(0) är ImGuis eget steg, inte noll
    if (c->type == CueType::Group) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::SmallButton(c->expanded ? "▾" : "▸")) c->expanded = !c->expanded;
        ImGui::PopStyleColor();
        ImGui::SameLine();
    }
    ImGui::TextColored(running ? color::running : color::accent, "%s", type_icon(c->type));
    ImGui::SameLine();
    const bool no_source = c->type == CueType::Ndi && c->ndi_source.empty();
    const bool missing = (c->type == CueType::Audio || c->type == CueType::Video || c->type == CueType::Image) && !file_exists(c->file);
    const bool no_target = show::has_target(c->type) && !(c->type == CueType::Stop && c->stop_mode == show::StopMode::All) && !app.ws.find(c->target);
    if (!c->armed) ImGui::TextDisabled("%s", c->name.c_str());
    else if (missing || no_target || no_source) ImGui::TextColored(color::danger, "%s", c->name.c_str());
    else ImGui::TextUnformatted(c->name.c_str());
    if (missing && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c->file.empty() ? "No file chosen" : ("Missing file: " + c->file).c_str());
    if (no_source && ImGui::IsItemHovered()) ImGui::SetTooltip("No NDI source chosen");
    if (no_target && ImGui::IsItemHovered()) ImGui::SetTooltip("No target cue");
    if (show::has_triggers(*c)) {
        std::string t = key_label(c->hotkey);
        if (c->midi.on) t += (t.empty() ? "" : "  ") + show::midi_text(c->midi);
        if (c->clock_on) t += (t.empty() ? "" : "  ") + show::clock_text(c->clock_time);
        ImGui::SameLine(0, 12 * app.ui_scale);
        ImGui::TextColored(color::standby, "%s", t.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Also starts with this, see Triggers");
    }
    if (depth > 0) ImGui::Unindent(float(depth) * 38.0f * app.ui_scale);

    // Mål / fil
    ImGui::TableSetColumnIndex(3);
    if (show::has_target(c->type)) {
        if (c->type == CueType::Stop && c->stop_mode == show::StopMode::All) ImGui::TextDisabled("Everything");
        else ImGui::TextDisabled("%s", app.ws.label(c->target).c_str());
    } else if (!c->file.empty()) {
        ImGui::TextDisabled("%s", media::utf8_filename(c->file).c_str());
    } else if (c->type == CueType::Ndi) {
        ImGui::TextDisabled("%s", c->ndi_source.c_str());
    } else if (c->type == CueType::Text) {
        ImGui::TextDisabled("\"%s\"", c->text.substr(0, c->text.find('\n')).c_str());
    }

    ImGui::PushFont(font_mono);
    ImGui::TableSetColumnIndex(4);
    if (show::is_visual(c->type)) ImGui::TextDisabled("%d", c->layer);
    ImGui::TableSetColumnIndex(5);
    if (c->pre_wait > 0) ImGui::TextUnformatted(fmt_time(c->pre_wait).c_str());
    // Handlingens längd eller förlopp
    ImGui::TableSetColumnIndex(6);
    double len = -1;
    switch (c->type) {
        case CueType::Audio:
        case CueType::Video: {
            if (file_exists(c->file)) {
                const auto& mi = info_for(c->file);
                const double end = c->out > c->in ? std::min(c->out, mi.duration > 0 ? mi.duration : c->out) : mi.duration;
                len = c->loops == 0 ? -1 : std::max(0.0, end - c->in) * c->loops;
            }
            break;
        }
        case CueType::Image:
        case CueType::Ndi:
        case CueType::Text: len = c->duration > 0 ? c->duration : -1; break;
        case CueType::Fade:
        case CueType::Stop: len = c->fade_time; break;
        case CueType::Wait: len = c->wait_time; break;
        default: break;
    }
    if (running && prog >= 0) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, hh = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w * float(prog), p.y + hh), u32(color::running, 0.35f), 3);
        ImGui::TextUnformatted((len > 0 ? fmt_time(len * (1.0 - prog)) : std::string("…")).c_str());
    } else if (running) {
        ImGui::TextColored(color::running, "playing");
    } else if (c->type != CueType::Group && c->type != CueType::Memo) {
        ImGui::TextUnformatted(fmt_time(len).c_str());
    }
    ImGui::TableSetColumnIndex(7);
    if (c->post_wait > 0) ImGui::TextUnformatted(fmt_time(c->post_wait).c_str());
    ImGui::PopFont();
    ImGui::TableSetColumnIndex(8);
    if (c->cont == show::Continue::AutoContinue) ImGui::TextColored(color::accent, "↓");
    else if (c->cont == show::Continue::AutoFollow) ImGui::TextColored(color::accent, "↧");
    if (c->cont != show::Continue::None && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", show::continue_name(c->cont));
    ImGui::PopID();
    ++row;
    if (c->type == CueType::Group && c->expanded)
        for (const auto& ch : c->children) draw_cue_row(app, ch, depth + 1, row);
}

void draw_cue_list(App& app, ImVec2 size) {
    ImGui::BeginChild("cuelist", size, ImGuiChildFlags_None);
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH |
                                  ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("cues", 9, flags)) {
        const float s = app.ui_scale;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 18 * s);
        ImGui::TableSetupColumn("Cue", ImGuiTableColumnFlags_WidthFixed, 50 * s);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("Target / file", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_WidthFixed, 44 * s);
        ImGui::TableSetupColumn("Pre", ImGuiTableColumnFlags_WidthFixed, 56 * s);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 80 * s);
        ImGui::TableSetupColumn("Post", ImGuiTableColumnFlags_WidthFixed, 56 * s);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 20 * s);
        ImGui::TableHeadersRow();
        int row = 0;
        for (const auto& c : app.ws.cues) draw_cue_row(app, c, 0, row);
        ImGui::EndTable();
    }
    if (app.ws.cues.empty()) {
        const ImVec2 avail = ImGui::GetWindowSize();
        const char* hint = "Drag video, audio or image files here, or use the Cue menu.";
        ImGui::SetCursorPos(ImVec2((avail.x - ImGui::CalcTextSize(hint).x) * 0.5f, avail.y * 0.45f));
        ImGui::TextDisabled("%s", hint);
    }
    ImGui::EndChild();
}

// ---------- spelande cuer och förhandsvisning ----------

void draw_active(App& app, ImVec2 size) {
    show::Engine& eng = *app.engine;
    ImGui::BeginChild("active", size, ImGuiChildFlags_None);
    ImGui::TextColored(color::running, "ACTIVE CUES");
    ImGui::Separator();
    const double t = eng.now();
    int shown = 0;
    for (const auto& i : eng.instances()) {
        if (i->state == show::RunState::Done) continue;
        ++shown;
        ImGui::PushID(int(i->serial));
        const Cue& c = *i->cue;
        ImGui::TextColored(i->state == show::RunState::Paused ? color::paused : i->state == show::RunState::PreWait ? color::standby : color::running,
                           "%s", type_icon(c.type));
        ImGui::SameLine();
        ImGui::Text("%s  %s", c.number.c_str(), c.name.c_str());
        const double len = i->action_length();
        const double e = i->state == show::RunState::PreWait ? t - i->triggered : i->elapsed(t);
        float frac = 0;
        std::string label;
        if (i->state == show::RunState::PreWait) {
            frac = c.pre_wait > 0 ? float(e / c.pre_wait) : 0;
            label = "pre-wait " + fmt_time(std::max(0.0, c.pre_wait - e));
        } else if (len > 0) {
            frac = float(std::fmod(e, len) / len);
            if (c.loops > 1 && i->video && i->video->lap_length() > 0) frac = float(std::min(1.0, e / len));
            label = fmt_time(e) + " / " + fmt_time(len);
        } else {
            frac = 1;
            label = fmt_time(e);
        }
        if (i->state == show::RunState::Paused) label += "  paused";
        if (i->ndi && !i->ndi->connected()) label += "  no signal";
        if (i->stop_fade > 0) label += "  fading out";
        else if (i->leaving_to) label += "  crossfading out";
        else if (i->crossfade > 0 && i->mix < 1) label += "  crossfading in";
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, i->state == show::RunState::Paused ? color::paused : color::running);
        ImGui::ProgressBar(std::clamp(frac, 0.0f, 1.0f), ImVec2(-80 * app.ui_scale, 0), label.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton(i->state == show::RunState::Paused ? "▶" : "❚❚")) eng.toggle_pause(i);
        tooltip("Pause / resume");
        ImGui::SameLine();
        if (ImGui::SmallButton("■")) eng.stop_instance(i, 0);
        tooltip("Stop now");
        if (i->voice) {
            meter(std::max(i->voice->peak_l.load(), i->voice->peak_r.load()), ImVec2(ImGui::GetContentRegionAvail().x - 80 * app.ui_scale, 3 * app.ui_scale));
        }
        ImGui::PopID();
        ImGui::Spacing();
    }
    if (!shown) ImGui::TextDisabled("Nothing is playing");
    ImGui::EndChild();
}

void draw_previews(App& app, ImVec2 size) {
    ImGui::BeginChild("previews", size, ImGuiChildFlags_None);
    ImGui::TextColored(color::accent, "OUTPUTS");
    ImGui::SameLine();
    bool live = app.outputs.live();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 140 * app.ui_scale);
    if (ImGui::Checkbox("Live on screens", &live)) app.outputs.set_live(live);
    tooltip(keys("Open the output windows on their screens (Ctrl+L). Off = preview only."));
    ImGui::Separator();
    const float w = ImGui::GetContentRegionAvail().x;
    for (size_t o = 0; o < app.ws.outputs.size(); ++o) {
        const auto& out = app.ws.outputs[o];
        const GLuint tex = app.outputs.preview(o);
        const int pw = app.outputs.preview_w(o), ph = app.outputs.preview_h(o);
        if (!tex || pw <= 0) continue;
        const float h = w * float(ph) / float(pw);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (out.stage) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(0, 0, 0, 255));
        else if (out.has_alpha()) {
            // Rutmönster där utgången är genomskinlig.
            const float c = 10 * app.ui_scale;
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(44, 47, 52, 255));
            for (int y = 0; float(y) * c < h; ++y)
                for (int x = y & 1; float(x) * c < w; x += 2)
                    dl->AddRectFilled(ImVec2(p.x + float(x) * c, p.y + float(y) * c), ImVec2(std::min(p.x + float(x + 1) * c, p.x + w), std::min(p.y + float(y + 1) * c, p.y + h)), IM_COL32(66, 70, 77, 255));
        }
        // Utgången är förmultiplicerad med alfa, till skillnad från det ImGui brukar rita.
        dl->AddCallback([](const ImDrawList*, const ImDrawCmd*) { glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }, nullptr);
        ImGui::Image(ImTextureID(intptr_t(tex)), ImVec2(w, h), ImVec2(0, 1), ImVec2(1, 0));
        dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
        ImGui::GetWindowDrawList()->AddRect(p, ImVec2(p.x + w, p.y + h), u32(out.enabled ? color::accent : color::muted, 0.6f));
        const double fps = app.outputs.output_fps(o);
        ImGui::TextDisabled("%s  %dx%d  %s%s", out.name.c_str(), out.width, out.height, out.stage ? ("virtual, " + std::to_string(out.regions.size()) + (out.regions.size() == 1 ? " area" : " areas")).c_str() : out.display < 0 ? "no screen" : ("display " + std::to_string(out.display + 1)).c_str(),
                            app.outputs.live() && fps > 0 ? ("  " + std::to_string(int(std::lround(fps))) + " fps").c_str() : "");
        for (auto k : {render::Outputs::NDI, render::Outputs::DECKLINK})
            if (const auto* s = app.outputs.sink(o, k)) ImGui::TextColored(s->running() ? color::running : color::danger, "%s", s->status().c_str());
        ImGui::Spacing();
    }
    ImGui::EndChild();
}

// ---------- inspektören ----------

// Ett kortkommando kan ställa markören i ett fält (som i QLab: Q för namnet, E för pre-wait ...).
void focus_if(App& app, const char* field) {
    if (app.focus_field && !std::strcmp(app.focus_field, field)) { ImGui::SetKeyboardFocusHere(); app.focus_field = nullptr; }
}

void field_seconds(EditScope& e, const char* label, double& v, double max = 36000) {
    float f = float(v);
    label_column(label);
    ImGui::SetNextItemWidth(120);
    ImGui::PushID(label);
    focus_if(e.app, label);
    if (!std::strcmp(label, "Duration") || !std::strcmp(label, "Fade out") || !std::strcmp(label, "Wait for")) focus_if(e.app, "length");
    e.track(ImGui::DragFloat("##v", &f, 0.05f, 0.0f, float(max), "%.2f s"));
    ImGui::PopID();
    v = std::max(0.0, double(f));
}

void target_combo(App& app, EditScope& e, Cue& c) {
    label_column("Target");
    ImGui::SetNextItemWidth(280);
    if (ImGui::BeginCombo("##target", app.ws.label(c.target).c_str())) {
        app.ws.for_each([&](const CuePtr& t, int depth) {
            if (t->id == c.id || t->type == CueType::Memo || t->type == CueType::Wait || show::has_target(t->type)) return;
            const std::string name = std::string(size_t(depth) * 2, ' ') + type_icon(t->type) + " " + app.ws.label(t->id);
            if (ImGui::Selectable(name.c_str(), c.target == t->id)) { app.checkpoint(); c.target = t->id; e.changed = true; }
        });
        ImGui::EndCombo();
    }
}

// Vad som händer med det som redan spelar när cuen startar.
void draw_join(App& app, EditScope& e, Cue& c) {
    const float s = app.ui_scale;
    const bool sound = c.type == CueType::Audio, show_on = app.ws.settings.crossfade;
    label_column("When it starts");
    ImGui::SetNextItemWidth(290 * s);
    const std::string same = std::string("Same as the show: ") + (show_on ? "crossfade" : sound ? "play together" : "play on top");
    const char* names[] = {same.c_str(), sound ? "Crossfade from other audio cues" : "Crossfade from the same layer", sound ? "Play together" : "Play on top of the same layer", "Play under the same layer"};
    int join = int(c.join);
    if (sound && c.join == show::Join::Below) join = int(show::Join::Above);
    e.track(ImGui::Combo("##join", &join, names, sound ? 3 : 4));
    c.join = show::Join(join);
    tooltip(sound ? "Crossfade: other audio cues fade out while this one fades in. The sound of videos is not changed."
                  : "Crossfade replaces what is playing on the same output and layer. Other layers are not changed.");
    if (c.join == show::Join::Crossfade || (c.join == show::Join::Default && show_on)) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110 * s);
        float t = float(c.crossfade_time);
        char text[32];
        std::snprintf(text, sizeof text, t > 0 ? "%%.2f s" : "%.2f s (show)", app.ws.settings.crossfade_time);
        e.track(ImGui::DragFloat("##jt", &t, 0.05f, 0.0f, 60.0f, text));
        c.crossfade_time = std::max(0.0f, t);
        tooltip("Length of the crossfade. 0 = the same as the show.");
    }
}

void draw_triggers(App& app, EditScope& e, const CuePtr& cp) {
    Cue& c = *cp;
    const float s = app.ui_scale;
    const bool mine = app.learn_cue == c.id;
    ImGui::TextColored(color::accent, "Start this cue with");
    label_column("Key");
    const bool key = mine && app.learn == App::Learn::Key;
    if (ImGui::Button(key ? "Press a key…###key" : ((c.hotkey.empty() ? "Set key…" : key_label(c.hotkey)) + "###key").c_str(), ImVec2(150 * s, 0))) {
        app.learn = key ? App::Learn::None : App::Learn::Key;
        app.learn_cue = c.id;
    }
    tooltip(keys("Click and press the key, alone or with Ctrl, Alt or Shift. Esc cancels.\nIt works while WL Cue is the active program."));
    if (!c.hotkey.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) { app.checkpoint(); c.hotkey.clear(); }
    }
    label_column("MIDI");
    e.track(ImGui::Checkbox("##midi", &c.midi.on));
    ImGui::SameLine();
    const bool note = mine && app.learn == App::Learn::Midi;
    if (ImGui::Button(note ? "Press a note…###learn" : "Learn###learn", ImVec2(120 * s, 0))) {
        app.learn = note ? App::Learn::None : App::Learn::Midi;
        app.learn_cue = c.id;
    }
    tooltip("Click and press the note, button or pad on the MIDI device.");
    if (c.midi.on) {
        int type = int(c.midi.type), channel = c.midi.channel;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100 * s);
        e.track(ImGui::Combo("##mtype", &type, "Note\0Control\0Program\0"));
        c.midi.type = show::MidiType(type);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90 * s);
        e.track(ImGui::InputInt("##mnum", &c.midi.number));
        c.midi.number = std::clamp(c.midi.number, 0, 127);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(130 * s);
        e.track(ImGui::SliderInt("##mch", &channel, 0, 16, channel ? "channel %d" : "any channel"));
        c.midi.channel = std::clamp(channel, 0, 16);
        if (c.midi.type != show::MidiType::Program) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(130 * s);
            e.track(ImGui::SliderInt("##mval", &c.midi.value, -1, 127, c.midi.value < 0 ? "any value" : "value %d"));
            c.midi.value = std::clamp(c.midi.value, -1, 127);
            if (c.midi.type == show::MidiType::Control) tooltip("Any value: starts when the control goes from below 64 to 64 or more.");
        }
    }
    if (c.midi.on || note) { label_column(""); ImGui::TextDisabled("%s", app.midi.status().c_str()); }
    label_column("Time of day");
    e.track(ImGui::Checkbox("##clock", &c.clock_on));
    if (c.clock_on) {
        static std::string typed;        // det som skrivs, tills det är en riktig tid
        static uint32_t typing = 0;
        std::string shown = typing == c.id ? typed : show::clock_text(c.clock_time);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90 * s);
        int time = c.clock_time;
        input_text("##time", shown);
        const bool active = ImGui::IsItemActive(), ended = ImGui::IsItemDeactivatedAfterEdit();
        tooltip("24-hour clock, for example 19:30 or 19:30:00. WL Cue must be running with this show open.");
        if (active) { typed = shown; typing = c.id; }
        else if (typing == c.id) typing = 0;
        if (ended) {
            if (!show::clock_from_text(shown, time)) app.set_status(shown + " is not a time. Write it as 19:30 or 19:30:00");
            else if (time != c.clock_time) { app.checkpoint(); c.clock_time = time; }
        }
        const char* days[] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
        for (int d = 0; d < 7; ++d) {
            const bool on = c.clock_days >> d & 1;
            ImGui::SameLine(0, d ? 3 * s : -1);
            ImGui::PushStyleColor(ImGuiCol_Text, on ? color::accent : color::muted);
            if (ImGui::SmallButton(days[d])) { app.checkpoint(); c.clock_days ^= 1 << d; }
            ImGui::PopStyleColor();
        }
    }
    ImGui::Spacing();
    ImGui::TextColored(color::accent, "If it is already playing");
    label_column("Start again");
    int second = int(c.second);
    ImGui::SetNextItemWidth(290 * s);
    e.track(ImGui::Combo("##second", &second, "Play it once more\0Do nothing\0Fade out and stop\0Stop at once\0Restart from the beginning\0"));
    c.second = show::SecondTrigger(second);
    if (c.second == show::SecondTrigger::Stop || c.second == show::SecondTrigger::StopNow) {
        ImGui::SameLine();
        e.track(ImGui::Checkbox("Also when the key is released", &c.second_on_release));
        tooltip("The cue plays only while the key or the MIDI note is held down.");
    }
    ImGui::Spacing();
    ImGui::TextColored(color::accent, "When this cue starts");
    label_column("Stop others");
    int others = int(c.stop_others);
    ImGui::SetNextItemWidth(200 * s);
    e.track(ImGui::Combo("##others", &others, "No\0Others in the same list\0All other cues\0"));
    c.stop_others = show::Others(others);
    if (c.stop_others != show::Others::None) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110 * s);
        float t = float(c.stop_others_time);
        e.track(ImGui::DragFloat("##ot", &t, 0.05f, 0.0f, 600.0f, "over %.2f s"));
        c.stop_others_time = std::max(0.0f, t);
    }
    label_column("Lower others");
    e.track(ImGui::Checkbox("##duck", &c.duck));
    tooltip("Changes the sound of the other cues while this one plays, for example music under a voice.");
    if (c.duck) {
        float db = float(c.duck_db), t = float(c.duck_time);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150 * s);
        e.track(ImGui::SliderFloat("##ddb", &db, -60.0f, 12.0f, "%.1f dB"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110 * s);
        e.track(ImGui::DragFloat("##dt", &t, 0.05f, 0.0f, 60.0f, "over %.2f s"));
        c.duck_db = db;
        c.duck_time = std::max(0.0f, t);
    }
}

void draw_inspector(App& app, ImVec2 size) {
    ImGui::BeginChild("inspector", size, ImGuiChildFlags_None);
    CuePtr cp = app.ws.find(app.selected);
    if (!cp) {
        ImGui::TextDisabled("Select a cue to edit it.");
        ImGui::EndChild();
        return;
    }
    Cue& c = *cp;
    EditScope e(app);
    const float s = app.ui_scale;
    ImGui::TextColored(color::accent, "%s %s", type_icon(c.type), show::type_name(c.type));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60 * s);
    focus_if(app, "number");
    e.track(input_text("##number", c.number));
    tooltip("Cue number");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x - 260 * s));
    focus_if(app, "name");
    e.track(input_text("##name", c.name));
    tooltip("Cue name");
    ImGui::SameLine();
    e.track(ImGui::Checkbox("Armed", &c.armed));
    tooltip("A disarmed cue is skipped, but its auto-continue still runs");
    ImGui::SameLine();
    e.track(ImGui::ColorEdit3("##color", c.color, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel));
    tooltip("Row colour (black = none)");

    if (ImGui::BeginTabBar("tabs")) {
        // Fliken där fältet finns måste vara öppen först.
        const char* want = app.focus_field;
        const bool to_length = want && !std::strcmp(want, "length");
        const ImGuiTabItemFlags length_tab = to_length ? ImGuiTabItemFlags_SetSelected : 0;
        if (ImGui::BeginTabItem("Basics", nullptr, want && !to_length ? ImGuiTabItemFlags_SetSelected : 0)) {
            field_seconds(e, "Pre-wait", c.pre_wait);
            tooltip("Delay between GO and the action");
            field_seconds(e, "Post-wait", c.post_wait);
            tooltip("Auto-continue: delay after this cue starts. Auto-follow: delay after it ends.");
            label_column("Continue");
            ImGui::SetNextItemWidth(200 * s);
            int cont = int(c.cont);
            e.track(ImGui::Combo("##cont", &cont, "Do not continue\0Auto-continue (start next)\0Auto-follow (when done)\0"));
            c.cont = show::Continue(cont);
            if (show::is_visual(c.type)) {
                label_column("Layer");
                ImGui::SetNextItemWidth(120 * s);
                e.track(ImGui::InputInt("##layer", &c.layer));
                ImGui::SameLine();
                ImGui::TextDisabled("higher is on top");
            }
            if (show::is_visual(c.type) || c.type == CueType::Audio) draw_join(app, e, c);
            label_column("Notes");
            focus_if(app, "notes");
            e.track(input_text("##notes", c.notes, ImGuiInputTextFlags_Multiline, ImVec2(-1, 70 * s)));
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Triggers")) {
            draw_triggers(app, e, cp);
            ImGui::EndTabItem();
        }
        const bool media = c.type == CueType::Audio || c.type == CueType::Video || c.type == CueType::Image;
        if (media && ImGui::BeginTabItem("Media")) {
            label_column("File");
            const bool ok = file_exists(c.file);
            ImGui::TextColored(ok ? ImVec4(1, 1, 1, 1) : color::danger, "%s", c.file.empty() ? "(no file)" : c.file.c_str());
            ImGui::SameLine();
            if (ImGui::Button(c.file.empty() ? "Choose…" : "Replace…")) {
                const auto files = open_files("Choose media", c.type == CueType::Audio ? FileFilter::Audio : c.type == CueType::Image ? FileFilter::Image : FileFilter::Video, false);
                if (!files.empty()) { app.checkpoint(); c.file = files[0]; e.changed = true; }
            }
            if (ok) {
                const auto& mi = info_for(c.file);
                label_column("Format");
                if (mi.kind == media::FileKind::Audio)
                    ImGui::Text("%s, %d Hz, %d ch, %s", mi.codec.c_str(), mi.audio_rate, mi.audio_channels, fmt_time(mi.duration).c_str());
                else
                    ImGui::Text("%s  %dx%d  %s%s%s  %s  %d audio track%s", mi.codec.c_str(), mi.width, mi.height,
                                mi.fps > 0 ? (std::to_string(int(std::lround(mi.fps * 100)) / 100.0).substr(0, 5) + " fps  ").c_str() : "",
                                mi.bit_depth > 0 ? (std::to_string(mi.bit_depth) + "-bit  ").c_str() : "", mi.has_alpha ? "alpha" : "",
                                mi.duration > 0 ? fmt_time(mi.duration).c_str() : "still", mi.audio_tracks, mi.audio_tracks == 1 ? "" : "s");
            }
            if (c.type != CueType::Image) {
                field_seconds(e, "Start at", c.in);
                field_seconds(e, "End at", c.out);
                ImGui::SameLine();
                ImGui::TextDisabled("0 = end of file");
                label_column("Play");
                bool infinite = c.loops == 0;
                if (ImGui::Checkbox("Loop forever", &infinite)) { app.checkpoint(); c.loops = infinite ? 0 : 1; e.changed = true; }
                if (!infinite) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(90 * s);
                    e.track(ImGui::InputInt("times", &c.loops));
                    c.loops = std::clamp(c.loops, 1, 100000);
                }
                label_column("Audio track");
                ImGui::SetNextItemWidth(120 * s);
                e.track(ImGui::InputInt("##track", &c.audio_track));
                c.audio_track = std::max(0, c.audio_track);
                ImGui::SameLine();
                ImGui::TextDisabled("0 = all tracks mixed");
            }
            if (c.type == CueType::Video) {
                label_column("At the end");
                e.track(ImGui::Checkbox("Hold the last frame until stopped", &c.hold_last_frame));
            }
            if (e.changed) app.engine->prepare_around_playhead();
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Ndi && ImGui::BeginTabItem("NDI")) {
            std::string why;
            if (!io::ndi_available(why)) ImGui::TextColored(color::danger, "%s", why.c_str());
            const auto found = io::ndi_sources();
            label_column("Source");
            ImGui::SetNextItemWidth(360 * s);
            if (ImGui::BeginCombo("##ndisrc", c.ndi_source.empty() ? "(choose a source)" : c.ndi_source.c_str())) {
                for (const auto& n : found) if (ImGui::Selectable(n.c_str(), n == c.ndi_source)) { app.checkpoint(); c.ndi_source = n; e.changed = true; }
                if (found.empty()) ImGui::TextDisabled("Looking for sources on the network…");
                ImGui::EndCombo();
            }
            label_column("Name");
            ImGui::SetNextItemWidth(360 * s);
            e.track(input_text("##ndiname", c.ndi_source));
            // Koppla upp först när man har skrivit klart.
            const bool typed = ImGui::IsItemDeactivatedAfterEdit(), typing = ImGui::IsItemActive();
            tooltip("COMPUTER (Source name). You can type a source that is not online yet.");
            if (!c.ndi_source.empty() && !typing && std::find(found.begin(), found.end(), c.ndi_source) == found.end()) {
                ImGui::SameLine();
                ImGui::TextColored(color::standby, "not found now");
            }
            label_column("Alpha");
            e.track(ImGui::Checkbox("Colour is premultiplied", &c.ndi_premultiplied));
            tooltip("Turn on if soft edges get a dark outline. Only matters for sources with alpha.");
            if (typed || (e.changed && !typing)) app.engine->prepare_around_playhead();
            ImGui::EndTabItem();
        }
        if (show::has_audio(c.type) && ImGui::BeginTabItem("Level")) {
            label_column("Level");
            float db = float(c.level_db);
            ImGui::SetNextItemWidth(260 * s);
            e.track(ImGui::SliderFloat("##level", &db, -60.0f, 12.0f, "%.1f dB"));
            c.level_db = db;
            label_column("Pan");
            float pan = float(c.pan);
            ImGui::SetNextItemWidth(260 * s);
            e.track(ImGui::SliderFloat("##pan", &pan, -1.0f, 1.0f, pan == 0 ? "Centre" : "%.2f"));
            c.pan = pan;
            field_seconds(e, "Fade in", c.fade_in, 600);
            ImGui::EndTabItem();
        }
        if (show::is_visual(c.type) && ImGui::BeginTabItem("Picture", nullptr, length_tab)) {
            label_column("Output");
            ImGui::SetNextItemWidth(200 * s);
            const char* outname = c.output >= 0 && c.output < int(app.ws.outputs.size()) ? app.ws.outputs[size_t(c.output)].name.c_str() : "(missing)";
            if (ImGui::BeginCombo("##out", outname)) {
                for (size_t o = 0; o < app.ws.outputs.size(); ++o)
                    if (ImGui::Selectable((app.ws.outputs[o].name + (app.ws.outputs[o].stage ? "  (virtual)" : "") + "##" + std::to_string(o)).c_str(), c.output == int(o))) { app.checkpoint(); c.output = int(o); }
                ImGui::Separator();
                if (ImGui::Selectable("New virtual output…")) { const int o = new_virtual_output(app); c.output = o; }
                ImGui::EndCombo();
            }
            if (c.output >= 0 && c.output < int(app.ws.outputs.size()) && app.ws.outputs[size_t(c.output)].stage) {
                ImGui::SameLine();
                if (ImGui::Button("Map to screens…")) { app.mapping_output = c.output; app.mapping_window = true; }
            }
            label_column("Opacity");
            float op = float(c.opacity);
            ImGui::SetNextItemWidth(260 * s);
            e.track(ImGui::SliderFloat("##op", &op, 0.0f, 1.0f, "%.2f"));
            c.opacity = op;
            label_column("Fit");
            int fit = int(c.fit);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::Combo("##fit", &fit, "Fit inside\0Fill (crop)\0Stretch\0Native pixels\0"));
            c.fit = show::Fit(fit);
            label_column("Scale");
            float sc = float(c.scale * 100);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::DragFloat("##scale", &sc, 0.5f, 1.0f, 1000.0f, "%.1f %%"));
            c.scale = sc / 100.0;
            label_column("Position");
            float pos[2] = {float(c.pos_x), float(c.pos_y)};
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::DragFloat2("##pos", pos, 1.0f, -20000, 20000, "%.0f px"));
            c.pos_x = pos[0];
            c.pos_y = pos[1];
            label_column("Rotation");
            float rot = float(c.rotation);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::DragFloat("##rot", &rot, 0.5f, -360, 360, "%.1f°"));
            c.rotation = rot;
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset")) { app.checkpoint(); c.scale = 1; c.pos_x = c.pos_y = c.rotation = 0; }
            if (c.type != CueType::Video) {
                field_seconds(e, "Duration", c.duration);
                ImGui::SameLine();
                ImGui::TextDisabled("0 = until stopped");
            }
            if (c.type != CueType::Video || !show::has_audio(c.type)) field_seconds(e, "Fade in", c.fade_in, 600);
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Text && ImGui::BeginTabItem("Text")) {
            e.track(input_text("##text", c.text, ImGuiInputTextFlags_Multiline, ImVec2(-1, 80 * s)));
            label_column("Font");
            ImGui::TextUnformatted(c.font.empty() ? "System font" : media::utf8_filename(c.font).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Choose…")) {
                const auto f = open_files("Choose a font", FileFilter::Font, false);
                if (!f.empty()) { app.checkpoint(); c.font = f[0]; }
            }
            ImGui::SameLine();
            if (!c.font.empty() && ImGui::SmallButton("System")) { app.checkpoint(); c.font.clear(); }
            label_column("Size");
            float fs = float(c.font_size);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::DragFloat("##fs", &fs, 1.0f, 6, 1000, "%.0f px"));
            c.font_size = fs;
            label_column("Colour");
            e.track(ImGui::ColorEdit4("##tc", c.text_color, ImGuiColorEditFlags_AlphaBar));
            label_column("Background");
            e.track(ImGui::ColorEdit4("##bg", c.text_background, ImGuiColorEditFlags_AlphaBar));
            label_column("Align");
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::Combo("##align", &c.text_align, "Left\0Centre\0Right\0"));
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Fade && ImGui::BeginTabItem("Fade", nullptr, length_tab)) {
            target_combo(app, e, c);
            field_seconds(e, "Duration", c.fade_time, 3600);
            label_column("Curve");
            int curve = int(c.curve);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::Combo("##curve", &curve, "Linear\0S-curve\0Exponential\0"));
            c.curve = show::Curve(curve);
            label_column("Level");
            e.track(ImGui::Checkbox("##fl", &c.fade_level));
            ImGui::SameLine();
            float db = float(c.target_level_db);
            ImGui::SetNextItemWidth(220 * s);
            ImGui::BeginDisabled(!c.fade_level);
            e.track(ImGui::SliderFloat("##tdb", &db, -60.0f, 12.0f, db <= -60 ? "Silent" : "%.1f dB"));
            ImGui::EndDisabled();
            c.target_level_db = db;
            label_column("Opacity");
            e.track(ImGui::Checkbox("##fo", &c.fade_opacity));
            ImGui::SameLine();
            float op = float(c.target_opacity);
            ImGui::SetNextItemWidth(220 * s);
            ImGui::BeginDisabled(!c.fade_opacity);
            e.track(ImGui::SliderFloat("##top", &op, 0.0f, 1.0f, "%.2f"));
            ImGui::EndDisabled();
            c.target_opacity = op;
            label_column("When done");
            e.track(ImGui::Checkbox("Stop the target", &c.stop_when_done));
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Stop && ImGui::BeginTabItem("Stop", nullptr, length_tab)) {
            label_column("Stop");
            int mode = int(c.stop_mode);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::Combo("##mode", &mode, "The target cue\0Everything\0"));
            c.stop_mode = show::StopMode(mode);
            if (c.stop_mode == show::StopMode::Target) target_combo(app, e, c);
            field_seconds(e, "Fade out", c.fade_time, 600);
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Wait && ImGui::BeginTabItem("Wait", nullptr, length_tab)) {
            field_seconds(e, "Wait for", c.wait_time);
            ImGui::TextDisabled("Use with auto-follow to time the next cue.");
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Group && ImGui::BeginTabItem("Group")) {
            ImGui::TextWrapped("GO on a group starts every cue inside it at the same time (each with its own pre-wait). "
                               "The group ends when the last of them ends. Drag a cue onto the group with Shift held to put it inside.");
            ImGui::Text("%d cue(s) inside", int(c.children.size()));
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    // Fliken öppnas först i nästa bildruta. Finns fältet inte alls ska kommandot inte ligga kvar.
    static int waited = 0;
    waited = app.focus_field ? waited + 1 : 0;
    if (waited > 3) app.focus_field = nullptr;
    if (e.changed) app.update_title();
    ImGui::EndChild();
}

// ---------- fönster: utgångar, inställningar, om ----------

void sink_status(App& app, size_t o, render::Outputs::Kind k) {
    if (const auto* s = app.outputs.sink(o, k)) ImGui::TextColored(s->running() ? color::running : color::danger, "%s", s->status().c_str());
    else ImGui::TextDisabled("%s", keys("Starts when the outputs are live (Ctrl+L)"));
}

void alpha_combo(EditScope& e, const char* id, bool& straight) {
    int v = straight ? 1 : 0;
    ImGui::SetNextItemWidth(170);
    e.track(ImGui::Combo(id, &v, "Premultiplied fill\0Straight fill\0"));
    straight = v == 1;
    tooltip("Must match the receiver. Dark outline around soft edges: use straight here or premultiplied there. Bright outline: the opposite.");
}

void draw_ndi_output(App& app, EditScope& e, size_t o) {
    auto& out = app.ws.outputs[o];
    label_column("NDI");
    e.track(ImGui::Checkbox("Send", &out.ndi));
    if (!out.ndi) return;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(190);
    e.track(input_text("##ndiname", out.ndi_name));
    tooltip("The name other computers see");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    if (ImGui::BeginCombo("fps", show::frame_rate(out.ndi_rate).name)) {
        for (const auto& r : show::frame_rates()) if (ImGui::Selectable(r.name, out.ndi_rate == r.name)) { app.checkpoint(); out.ndi_rate = r.name; }
        ImGui::EndCombo();
    }
    if (out.has_alpha()) { label_column(""); alpha_combo(e, "##ndialpha", out.ndi_straight); }
    label_column("");
    std::string why;
    if (!io::ndi_available(why)) ImGui::TextColored(color::danger, "%s", why.c_str());
    else sink_status(app, o, render::Outputs::NDI);
}

void draw_decklink_output(App& app, EditScope& e, size_t o) {
    auto& out = app.ws.outputs[o];
    const auto* cards = &io::decklink_devices();
    label_column("DeckLink");
    ImGui::SetNextItemWidth(300);
    if (ImGui::BeginCombo("##card", out.decklink.empty() ? "Off" : out.decklink.c_str())) {
        if (ImGui::Selectable("Off", out.decklink.empty())) { app.checkpoint(); out.decklink.clear(); }
        for (const auto& d : *cards) if (ImGui::Selectable(d.name.c_str(), d.name == out.decklink)) { app.checkpoint(); out.decklink = d.name; }
        if (cards->empty()) ImGui::TextDisabled("No card found. Is Desktop Video installed?");
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Rescan")) cards = &io::decklink_devices(true);
    if (out.decklink.empty()) return;
    const io::DeckLinkDevice* card = nullptr;
    for (const auto& d : *cards) if (d.name == out.decklink) card = &d;
    const io::DeckLinkMode* mode = nullptr;
    if (card) for (const auto& m : card->modes) if (m.id == out.decklink_mode) mode = &m;
    label_column("Format");
    ImGui::SetNextItemWidth(170);
    if (ImGui::BeginCombo("##mode", mode ? mode->name.c_str() : out.decklink_mode.c_str())) {
        if (card) for (const auto& m : card->modes)
            if (ImGui::Selectable((m.name + (m.keying || out.key == show::KeyOut::Off ? "" : "  (no key)")).c_str(), m.id == out.decklink_mode)) {
                app.checkpoint();
                out.decklink_mode = m.id;
                out.width = m.width;
                out.height = m.height;
            }
        ImGui::EndCombo();
    }
    if (mode && (mode->width != out.width || mode->height != out.height)) {
        ImGui::SameLine();
        ImGui::TextColored(color::standby, "scaled from %dx%d", out.width, out.height);
    } else if (mode && mode->interlaced) {
        ImGui::SameLine();
        ImGui::TextDisabled("whole frames, %.4g per second", mode->fps);
    }
    label_column("Key");
    int key = int(out.key);
    ImGui::SetNextItemWidth(300);
    e.track(ImGui::Combo("##key", &key, "Off (picture only)\0External: fill and key on two connectors\0Internal: over the card's input signal\0"));
    out.key = show::KeyOut(key);
    if (out.key != show::KeyOut::Off) {
        ImGui::SameLine();
        alpha_combo(e, "##dlalpha", out.key_straight);
        if (card && !(out.key == show::KeyOut::External ? card->external_key : card->internal_key)) {
            label_column("");
            ImGui::TextColored(color::standby, "The card does not offer this in its current profile (Desktop Video Setup)");
        }
    }
    label_column("");
    sink_status(app, o, render::Outputs::DECKLINK);
}

void draw_outputs_window(App& app) {
    if (!app.outputs_window) return;
    ImGui::SetNextWindowSize(ImVec2(680 * app.ui_scale, 600 * app.ui_scale), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Outputs", &app.outputs_window)) {
        const auto disp = render::displays();
        EditScope e(app);
        for (size_t o = 0; o < app.ws.outputs.size(); ++o) {
            auto& out = app.ws.outputs[o];
            ImGui::PushID(int(o));
            ImGui::SeparatorText(out.name.c_str());
            label_column("Name");
            ImGui::SetNextItemWidth(220);
            e.track(input_text("##name", out.name));
            label_column("Screen");
            if (out.stage) {
                if (ImGui::Button("Map to screens…")) { app.mapping_output = int(o); app.mapping_window = true; }
                ImGui::SameLine();
                ImGui::TextDisabled("virtual output, %d area(s)", int(out.regions.size()));
            }
            ImGui::SetNextItemWidth(300);
            const std::string cur = out.display < 0 ? "No screen (NDI or DeckLink only)" : out.display < int(disp.size())
                ? std::to_string(out.display + 1) + ": " + disp[size_t(out.display)].name + " (" + std::to_string(disp[size_t(out.display)].w) + "x" + std::to_string(disp[size_t(out.display)].h) + ")"
                : std::to_string(out.display + 1) + ": not connected";
            if (!out.stage && ImGui::BeginCombo("##disp", cur.c_str())) {
                if (ImGui::Selectable("No screen (NDI or DeckLink only)", out.display < 0)) { app.checkpoint(); out.display = -1; }
                for (const auto& d : disp) {
                    const std::string n = std::to_string(d.index + 1) + ": " + d.name + " (" + std::to_string(d.w) + "x" + std::to_string(d.h) +
                                          (d.index == 0 ? ", control screen)" : ")");
                    if (ImGui::Selectable(n.c_str(), out.display == d.index)) {
                        app.checkpoint();
                        out.display = d.index;
                        if (d.index != 0) { out.width = d.w; out.height = d.h; }
                    }
                }
                ImGui::EndCombo();
            }
            label_column("Resolution");
            int res[2] = {out.width, out.height};
            ImGui::SetNextItemWidth(220);
            e.track(ImGui::InputInt2("##res", res));
            out.width = std::clamp(res[0], 16, 16384);
            out.height = std::clamp(res[1], 16, 16384);
            label_column("Window");
            if (!out.stage) {
                e.track(ImGui::Checkbox("Full screen", &out.fullscreen));
                tooltip("Covers the whole screen. On the control screen the output always opens as a window.");
                ImGui::SameLine();
            }
            e.track(ImGui::Checkbox("Enabled", &out.enabled));
            ImGui::SameLine();
            ImGui::Checkbox("Test pattern", &out.test_pattern);
            if (!out.stage) {
                label_column("Delay");
                float ms = float(out.delay_ms);
                ImGui::SetNextItemWidth(220);
                const bool later = ImGui::DragFloat("##delay", &ms, 0.5f, 0, float(show::Output::MAX_DELAY_MS), "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
                e.track(later);
                if (later) out.delay_ms = std::round(ms);
                tooltip("Shows everything on this output this much later, so that screens with different delay match");
            }
            label_column("Background");
            ImGui::BeginDisabled(out.has_alpha());
            e.track(ImGui::ColorEdit3("##bg", out.background, ImGuiColorEditFlags_NoInputs));
            ImGui::EndDisabled();
            ImGui::SameLine();
            bool clear = out.has_alpha();
            ImGui::BeginDisabled(clear && !out.transparent); // key/fill är alltid genomskinligt
            e.track(ImGui::Checkbox("Transparent (alpha)", &clear));
            if (!(out.has_alpha() && !out.transparent)) out.transparent = clear;
            ImGui::EndDisabled();
            tooltip("Empty areas become transparent. Always on with key and fill.");
            draw_ndi_output(app, e, o);
            draw_decklink_output(app, e, o);
            if (out.ndi || !out.decklink.empty()) {
                label_column("Audio");
                e.track(ImGui::Checkbox("Send the audio mix with NDI and DeckLink", &out.send_audio));
            }
            if (app.ws.outputs.size() > 1) {
                ImGui::NewLine();
                ImGui::SameLine(ImGui::GetWindowWidth() - 90 * app.ui_scale);
                if (ImGui::SmallButton("Remove")) {
                    app.checkpoint();
                    show::remove_output(app.ws, o);
                    ImGui::PopID();
                    break;
                }
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (ImGui::Button("Add output")) {
            app.checkpoint();
            show::Output out;
            out.name = "Output " + std::to_string(app.ws.outputs.size() + 1);
            out.display = std::min(int(app.ws.outputs.size()) + 1, std::max(0, int(disp.size()) - 1));
            if (out.display < int(disp.size()) && out.display > 0) { out.width = disp[size_t(out.display)].w; out.height = disp[size_t(out.display)].h; }
            app.ws.outputs.push_back(out);
        }
        ImGui::SameLine();
        if (ImGui::Button("Add virtual output")) new_virtual_output(app);
        tooltip("One large picture that is spread over several screens");
        ImGui::SameLine();
        ImGui::TextDisabled("%d screen(s) connected", int(disp.size()));
    }
    ImGui::End();
}

// En nätverkslänk: vem som får ansluta, porten och adressen att skriva in i det andra programmet.
// Hör till datorn, inte till arbetsfilen. Därför utan ångra och utan "osparat".
template <class Link, class Config>
bool draw_link(Link& link, Config c, const char* label, const char* help, int clients, const std::string& error) {
    const char* names[] = {"Off", "This computer only", "The whole network"};
    int access = int(c.access);
    ImGui::PushID(label);
    label_column(label);
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("##access", &access, names, 3)) { c.access = control::Access(access); link.set_config(c); }
    tooltip(help);
    if (c.access == control::Access::Off) { ImGui::PopID(); return false; }
    label_column("Port");
    ImGui::SetNextItemWidth(120);
    static int port = 0;
    static ImGuiID typing = 0;           // rutan som man skriver i just nu
    const ImGuiID id = ImGui::GetID("##port");
    int value = typing == id ? port : c.port;
    ImGui::InputInt("##port", &value, 0);
    if (ImGui::IsItemActive()) { typing = id; port = value; }
    else if (typing == id) typing = 0;
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        c.port = std::clamp(value, 1, 65535);
        if (c.port != link.config().port) link.set_config(c);
    }
    ImGui::PopID();
    if (!error.empty()) { ImGui::TextColored(color::danger, "%s", error.c_str()); return false; }
    if (clients > 0) ImGui::TextColored(color::running, "%d connected", clients);
    else ImGui::TextDisabled("Nothing is connected");
    return true;
}

// Adresserna kan ändras medan rutan är öppen, men behöver inte läsas varje bildruta.
const char* address_of(control::Access access) {
    static std::string where;
    static double read_at = -100;
    if (access == control::Access::ThisComputer) return "127.0.0.1";
    if (ImGui::GetTime() - read_at > 5) {
        read_at = ImGui::GetTime();
        where.clear();
        for (const auto& a : control::local_addresses()) where += (where.empty() ? "" : ", ") + a;
    }
    return where.empty() ? "no network" : where.c_str();
}

void draw_companion_settings(App& app) {
    ImGui::SeparatorText("Bitfocus Companion");
    if (draw_link(app.remote, app.remote.config(), "Control from", "There is no password. Use The whole network only on a network you trust.",
                  app.remote.server().clients(), app.remote.server().error()))
        ImGui::TextDisabled("Address for Companion: %s", address_of(app.remote.config().access));
}

void draw_countdown_settings(App& app) {
    ImGui::SeparatorText("WL Timer countdown");
    if (draw_link(app.countdown, app.countdown.config(), "Show time left to", "WL Timer can read the time left of the cues, but never start or stop them. There is no password.",
                  app.countdown.clients(), app.countdown.error()))
        ImGui::TextDisabled("In WL Timer, open Preferences > QLab and enter:\nComputer %s, port %d, no passcode",
                            address_of(app.countdown.config().access), app.countdown.config().port);
}

// ---------- konvertering till WLC1 ----------

std::string about_time(double s) {
    if (s < 10) return "a few seconds";
    if (s < 55) return "about " + std::to_string(int(std::ceil(s / 5) * 5)) + " s";
    const int m = int(std::ceil(s / 60));
    if (m < 60) return "about " + std::to_string(m) + " min";
    return "about " + std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
}

std::string file_size(double bytes) {
    char s[32];
    if (bytes >= 1e9) std::snprintf(s, sizeof s, "%.1f GB", bytes / 1e9);
    else std::snprintf(s, sizeof s, "%.0f MB", std::max(1.0, bytes / 1e6));
    return s;
}

// Aldrig en spärrande ruta: visningen ska gå att köra medan frågan är uppe och medan filer konverteras.
void draw_convert_window(App& app) {
    using convert::State;
    if (!app.convert_window) return;
    const auto items = app.converter.items();
    if (items.empty()) { app.convert_window = false; return; }
    int asking = 0, waiting = 0, finished = 0;
    double seconds = 0, bytes = 0, before = 0;      // before: det som redan står i kön
    bool all_known = true, unknown = false;
    for (const auto& i : items) {
        if (i.state == State::Asking) {
            ++asking;
            unknown = unknown || i.unknown;
            all_known = all_known && i.seconds >= 0;
            seconds += std::max(0.0, i.seconds);
            bytes += std::max(0.0, i.bytes);
        } else if (i.state == State::Queued || i.state == State::Running) { ++waiting; before += std::max(0.0, i.seconds); }
        else ++finished;
    }
    const float s = app.ui_scale;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(680 * s, 0));
    if (ImGui::Begin("Convert to WLC1", &app.convert_window, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (asking) {
            ImGui::Text("Convert %s to WLC1?", asking == 1 ? "this video" : (std::to_string(asking) + " videos").c_str());
            ImGui::TextDisabled("WLC1 is decoded on the graphics card, so it plays with less load on the computer.");
            ImGui::TextDisabled("The new file is saved next to the original, and the original is kept.");
            ImGui::Spacing();
        }
        const float line = ImGui::GetFrameHeightWithSpacing();
        const float h = std::min(float(items.size()) + 1.2f, 9.0f) * line;
        if (ImGui::BeginTable("files", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH, ImVec2(0, h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 210 * s);
            ImGui::TableSetupColumn("New size", ImGuiTableColumnFlags_WidthFixed, 80 * s);
            ImGui::TableSetupColumn("##stop", ImGuiTableColumnFlags_WidthFixed, 60 * s);
            ImGui::TableHeadersRow();
            for (const auto& i : items) {
                ImGui::TableNextRow();
                ImGui::PushID(int(i.id));
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(media::utf8_filename(i.input).c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s, %d x %d", i.input.c_str(), i.codec.c_str(), i.width, i.height);
                ImGui::TableSetColumnIndex(1);
                const std::string time = i.seconds >= 0 ? about_time(i.seconds) : i.unknown ? "unknown" : "measuring…";
                switch (i.state) {
                    case State::Asking: ImGui::TextUnformatted(time.c_str()); break;
                    case State::Queued: ImGui::TextDisabled("waiting, %s", time.c_str()); break;
                    case State::Running: {
                        const std::string label = std::to_string(int(i.fraction * 100)) + "%" + (i.seconds >= 0 ? ", " + time + " left" : "");
                        ImGui::ProgressBar(float(i.fraction), ImVec2(-1, 0), label.c_str());
                        break;
                    }
                    case State::Done:
                        ImGui::TextColored(color::running, "done");
                        if (!i.message.empty()) { ImGui::SameLine(); ImGui::TextDisabled("(note)"); tooltip(i.message.c_str()); }
                        break;
                    case State::Failed:
                        ImGui::TextColored(color::danger, "failed, original kept");
                        tooltip(i.message.c_str());
                        break;
                    case State::Canceled: ImGui::TextDisabled("canceled, original kept"); break;
                }
                ImGui::TableSetColumnIndex(2);
                if (i.bytes > 0 && i.state != State::Failed && i.state != State::Canceled) ImGui::TextUnformatted(file_size(i.bytes).c_str());
                ImGui::TableSetColumnIndex(3);
                if ((i.state == State::Queued || i.state == State::Running) && ImGui::SmallButton("Cancel")) app.converter.cancel(i.id);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (asking) {
            const char* levels[] = {"Compact (smallest)", "Standard", "High", "Master (largest)"};
            int q = app.converter.quality() - 1;
            label_column("Quality");
            ImGui::SetNextItemWidth(220);
            if (ImGui::Combo("##quality", &q, levels, 4)) { app.converter.set_quality(q + 1); app.save_convert_settings(); }
            if (all_known) {
                ImGui::Text("Total: %s, %s", about_time(seconds).c_str(), file_size(bytes).c_str());
                if (waiting) { ImGui::SameLine(); ImGui::TextDisabled("after the files already waiting (%s)", about_time(before).c_str()); }
            } else ImGui::TextDisabled("%s", unknown ? "The time could not be measured for every file." : "Measuring how fast this computer converts…");
            // Kontrolleras sällan: frågan går till disken.
            static double free = -1, checked = -100;
            if (ImGui::GetTime() - checked > 2) {
                checked = ImGui::GetTime();
                for (const auto& i : items) if (i.state == State::Asking) { free = convert::Converter::free_space(i.input); break; }
            }
            if (free >= 0 && bytes > free) ImGui::TextColored(color::danger, "Not enough space on the disk: %s free", file_size(free).c_str());
            bool ask = app.ask_convert;
            if (ImGui::Checkbox("Ask when I add videos", &ask)) { app.ask_convert = ask; app.save_convert_settings(); }
            tooltip("You can turn this on again in Window > Settings.");
            ImGui::Spacing();
            if (ImGui::Button("Convert", ImVec2(130 * s, 0))) app.converter.accept();
            ImGui::SameLine();
            if (ImGui::Button("Keep originals", ImVec2(130 * s, 0))) app.converter.decline();
        } else {
            if (waiting) ImGui::TextDisabled("You can keep working. Each cue changes to the new file when it is ready.");
            if (ImGui::Button(waiting ? "Hide" : "Close", ImVec2(130 * s, 0))) app.convert_window = false;
            if (waiting) {
                ImGui::SameLine();
                if (ImGui::Button("Cancel all", ImVec2(130 * s, 0))) app.converter.cancel_all();
            }
        }
    }
    ImGui::End();
    // Stängd ruta med en obesvarad fråga: samma som att behålla originalen.
    if (!app.convert_window) {
        app.converter.decline();
        app.converter.clear_finished();
    }
}

void draw_convert_quit(App& app) {
    if (app.confirm_convert_quit) { ImGui::OpenPopup("Conversion running"); app.confirm_convert_quit = false; }
    if (ImGui::BeginPopupModal("Conversion running", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Videos are still being converted. If you quit now, the unfinished ones are lost.");
        ImGui::TextUnformatted("The originals are kept.");
        ImGui::Spacing();
        if (ImGui::Button("Keep converting", ImVec2(150, 0))) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Quit", ImVec2(110, 0))) { ImGui::CloseCurrentPopup(); app.running = false; }
        ImGui::EndPopup();
    }
}

void draw_settings_window(App& app) {
    if (!app.settings_window) return;
    ImGui::SetNextWindowSize(ImVec2(520 * app.ui_scale, 710 * app.ui_scale), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Settings", &app.settings_window)) {
        EditScope e(app);
        ImGui::SeparatorText("Audio");
        label_column("Device");
        ImGui::SetNextItemWidth(320);
        const std::string cur = app.ws.settings.audio_device.empty() ? "System default" : app.ws.settings.audio_device;
        if (ImGui::BeginCombo("##dev", cur.c_str())) {
            std::vector<std::string> names{""};
            for (const auto& d : audio::Mixer::devices()) names.push_back(d.name);
            for (const auto& n : names) {
                if (ImGui::Selectable(n.empty() ? "System default" : n.c_str(), n == app.ws.settings.audio_device)) {
                    app.checkpoint();
                    app.engine->stop_all(0);
                    app.ws.settings.audio_device = n;
                    std::string err;
                    if (!app.mixer.open(n, err)) app.set_status(err);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::TextDisabled("Output: 48 kHz stereo, %.0f ms buffer", app.mixer.latency_ms());
        ImGui::SeparatorText("Show control");
        float pf = float(app.ws.settings.panic_fade);
        label_column("Stop all fade");
        ImGui::SetNextItemWidth(160);
        e.track(ImGui::DragFloat("##pf", &pf, 0.05f, 0.0f, 30.0f, "%.2f s"));
        app.ws.settings.panic_fade = pf;
        label_column("Crossfade");
        e.track(ImGui::Checkbox("##xf", &app.ws.settings.crossfade));
        tooltip("A cue crossfades from what is playing on the same layer. Audio cues crossfade from other audio cues.\nEach cue can be set to do something else, under Basics.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(130);
        ImGui::BeginDisabled(!app.ws.settings.crossfade);
        float xt = float(app.ws.settings.crossfade_time);
        e.track(ImGui::DragFloat("##xt", &xt, 0.05f, 0.0f, 60.0f, xt > 0 ? "%.2f s" : "cut"));
        app.ws.settings.crossfade_time = std::max(0.0f, xt);
        ImGui::EndDisabled();
        float gi = float(app.engine->min_go_interval);
        label_column("GO protection");
        ImGui::SetNextItemWidth(160);
        if (ImGui::DragFloat("##gi", &gi, 0.01f, 0.0f, 2.0f, "%.2f s")) app.engine->min_go_interval = gi;
        tooltip("A second GO within this time is ignored (double press protection).");
        draw_companion_settings(app);
        draw_countdown_settings(app);
        ImGui::SeparatorText("Video");
        if (ImGui::Checkbox("Ask to convert to WLC1 when I add videos", &app.ask_convert)) app.save_convert_settings();
        e.track(ImGui::Checkbox("Wait for the screen refresh (vsync)", &app.ws.settings.vsync));
        ImGui::TextDisabled("GPU: %s", app.gl_renderer.c_str());
        ImGui::TextDisabled("OpenGL %s", app.gl_version.c_str());
        ImGui::SeparatorText("NDI");
        std::string why;
        if (io::ndi_available(why)) ImGui::TextDisabled("%s", io::ndi_version().c_str());
        else ImGui::TextDisabled("%s", why.c_str());
    }
    ImGui::End();
}

void draw_about(App& app) {
    if (!app.about_window) return;
    if (ImGui::Begin("About WL Cue", &app.about_window, ImGuiWindowFlags_AlwaysAutoResize)) {
        const int logo = int(160 * app.ui_scale);
        if (const GLuint tex = logo_texture(logo)) ImGui::Image(ImTextureID(intptr_t(tex)), ImVec2(float(logo), float(logo)));
        ImGui::PushFont(font_big);
        ImGui::TextColored(color::accent, "WL Cue");
        ImGui::PopFont();
        ImGui::Text("Version %s", WLCUE_VERSION);
        ImGui::TextDisabled("Cue-based show playback for video, audio, images and text.");
        ImGui::TextDisabled("Plays WLC1, WLC2, ProRes, HAP, H.264, NotchLC and everything FFmpeg reads.");
        ImGui::TextDisabled("NDI® is a registered trademark of Vizrt NDI AB. https://ndi.video");
        ImGui::TextDisabled("Free software under the GNU GPL, version 3 or later. No warranty. See LICENSE.txt.");
        ImGui::TextDisabled("https://utilities.widelane.se");
        ImGui::Spacing();
        ImGui::TextUnformatted("Keys:");
        ImGui::BulletText("Space  GO");
        ImGui::BulletText("Esc  Stop all (fade), twice = stop now");
        ImGui::BulletText("P  Pause / resume all");
        ImGui::BulletText("S  Stop the selected cue (fade), twice = stop now");
        ImGui::BulletText("V  Start the selected cue, without moving standby");
        ImGui::BulletText("Shift+P  Pause / resume the selected cue");
        ImGui::BulletText("Home / End  Standby to the first / last cue");
        ImGui::BulletText("N, Q, O  Edit number, name, notes");
        ImGui::BulletText("E, D, W  Edit pre-wait, duration, post-wait");
        ImGui::BulletText("C  Change how the cue continues");
        ImGui::BulletText("Up / Down  Move standby");
        ImGui::BulletText("%s", keys("Ctrl+Up / Ctrl+Down  Move the selected cue"));
        ImGui::BulletText("%s", keys("Ctrl+L  Outputs live on screens"));
        ImGui::BulletText("%s", keys("Ctrl+Shift+P  Performance panel"));
    }
    ImGui::End();
}

// ---------- prestandarutan i nedre högra hörnet ----------

void perf_row(const char* label, const char* value, float frac = -1.0f, float warn = 0.7f, float bad = 0.9f) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextDisabled("%s", label);
    ImGui::TableSetColumnIndex(1);
    if (frac >= 0) {
        const ImVec4 col = frac >= bad ? color::danger : frac >= warn ? color::standby : color::running;
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
        ImGui::ProgressBar(std::clamp(frac, 0.0f, 1.0f), ImVec2(-1, ImGui::GetTextLineHeight()), value);
        ImGui::PopStyleColor();
    } else {
        ImGui::TextUnformatted(value);
    }
}

void draw_perf(App& app, ImVec2 corner) {
    if (!app.perf_open) return;
    const perf::Snapshot& s = app.perf.snap;
    const float w = 340 * app.ui_scale;
    ImGui::SetNextWindowPos(corner, ImGuiCond_Always, ImVec2(1, 1));
    ImGui::SetNextWindowSize(ImVec2(w, 0), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.10f, 0.115f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    if (ImGui::Begin("##perf", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoCollapse)) {
        ImGui::TextColored(color::accent, "PERFORMANCE");
        ImGui::SameLine(w - 30 * app.ui_scale);
        if (ImGui::SmallButton("×")) app.perf_open = false;
        // Bildtider
        const auto& hist = app.perf.frame_history;
        if (!hist.empty()) {
            const float top = std::max(34.0f, *std::max_element(hist.begin(), hist.end()));
            char over[48];
            std::snprintf(over, sizeof over, "frame time, max %.1f ms", s.frame_ms_max);
            ImGui::PlotLines("##ft", hist.data(), int(hist.size()), 0, over, 0.0f, top, ImVec2(-1, 46 * app.ui_scale));
        }
        char buf[128];
        if (ImGui::BeginTable("perf", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 98 * app.ui_scale);
            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
            std::snprintf(buf, sizeof buf, "%.1f fps   %.1f ms", s.ui_fps, s.frame_ms);
            perf_row("Control", buf);
            for (size_t o = 0; o < s.output_fps.size(); ++o) {
                if (s.output_fps[o] <= 0) continue;
                std::snprintf(buf, sizeof buf, "%.1f fps", s.output_fps[o]);
                perf_row(o < app.ws.outputs.size() ? app.ws.outputs[o].name.c_str() : "Output", buf);
            }
            std::snprintf(buf, sizeof buf, "%d active cue%s", s.active_cues, s.active_cues == 1 ? "" : "s");
            perf_row("Cues", buf);
            std::snprintf(buf, sizeof buf, "%llu shown, %llu dropped", static_cast<unsigned long long>(s.video_presented),
                          static_cast<unsigned long long>(s.video_dropped));
            perf_row("Video frames", buf);
            if (s.decode_queue_min >= 0) {
                std::snprintf(buf, sizeof buf, "decode queue %d / %d", s.decode_queue_min, s.decode_queue_cap);
                perf_row("", buf, s.decode_queue_cap ? 1.0f - float(s.decode_queue_min) / float(s.decode_queue_cap) : 0.0f, 0.6f, 0.85f);
            }
            std::snprintf(buf, sizeof buf, "%.0f MB/s  (media %.0f MB/s)", s.disk_read_mb, s.media_read_mb);
            perf_row("Disk read", buf);
            std::snprintf(buf, sizeof buf, "%.0f MB/s", s.upload_mb);
            perf_row("To GPU", buf);
            std::snprintf(buf, sizeof buf, "WL Cue %.0f %%", s.cpu_process);
            perf_row("CPU", buf, float(s.cpu_process / 100.0));
            std::snprintf(buf, sizeof buf, "system %.0f %%  (%d threads)", s.cpu_system, s.cpu_cores);
            perf_row("", buf, float(s.cpu_system / 100.0));
            if (s.gpu_util >= 0) {
                if (s.gpu_util_self >= 0) std::snprintf(buf, sizeof buf, "3D %.0f %%  (WL Cue %.0f %%)", s.gpu_util, s.gpu_util_self);
                else std::snprintf(buf, sizeof buf, "%.0f %%  (all programs)", s.gpu_util);
                perf_row("GPU", buf, float(s.gpu_util / 100.0));
            } else {
                perf_row("GPU", "load: not available here");
            }
            std::snprintf(buf, sizeof buf, "render %.2f ms per frame", s.gpu_ms);
            perf_row("", buf);
            if (s.vram_used_mb >= 0) {
                std::snprintf(buf, sizeof buf, "%.0f / %.0f MB", s.vram_used_mb, s.vram_budget_mb);
                perf_row("GPU memory", buf, s.vram_budget_mb > 0 ? float(s.vram_used_mb / s.vram_budget_mb) : 0.0f);
            }
            std::snprintf(buf, sizeof buf, "WL Cue %.0f MB, system %.0f %%", s.ram_mb, s.ram_system_pct);
            perf_row("Memory", buf, float(s.ram_system_pct / 100.0), 0.8f, 0.92f);
            std::snprintf(buf, sizeof buf, "%d voices, %.0f ms, mixer %.1f %%", s.voices, s.audio_latency_ms, s.audio_load);
            perf_row("Audio", buf);
            std::snprintf(buf, sizeof buf, "%llu", static_cast<unsigned long long>(s.audio_underruns));
            perf_row("Audio dropouts", buf);
            ImGui::EndTable();
        }
        ImGui::TextDisabled("%s", s.gpu_name.c_str());
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

// ---------- statusrad ----------

void draw_status_bar(App& app, float h) {
    ImGui::BeginChild("status", ImVec2(0, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPosY((h - ImGui::GetTextLineHeight()) * 0.5f);
    const double t = app.now();
    if (!app.engine->last_error.empty() && t - app.engine->last_error_time < 8) ImGui::TextColored(color::danger, "%s", app.engine->last_error.c_str());
    else if (!app.status.empty() && t - app.status_time < 6) ImGui::TextUnformatted(app.status.c_str());
    else {
        int n = 0;
        app.ws.for_each([&](const CuePtr&, int) { ++n; });
        ImGui::TextDisabled("%d cues  ·  %d output(s)", n, int(app.ws.outputs.size()));
    }
    // Konverteringen syns även när rutan är gömd.
    if (!app.convert_window) {
        int left = 0, failed = 0;
        double percent = 0;
        for (const auto& i : app.converter.items()) {
            if (i.state == convert::State::Queued || i.state == convert::State::Running) ++left;
            if (i.state == convert::State::Running) percent = i.fraction * 100;
            if (i.state == convert::State::Failed) ++failed;
        }
        if (left || failed) {
            ImGui::SameLine(0, 24 * app.ui_scale);
            char label[96];
            if (left) std::snprintf(label, sizeof label, "Converting %.0f%%, %d left###conv", percent, left);
            else std::snprintf(label, sizeof label, "%d conversion(s) failed###conv", failed);
            if (ImGui::SmallButton(label)) app.convert_window = true;
        }
    }
    // Prestandaknappen längst ner till höger
    const perf::Snapshot& s = app.perf.snap;
    char label[96];
    std::snprintf(label, sizeof label, "%s %.0f fps  CPU %.0f%%%s", app.perf_open ? "▾" : "▴", s.ui_fps, s.cpu_process,
                  s.gpu_util >= 0 ? ("  GPU " + std::to_string(int(s.gpu_util)) + "%").c_str() : "");
    const float bw = ImGui::CalcTextSize(label).x + 20 * app.ui_scale;
    ImGui::SameLine(ImGui::GetWindowWidth() - bw - 6 * app.ui_scale);
    ImGui::SetCursorPosY((h - ImGui::GetFrameHeight()) * 0.5f);
    const bool warn = s.frame_ms_max > 40 || s.video_dropped > 0 || s.audio_underruns > 0;
    if (warn) ImGui::PushStyleColor(ImGuiCol_Text, color::standby);
    if (ImGui::Button(label, ImVec2(bw, 0))) app.perf_open = !app.perf_open;
    if (warn) ImGui::PopStyleColor();
    tooltip(keys("Performance (Ctrl+Shift+P)"));
    ImGui::EndChild();
}

// ---------- meny och kortkommandon ----------

void request_discard(App& app, App::AfterDiscard what) {
    if (app.ws.dirty) { app.confirm_discard = true; app.after_discard = what; return; }
    if (what == App::AfterDiscard::New) app.new_workspace();
    else if (what == App::AfterDiscard::Open) {
        const auto f = open_files("Open workspace", FileFilter::Workspace, false);
        if (!f.empty()) app.open_workspace(f[0]);
    } else if (what == App::AfterDiscard::Quit) {
        if (app.converter.busy()) app.confirm_convert_quit = true;
        else app.running = false;
    }
}

void draw_menu(App& app) {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New", keys("Ctrl+N"))) request_discard(app, App::AfterDiscard::New);
        if (ImGui::MenuItem("Open…", keys("Ctrl+O"))) request_discard(app, App::AfterDiscard::Open);
        if (ImGui::MenuItem("Save", keys("Ctrl+S"))) app.save_workspace(false);
        if (ImGui::MenuItem("Save as…", keys("Ctrl+Shift+S"))) app.save_workspace(true);
        ImGui::Separator();
        if (ImGui::MenuItem("Add media files…", keys("Ctrl+I"))) app.add_files(open_files("Add media", FileFilter::Media, true));
        ImGui::Separator();
        if (ImGui::MenuItem("Quit")) app.quit_requested = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", keys("Ctrl+Z"), false, !app.undo.empty())) app.do_undo();
        if (ImGui::MenuItem("Redo", keys("Ctrl+Y"), false, !app.redo.empty())) app.do_redo();
        ImGui::Separator();
        const bool sel = app.ws.find(app.selected) != nullptr;
        if (ImGui::MenuItem("Duplicate", keys("Ctrl+D"), false, sel)) app.duplicate_selected();
        if (ImGui::MenuItem("Put in a group", keys("Ctrl+G"), false, sel)) app.group_selected();
        if (ImGui::MenuItem("Move up", keys("Ctrl+Up"), false, sel)) app.move_selected(-1);
        if (ImGui::MenuItem("Move down", keys("Ctrl+Down"), false, sel)) app.move_selected(1);
        if (ImGui::MenuItem("Delete", "Del", false, sel)) app.delete_selected();
        ImGui::Separator();
        if (ImGui::MenuItem("Renumber all cues")) {
            app.checkpoint();
            int n = 1;
            app.ws.for_each([&](const CuePtr& c, int) { if (c->type != CueType::Memo) c->number = std::to_string(n++); });
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Cue")) {
        for (const auto& it : NEW_CUES)
            if (ImGui::MenuItem((std::string(type_icon(it.t)) + "  " + it.name).c_str(), keys(it.key))) app.add_cue(it.t);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Show")) {
        if (ImGui::MenuItem("GO", "Space")) app.engine->go();
        if (ImGui::MenuItem("Stop all", "Esc")) app.panic();
        if (ImGui::MenuItem("Pause all", "P")) app.engine->pause_all();
        if (ImGui::MenuItem("Resume all")) app.engine->resume_all();
        ImGui::Separator();
        const bool sel = app.ws.find(app.selected) != nullptr;
        if (ImGui::MenuItem("Start selected cue", "V", false, sel)) app.engine->start(app.ws.find(app.selected));
        if (ImGui::MenuItem("Stop selected cue", "S", false, sel)) app.stop_selected();
        if (ImGui::MenuItem("Pause selected cue", "Shift+P", false, sel)) app.pause_selected();
        ImGui::Separator();
        if (ImGui::MenuItem("Crossfade to the next cue", nullptr, app.ws.settings.crossfade)) { app.checkpoint(); app.ws.settings.crossfade = !app.ws.settings.crossfade; }
        ImGui::Separator();
        bool live = app.outputs.live();
        if (ImGui::MenuItem("Outputs live on screens", keys("Ctrl+L"), &live)) app.outputs.set_live(live);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Window")) {
        ImGui::MenuItem("Outputs…", nullptr, &app.outputs_window);
        ImGui::MenuItem("Mapping…", nullptr, &app.mapping_window);
        ImGui::MenuItem("Settings…", nullptr, &app.settings_window);
        if (ImGui::MenuItem("Conversions…", nullptr, app.convert_window, !app.converter.items().empty())) app.convert_window = true;
        ImGui::MenuItem("Performance", keys("Ctrl+Shift+P"), &app.perf_open);
        ImGui::Separator();
        ImGui::MenuItem("About WL Cue", nullptr, &app.about_window);
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

void handle_keys(App& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return; // man skriver i ett fält
    const bool ctrl = io.KeyCtrl || io.KeySuper, shift = io.KeyShift;
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (pressed(ImGuiKey_Space)) app.engine->go();
    if (pressed(ImGuiKey_Escape)) app.panic();
    if (app.confirm_discard || ImGui::GetTopMostPopupModal()) return;
    if (const CuePtr c = app.ws.find(app.selected); c && !ctrl && !io.KeyAlt) {
        if (pressed(ImGuiKey_S)) app.stop_selected();
        if (pressed(ImGuiKey_V)) app.engine->start(c);
        if (shift && pressed(ImGuiKey_P)) app.pause_selected();
        if (pressed(ImGuiKey_N)) app.focus_field = "number";
        if (pressed(ImGuiKey_Q)) app.focus_field = "name";
        if (pressed(ImGuiKey_O)) app.focus_field = "notes";
        if (pressed(ImGuiKey_E)) app.focus_field = "Pre-wait";
        if (pressed(ImGuiKey_W)) app.focus_field = "Post-wait";
        if (pressed(ImGuiKey_D) && (c->type == CueType::Fade || c->type == CueType::Stop || c->type == CueType::Wait ||
                                    (show::is_visual(c->type) && c->type != CueType::Video))) app.focus_field = "length";
        if (pressed(ImGuiKey_C)) { app.checkpoint(); c->cont = show::Continue((int(c->cont) + 1) % 3); }
    }
    if (!ctrl && pressed(ImGuiKey_Home) && !app.ws.cues.empty()) { app.engine->set_playhead(app.ws.cues.front()->id); app.selected = app.engine->playhead; }
    if (!ctrl && pressed(ImGuiKey_End) && !app.ws.cues.empty()) { app.engine->set_playhead(app.ws.cues.back()->id); app.selected = app.engine->playhead; }
    if (!ctrl && !shift && pressed(ImGuiKey_P)) {
        bool any_running = false;
        for (const auto& i : app.engine->instances()) any_running = any_running || i->state == show::RunState::Running;
        if (any_running) app.engine->pause_all(); else app.engine->resume_all();
    }
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_UpArrow)) { app.engine->move_playhead(-1); app.selected = app.engine->playhead; }
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { app.engine->move_playhead(1); app.selected = app.engine->playhead; }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_UpArrow)) app.move_selected(-1);
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) app.move_selected(1);
#if defined(__APPLE__)
    if (ctrl && pressed(ImGuiKey_Backspace)) app.delete_selected();   // Mac-tangentbord saknar ofta Delete
#endif
    if (pressed(ImGuiKey_Delete) || (!ctrl && pressed(ImGuiKey_Backspace) && io.KeyAlt)) app.delete_selected();
    if (ctrl) {
        if (pressed(ImGuiKey_S)) app.save_workspace(shift);
        if (pressed(ImGuiKey_O)) request_discard(app, App::AfterDiscard::Open);
        if (pressed(ImGuiKey_N)) request_discard(app, App::AfterDiscard::New);
        if (pressed(ImGuiKey_Z)) { if (shift) app.do_redo(); else app.do_undo(); }
        if (pressed(ImGuiKey_Y)) app.do_redo();
        if (pressed(ImGuiKey_D)) app.duplicate_selected();
        if (pressed(ImGuiKey_G)) app.group_selected();
        if (pressed(ImGuiKey_I)) app.add_files(open_files("Add media", FileFilter::Media, true));
        if (pressed(ImGuiKey_L)) app.outputs.set_live(!app.outputs.live());
        if (shift && pressed(ImGuiKey_P)) app.perf_open = !app.perf_open;
        const CueType keys[] = {CueType::Video, CueType::Audio, CueType::Image, CueType::Text, CueType::Fade,
                                CueType::Stop, CueType::Group, CueType::Wait, CueType::Memo};
        for (int k = 0; k < 9; ++k) if (pressed(ImGuiKey(ImGuiKey_1 + k))) app.add_cue(keys[k]);
        if (pressed(ImGuiKey_0)) app.add_cue(CueType::Ndi);
    }
}

void draw_confirm(App& app) {
    if (app.confirm_discard) { ImGui::OpenPopup("Unsaved changes"); app.confirm_discard = false; }
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("The workspace has unsaved changes.");
        ImGui::Spacing();
        auto proceed = [&] {
            const auto what = app.after_discard;
            app.after_discard = App::AfterDiscard::None;
            app.ws.dirty = false;
            request_discard(app, what);
        };
        if (ImGui::Button("Save", ImVec2(110, 0))) { ImGui::CloseCurrentPopup(); if (app.save_workspace(false)) proceed(); }
        ImGui::SameLine();
        if (ImGui::Button("Don't save", ImVec2(110, 0))) { ImGui::CloseCurrentPopup(); proceed(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { ImGui::CloseCurrentPopup(); app.after_discard = App::AfterDiscard::None; }
        ImGui::EndPopup();
    }
}

}

void draw(App& app) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 6));
    ImGui::Begin("WL Cue", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_MenuBar |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    draw_menu(app);
    draw_header(app);
    draw_quick_row(app);

    const float s = app.ui_scale;
    const float status_h = 30 * s;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float right_w = std::clamp(avail.x * 0.28f, 260 * s, 480 * s);
    const float inspector_h = std::clamp(avail.y * 0.36f, 200 * s, 360 * s);
    const float main_h = avail.y - status_h - ImGui::GetStyle().ItemSpacing.y;
    const float left_w = avail.x - right_w - ImGui::GetStyle().ItemSpacing.x;

    ImGui::BeginGroup();
    draw_cue_list(app, ImVec2(left_w, main_h - inspector_h - ImGui::GetStyle().ItemSpacing.y));
    draw_inspector(app, ImVec2(left_w, inspector_h));
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    const float previews_h = main_h * 0.52f;
    draw_previews(app, ImVec2(right_w, previews_h));
    draw_active(app, ImVec2(right_w, main_h - previews_h - ImGui::GetStyle().ItemSpacing.y));
    ImGui::EndGroup();
    draw_status_bar(app, status_h);
    const ImVec2 corner(vp->WorkPos.x + vp->WorkSize.x - 8 * s, vp->WorkPos.y + vp->WorkSize.y - status_h - 10 * s);
    ImGui::End();

    draw_outputs_window(app);
    draw_mapping_window(app);
    draw_settings_window(app);
    draw_convert_window(app);
    draw_convert_quit(app);
    draw_about(app);
    draw_perf(app, corner);
    draw_confirm(app);
    handle_keys(app);
    app.update_title();
}

bool save_output_shot(App& app, size_t output, const std::string& path) {
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!app.outputs.read_pixels(output, rgba, w, h)) return false;
    std::ofstream f(fs::u8path(path), std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (size_t i = 0; i < size_t(w) * h; ++i) f.write(reinterpret_cast<const char*>(&rgba[i * 4]), 3);
    return bool(f);
}

std::string missing_icon() {
    for (const auto& n : NEW_CUES) {
        unsigned int c = 0;
        ImTextCharFromUtf8(&c, type_icon(n.t), nullptr);
        for (ImFont* f : {ImGui::GetIO().FontDefault, font_big})
            if (!f->FindGlyphNoFallback(ImWchar(c))) return n.name;
    }
    return {};
}

}
