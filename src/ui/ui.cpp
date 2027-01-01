#include "render/cards.h"
#include <map>
#include "crash_log.h"
#include "ui/ui.h"
#include "app.h"
#include "io/decklink.h"
#include "io/ndi.h"
#include "media/probe.h"
#include "render/gl_api.h"
#include "render/text_raster.h"
#include "ui/clip_view.h"
#include "ui/dialogs.h"
#include "ui/keys.h"
#include "ui/logo.h"
#include "ui/computers_window.h"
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
#include <functional>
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

std::string fmt_wait(double s) { return s < 0 ? "-" + fmt_time(-s) : fmt_time(s); }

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
        case CueType::List: return "▤";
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

// ---------- dra och släpp ----------

// Det som ändrar listan görs när den har ritats klart.
std::vector<std::function<void()>> after_list;
std::vector<uint32_t> dragged;           // cuerna som dras

// Tar emot cuer och tomma cuer från snabbknapparna på en plats i listan. true = något hålls över platsen just nu.
bool accept_cues(App& app, App::Spot spot) {
    const auto flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("WLCUE_CUE", flags)) {
        for (uint32_t id : dragged) if (app.ws.inside(spot.in, id)) return false;     // en grupp kan inte läggas i sig själv
        if (p->IsDelivery()) after_list.push_back([&app, ids = dragged, spot] { app.place(ids, spot); });
        return true;
    }
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("WLCUE_NEW", flags)) {
        if (p->IsDelivery()) after_list.push_back([&app, t = *static_cast<const CueType*>(p->Data), spot] { app.add_cue(t, &spot); });
        return true;
    }
    return false;
}

void choose_file(App& app, uint32_t id) {
    const auto files = open_files("Choose the new file", FileFilter::Media, false);
    if (const CuePtr c = app.ws.find(id); c && !files.empty()) app.replace_file(c, files[0]);
}

// Ett DeckLink-kort går även när utgångarna inte är live.
const char* sink_note(App& app, const io::VideoSink& s) { return s.running() && !app.outputs.live() ? "  ·  empty picture until Outputs live" : ""; }

bool has_file(CueType t) { return t == CueType::Audio || t == CueType::Video || t == CueType::Image; }

// De nio färgerna och "ingen". true = färgen valdes nu.
bool color_buttons(App& app, float out[3]) {
    const float side = 22 * app.ui_scale;
    bool chosen = false;
    int n = 0;
    auto button = [&](const char* name, const float rgb[3]) {
        if (n++ % 5) ImGui::SameLine(0, 5 * app.ui_scale);
        const bool none = !rgb[0] && !rgb[1] && !rgb[2];
        if (ImGui::ColorButton(name, none ? ImVec4(0.16f, 0.17f, 0.19f, 1) : ImVec4(rgb[0], rgb[1], rgb[2], 1), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(side, side))) {
            std::copy(rgb, rgb + 3, out);
            chosen = true;
        }
        if (none) {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x + 5, b.y - 5), ImVec2(b.x - 5, a.y + 5), u32(color::muted), 1.5f * app.ui_scale);
        }
        tooltip(name);
    };
    const float none[3] = {0, 0, 0};
    button("No colour", none);
    for (const auto& c : show::cue_colors()) button(c.name, c.rgb);
    return chosen;
}

void set_color(App& app, const float rgb[3]) {
    app.checkpoint();
    for (uint32_t id : app.picked) if (const CuePtr c = app.ws.find(id)) std::copy(rgb, rgb + 3, c->color);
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
    if (app.ws.lists.size() > 1) ImGui::TextColored(color::standby, "STANDBY  ·  %s", app.ws.list()->name.c_str());
    else ImGui::TextColored(color::standby, "STANDBY");
    ImGui::PushFont(font_big);
    if (next) ImGui::TextUnformatted(((next->number.empty() ? "" : next->number + "   ") + next->name).c_str());
    else ImGui::TextDisabled(app.ws.cues().empty() ? app.locked() ? "Waiting for the show" : "Drop media files here to make cues" : "End of cue list");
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
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("WLCUE_NEW", &n.t, sizeof n.t);
            ImGui::Text("%s  New %s cue", type_icon(n.t), n.name);
            ImGui::EndDragDropSource();
        }
        auto centred = [&](ImFont* font, float size, const char* text, float middle) {
            const ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, text);
            dl->AddText(font, size, ImVec2(std::floor(at.x + (side - t.x) / 2), std::floor(at.y + middle * app.ui_scale - t.y / 2)), col, text);
        };
        centred(font_big, 24 * app.ui_scale, type_icon(n.t), 20);
        centred(ImGui::GetFont(), 12 * app.ui_scale, n.t == CueType::Ndi ? "NDI" : n.name, 42);
        if (!ImGui::GetDragDropPayload()) tooltip((std::string("New empty cue: ") + n.name + " (" + keys(n.key) + ")\nClick, or drag it to a place in the list").c_str());
    }
    ImGui::EndChild();
}

// ---------- flikar för cuelistorna ----------

void draw_list_tabs(App& app, float width) {
    const float s = app.ui_scale, h = 30 * s;
    static uint32_t renaming = 0;
    static std::string typed;
    static uint32_t hovering = 0;        // fliken som något hålls över, och sedan när
    static double hovering_since = 0;
    uint32_t hover_now = 0;
    ImGui::BeginChild("lists", ImVec2(width, h), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto lists = app.ws.lists;     // en kopia: flikarna kan byta plats medan de ritas
    bool rename = false;
    for (size_t n = 0; n < lists.size(); ++n) {
        const CuePtr& l = lists[n];
        const bool on = l == app.ws.list(), playing = app.engine->list_playing(l->id);
        ImGui::PushID(int(l->id));
        if (n) ImGui::SameLine(0, 3 * s);
        const float dot = playing ? 16 * s : 0;
        const ImVec2 text = ImGui::CalcTextSize(l->name.c_str());
        const ImVec2 size(std::max(84 * s, text.x + dot + 28 * s), h);
        if (ImGui::InvisibleButton("tab", size)) app.show_list(l->id);
        const bool hover = ImGui::IsItemHovered();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        dl->AddRectFilled(a, b, on ? IM_COL32(48, 54, 62, 255) : hover ? IM_COL32(38, 42, 48, 255) : IM_COL32(28, 31, 35, 255), 6 * s, ImDrawFlags_RoundCornersTop);
        if (on) dl->AddRectFilled(ImVec2(a.x, b.y - 3 * s), b, u32(color::accent));
        const float x = std::floor(a.x + (size.x - text.x - dot) / 2), y = std::floor(a.y + (h - text.y) / 2);
        if (playing) dl->AddCircleFilled(ImVec2(x + 4 * s, a.y + h / 2), 4 * s, u32(color::running));
        dl->AddText(ImVec2(x + dot, y), on ? ImGui::GetColorU32(ImGuiCol_Text) : u32(color::muted), l->name.c_str());
        if (hover && ImGui::IsMouseDoubleClicked(0)) { renaming = l->id; typed = l->name; rename = true; }
        if (!ImGui::GetDragDropPayload()) tooltip(keys("Click to show this list. What is playing goes on.\nDouble-click to rename, right-click for more (Ctrl+Left / Ctrl+Right)"));
        if (ImGui::BeginPopupContextItem("tabmenu")) {
            if (ImGui::MenuItem("Rename…")) { renaming = l->id; typed = l->name; rename = true; }
            if (ImGui::MenuItem("Fade out and stop this list", nullptr, false, playing)) app.engine->stop_cue(l->id);
            ImGui::Separator();
            if (ImGui::MenuItem("Delete list", nullptr, false, lists.size() > 1)) after_list.push_back([&app, id = l->id] { app.delete_list(id); });
            ImGui::EndPopup();
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("WLCUE_LIST", &l->id, sizeof l->id);
            ImGui::TextUnformatted(l->name.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            hover_now = l->id;
            if (accept_cues(app, {l->id, int(l->children.size())})) dl->AddRect(a, b, u32(color::standby), 6 * s, ImDrawFlags_RoundCornersTop, 2 * s);
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("WLCUE_LIST")) {
                const uint32_t id = *static_cast<const uint32_t*>(p->Data);
                after_list.push_back([&app, id, n] {
                    auto& all = app.ws.lists;
                    const auto it = std::find_if(all.begin(), all.end(), [&](const CuePtr& x) { return x->id == id; });
                    if (it == all.end() || n >= all.size() || size_t(it - all.begin()) == n) return;
                    app.checkpoint();
                    const CuePtr moved = *it;
                    all.erase(it);
                    all.insert(all.begin() + ptrdiff_t(n), moved);
                });
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::PopID();
    }
    // Hålls en cue stilla över en flik öppnas listan, så att den går att släppa på rätt plats där.
    const ImGuiPayload* drag = ImGui::GetDragDropPayload();
    if (!drag || drag->IsDataType("WLCUE_LIST")) hover_now = 0;
    if (hover_now != hovering) { hovering = hover_now; hovering_since = ImGui::GetTime(); }
    if (hovering && hovering != app.ws.list()->id && ImGui::GetTime() - hovering_since > 0.6) app.show_list(hovering);
    ImGui::SameLine(0, 6 * s);
    if (ImGui::Button("+", ImVec2(h, h - 2 * s))) app.add_list();
    tooltip("New cue list, with its own standby");
    if (rename) ImGui::OpenPopup("rename");
    if (ImGui::BeginPopup("rename")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(220 * s);
        const bool enter = ImGui::InputText("##name", typed.data(), typed.capacity() + 1, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CallbackResize,
            [](ImGuiInputTextCallbackData* d) { auto* t = static_cast<std::string*>(d->UserData); t->resize(size_t(d->BufTextLen)); d->Buf = t->data(); return 0; }, &typed);
        ImGui::SameLine();
        if (ImGui::Button("OK") || enter) {
            if (const CuePtr l = app.ws.find(renaming); l && !typed.empty() && l->name != typed) { app.checkpoint(); l->name = typed; }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

// Fyra storlekar på cuelistan, som bokstäver i växande storlek.
void draw_list_sizes(App& app) {
    const float s = app.ui_scale;
    const char* names[LIST_SIZES] = {"Small", "Normal", "Large", "Extra large"};
    for (int k = 0; k < LIST_SIZES; ++k) {
        ImGui::PushID(k);
        if (k) ImGui::SameLine(0, 0);
        if (ImGui::InvisibleButton("size", ImVec2(30 * s, 30 * s))) app.set_list_size(k);
        const bool on = app.list_size == k, hover = ImGui::IsItemHovered();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (on || hover) dl->AddRectFilled(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 2), on ? IM_COL32(48, 54, 62, 255) : IM_COL32(38, 42, 48, 255), 4 * s);
        const float px = (10 + 4 * float(k)) * s;
        const ImVec2 t = font_list[k]->CalcTextSizeA(px, 1000, 0, "A");
        dl->AddText(font_list[k], px, ImVec2(std::floor((a.x + b.x - t.x) / 2), std::floor(b.y - 6 * s - t.y * 0.95f)), u32(on ? color::accent : color::muted), "A");
        tooltip((std::string("Cue list size: ") + names[k]).c_str());
        ImGui::PopID();
    }
}

// ---------- cuelistan ----------

// Ligger det kopierade cuer i urklipp? Frågas högst två gånger i sekunden, bara medan en meny är öppen.
bool can_paste() {
    static double asked = -10;
    static bool yes = false;
    if (ImGui::GetTime() - asked > 0.5) {
        asked = ImGui::GetTime();
        char* text = SDL_GetClipboardText();
        yes = text && show::Workspace::can_paste(text);
        SDL_free(text);
    }
    return yes;
}

const char* group_mode_name(show::GroupMode m) {
    switch (m) {
        case show::GroupMode::Together: return "All at the same time";
        case show::GroupMode::Playlist: return "Playlist, one after another";
        case show::GroupMode::FirstEnter: return "First cue, then step through";
        case show::GroupMode::FirstNext: return "First cue only";
        case show::GroupMode::Random: return "One at random";
        case show::GroupMode::Slideshow: return "Slideshow";
    }
    return "";
}

const float LIST_ZOOM[LIST_SIZES] = {0.82f, 1.0f, 1.32f, 1.75f};
uint32_t renaming_cue = 0;               // namnet skrivs direkt i listan
bool rename_starts = false;

void draw_cue_row(App& app, const CuePtr& c, int depth, int& row) {
    show::Engine& eng = *app.engine;
    const float zoom = app.ui_scale * LIST_ZOOM[app.list_size];
    ImGui::TableNextRow(ImGuiTableRowFlags_None, 26.0f * zoom);
    ImGui::PushID(int(c->id));
    const bool is_playhead = eng.playhead == c->id;
    const bool is_selected = app.is_picked(c->id);
    app.rows.push_back(c->id);
    const double prog = eng.progress(c->id);
    const bool running = prog != -1;
    const bool colored = c->color[0] + c->color[1] + c->color[2] > 0;
    if (colored) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, u32(ImVec4(c->color[0], c->color[1], c->color[2], 0.30f)));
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
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyShift) after_list.push_back([&app, id = c->id] { app.select_more(id, true); });   // alla rader måste vara kända
        else if (io.KeyCtrl || io.KeySuper) app.select_more(c->id, false);
        else {
            app.select(c->id);
            eng.set_playhead(c->id);
            if (ImGui::IsMouseDoubleClicked(0)) {
                if (ImGui::TableGetHoveredColumn() == 2) { renaming_cue = c->id; rename_starts = true; }
                else if (c->type == CueType::Group) c->expanded = !c->expanded;
            }
        }
    }
    const ImVec2 row_min = ImGui::GetItemRectMin(), row_max = ImGui::GetItemRectMax();
    if (colored) ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(row_min.x, row_min.y), ImVec2(row_min.x + 4 * app.ui_scale, row_max.y), u32(ImVec4(c->color[0], c->color[1], c->color[2], 1)));
    if (ImGui::BeginPopupContextItem("row")) {
        if (!app.is_picked(c->id)) app.select(c->id);
        const bool many = app.picked.size() > 1;
        if (ImGui::MenuItem(many ? "Start these cues" : "Start this cue", "V")) app.start_selected();
        if (ImGui::MenuItem(many ? "Stop these cues" : "Stop this cue", "S", false, running || many)) app.stop_selected();
        if (ImGui::MenuItem("Set as standby", nullptr, false, !many)) eng.set_playhead(c->id);
        ImGui::Separator();
        if (has_file(c->type) && !many && ImGui::MenuItem(c->file.empty() ? "Choose file…" : "Replace file…")) after_list.push_back([&app, id = c->id] { choose_file(app, id); });
        if (ImGui::BeginMenu("Colour")) {
            float rgb[3];
            if (color_buttons(app, rgb)) { set_color(app, rgb); ImGui::CloseCurrentPopup(); }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Copy", keys("Ctrl+C"))) app.copy_selected();
        if (ImGui::MenuItem("Paste after", keys("Ctrl+V"), false, can_paste())) after_list.push_back([&app] { app.paste(); });
        if (ImGui::MenuItem("Duplicate", keys("Ctrl+D"))) after_list.push_back([&app] { app.duplicate_selected(); });
        if (ImGui::MenuItem("Put in a group", keys("Ctrl+G"))) after_list.push_back([&app] { app.group_selected(); });
        if (app.ws.lists.size() > 1 && ImGui::BeginMenu("Move to list")) {
            for (const auto& l : app.ws.lists)
                if (l != app.ws.list() && ImGui::MenuItem((l->name + "##" + std::to_string(l->id)).c_str())) after_list.push_back([&app, id = l->id] {
                    std::vector<uint32_t> ids;
                    for (const auto& x : app.selection()) ids.push_back(x->id);
                    if (const CuePtr to = app.ws.find(id)) app.place(ids, {id, int(to->children.size())});
                });
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(c->armed ? "Disarm" : "Arm")) {
            app.checkpoint();
            const bool on = !c->armed;
            for (uint32_t id : app.picked) if (const CuePtr x = app.ws.find(id)) x->armed = on;
        }
        if (ImGui::MenuItem("Delete", "Del")) after_list.push_back([&app] { app.delete_selected(); });
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {   // rutan vid musen ritas i draw(), även när en annan lista visas
        dragged.clear();
        if (app.is_picked(c->id)) for (const auto& x : app.selection()) dragged.push_back(x->id);
        else dragged = {c->id};
        ImGui::SetDragDropPayload("WLCUE_CUE", &c->id, sizeof c->id);
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        // Överst på raden: före. Nederst: efter. Mitt på en grupp: in i den.
        const CuePtr parent = app.ws.parent_of(c->id);
        const int at = app.ws.index_in_list(c->id);
        const float part = (ImGui::GetMousePos().y - row_min.y) / std::max(1.0f, row_max.y - row_min.y);
        const bool group = c->type == CueType::Group;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float left = row_min.x + (70 + 38 * float(depth)) * zoom;
        auto line = [&](float y, float x) {
            dl->AddCircleFilled(ImVec2(x, y), 4 * app.ui_scale, u32(color::standby));
            dl->AddLine(ImVec2(x, y), ImVec2(row_max.x, y), u32(color::standby), 2.5f * app.ui_scale);
        };
        if (group && part >= 0.25f && part <= 0.75f) {
            if (accept_cues(app, {c->id, int(c->children.size())})) dl->AddRect(row_min, row_max, u32(color::standby), 4 * app.ui_scale, 0, 2.5f * app.ui_scale);
        } else if (part < 0.5f) { if (accept_cues(app, {parent->id, at})) line(row_min.y, left); }
        else if (group && c->expanded) { if (accept_cues(app, {c->id, 0})) line(row_max.y, left + 38 * zoom); }
        else if (accept_cues(app, {parent->id, at + 1})) line(row_max.y, left);
        ImGui::EndDragDropTarget();
    }

    // Namn med typ och indrag
    ImGui::TableSetColumnIndex(2);
    if (depth > 0) ImGui::Indent(float(depth) * 38.0f * zoom);   // Indent(0) är ImGuis eget steg, inte noll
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
    const bool no_target = show::uses_target(*c) && !app.ws.find(c->target);
    if (renaming_cue == c->id) {
        static std::string typed;
        if (rename_starts) { typed = c->name; ImGui::SetKeyboardFocusHere(); }
        ImGui::SetNextItemWidth(-1);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4 * app.ui_scale, 0));
        const bool enter = input_text("##rename", typed, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleVar();
        const bool left = ImGui::IsItemDeactivated(), cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if ((enter || left) && !cancel && typed != c->name) { app.checkpoint(); c->name = typed; }
        if (enter || left) renaming_cue = 0;
        rename_starts = false;
    }
    else if (!c->armed) ImGui::TextDisabled("%s", c->name.c_str());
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
    if (depth > 0) ImGui::Unindent(float(depth) * 38.0f * zoom);

    // Mål / fil
    ImGui::TableSetColumnIndex(3);
    if (c->type == CueType::Group) {
        ImGui::TextDisabled("%s%s%s", group_mode_name(c->group_mode), c->group_mode == show::GroupMode::Slideshow && c->slide_random ? ", random order" : "", c->runs_itself() && c->playlist_loop ? ", loop" : "");
    } else if (c->type == CueType::Stop && c->stop_mode == show::StopMode::All) {
        ImGui::TextDisabled("Everything");
    } else if (show::uses_target(*c)) {
        ImGui::TextDisabled("%s", app.ws.label(c->target).c_str());
    } else if (!c->file.empty()) {
        ImGui::TextDisabled("%s", media::utf8_filename(c->file).c_str());
    } else if (c->type == CueType::Ndi) {
        ImGui::TextDisabled("%s", c->ndi_source.c_str());
    } else if (c->type == CueType::Text) {
        ImGui::TextDisabled("\"%s\"", c->text.substr(0, c->text.find('\n')).c_str());
    }

    ImGui::PushFont(font_list_mono[app.list_size]);
    ImGui::TableSetColumnIndex(4);
    if (show::is_visual(c->type)) ImGui::TextDisabled("%d", c->layer);
    if (ImGui::TableSetColumnIndex(5) && c->pre_wait > 0) ImGui::TextUnformatted(fmt_time(c->pre_wait).c_str());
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
        case CueType::Wait: len = c->wait_for_target ? -1 : c->wait_time; break;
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
    if (ImGui::TableSetColumnIndex(7) && c->post_wait != 0) ImGui::TextUnformatted(fmt_wait(c->post_wait).c_str());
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
    // En tabell per storlek, så att varje storlek har sina egna kolumnbredder.
    ImGui::PushFont(font_list[app.list_size]);
    if (ImGui::BeginTable(("cues" + std::to_string(app.list_size)).c_str(), 9, flags)) {
        const float s = app.ui_scale * LIST_ZOOM[app.list_size];
        // Kolumnerna för väntetider syns bara när någon cue i listan har en.
        bool pre = false, post = false;
        std::function<void(const std::vector<CuePtr>&)> look = [&](const std::vector<CuePtr>& list) {
            for (const auto& c : list) { pre = pre || c->pre_wait != 0; post = post || c->post_wait != 0; look(c->children); }
        };
        look(app.ws.cues());
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 18 * s);
        ImGui::TableSetupColumn("Cue", ImGuiTableColumnFlags_WidthFixed, 50 * s);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("Target / file", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_WidthFixed, 44 * s);
        ImGui::TableSetupColumn("Pre", ImGuiTableColumnFlags_WidthFixed | (pre ? 0 : ImGuiTableColumnFlags_Disabled), 56 * s);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 80 * s);
        ImGui::TableSetupColumn("Post", ImGuiTableColumnFlags_WidthFixed | (post ? 0 : ImGuiTableColumnFlags_Disabled), 56 * s);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 20 * s);
        ImGui::TableHeadersRow();
        int row = 0;
        const uint32_t list = app.ws.list()->id;
        app.rows.clear();
        for (const auto& c : app.ws.cues()) draw_cue_row(app, c, 0, row);
        // Den tomma ytan under raderna: sist i listan.
        const ImGuiWindow* inner = ImGui::GetCurrentWindow();
        const ImRect below(ImVec2(inner->InnerRect.Min.x, std::max(ImGui::GetCursorScreenPos().y, inner->InnerRect.Min.y)), inner->InnerRect.Max);
        // Listan rullar när något dras mot kanten.
        if (ImGui::GetDragDropPayload() && ImGui::IsMouseHoveringRect(inner->InnerRect.Min, inner->InnerRect.Max)) {
            const float y = ImGui::GetMousePos().y, edge = 30 * s, step = 420 * s * ImGui::GetIO().DeltaTime;
            if (y < inner->InnerRect.Min.y + edge + 20 * s) ImGui::SetScrollY(ImGui::GetScrollY() - step);
            else if (y > inner->InnerRect.Max.y - edge) ImGui::SetScrollY(ImGui::GetScrollY() + step);
        }
        ImGui::EndTable();
        // Tas emot utanför tabellen: i en smal eller dold kolumn hoppar ImGui över det.
        if (below.GetHeight() > 1 && ImGui::BeginDragDropTargetCustom(below, ImGui::GetID("below"))) {
            if (accept_cues(app, {list, int(app.ws.cues().size())}))
                ImGui::GetForegroundDrawList()->AddLine(below.Min, ImVec2(below.Max.x, below.Min.y), u32(color::standby), 2.5f * s);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::PopFont();
    if (app.ws.cues().empty()) {
        const ImVec2 avail = ImGui::GetWindowSize();
        const char* hint = app.locked() ? "" : "Drag video, audio or image files here, or drag an empty cue from the buttons above.";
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
        if (app.ws.lists.size() > 1)
            if (const CuePtr home = app.ws.home_of(c.id)) {
                // Listan som cuen hör till, till höger. Klick visar den.
                const std::string& name = home->name;
                const float x = ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(name.c_str()).x - 4 * app.ui_scale;
                ImGui::SameLine();
                ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), x));
                ImGui::TextColored(home == app.ws.list() ? color::muted : color::standby, "%s", name.c_str());
                if (ImGui::IsItemClicked()) after_list.push_back([&app, id = home->id] { app.show_list(id); });
                tooltip("The cue list this cue plays from. Click to show it.");
            }
        const double len = i->action_length();
        const double e = i->state == show::RunState::PreWait ? t - i->triggered : i->elapsed(t);
        float frac = 0;
        std::string label;
        if (i->state == show::RunState::PreWait) {
            frac = c.pre_wait > 0 ? float(e / c.pre_wait) : 0;
            label = "pre-wait " + fmt_time(std::max(0.0, c.pre_wait - e));
        } else if (len > 0) {
            frac = float(std::min(1.0, e / len));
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
        const bool can_seek = len > 0 && i->state != show::RunState::PreWait && (c.type == CueType::Audio || c.type == CueType::Video);
        const ImVec2 bar = ImGui::GetCursorPos();
        ImGui::ProgressBar(std::clamp(frac, 0.0f, 1.0f), ImVec2(-80 * app.ui_scale, 0), label.c_str());
        ImGui::PopStyleColor();
        if (can_seek) {
            // Dra i stapeln för att spola. Cuen hoppar när man släpper.
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::SetCursorPos(bar);
            ImGui::InvisibleButton("seek", ImVec2(b.x - a.x, b.y - a.y));
            const double to = std::clamp(double(ImGui::GetMousePos().x - a.x) / (b.x - a.x), 0.0, 1.0) * len;
            const bool drag = ImGui::IsItemActive();
            if (drag) {
                const float x = std::clamp(ImGui::GetMousePos().x, a.x, b.x);
                ImGui::GetWindowDrawList()->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), IM_COL32(255, 255, 255, 255), 2 * app.ui_scale);
                ImGui::SetTooltip("%s", fmt_time(to).c_str());
            } else tooltip("Drag to move in the clip. The cue jumps there when you let go.");
            if (ImGui::IsItemDeactivated()) eng.seek(i, to);
        }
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
    if (ImGui::Checkbox("Live on screens", &live)) app.set_live(live);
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
            if (const auto* s = app.outputs.sink(o, k)) ImGui::TextColored(s->running() ? color::running : color::danger, "%s%s", s->status().c_str(), sink_note(app, *s));
        ImGui::Spacing();
    }
    ImGui::EndChild();
}

// ---------- inspektören ----------

// Ett kortkommando kan ställa markören i ett fält (som i QLab: Q för namnet, E för pre-wait ...).
void focus_if(App& app, const char* field) {
    if (app.focus_field && !std::strcmp(app.focus_field, field)) { ImGui::SetKeyboardFocusHere(); app.focus_field = nullptr; }
}

void field_seconds(EditScope& e, const char* label, double& v, double max = 36000, double min = 0) {
    float f = float(v);
    label_column(label);
    ImGui::SetNextItemWidth(120);
    ImGui::PushID(label);
    focus_if(e.app, label);
    if (!std::strcmp(label, "Duration") || !std::strcmp(label, "Fade out") || !std::strcmp(label, "Wait for")) focus_if(e.app, "length");
    e.track(ImGui::DragFloat("##v", &f, 0.05f, float(min), float(max), "%.2f s"));
    ImGui::PopID();
    v = std::max(min, double(f));
}

void target_combo(App& app, EditScope& e, Cue& c) {
    label_column("Target");
    ImGui::SetNextItemWidth(280);
    if (ImGui::BeginCombo("##target", app.ws.label(c.target).c_str(), ImGuiComboFlags_HeightLarge)) {
        auto item = [&](const CuePtr& t, int depth) {
            const std::string name = std::string(size_t(depth) * 3, ' ') + type_icon(t->type) + " " + app.ws.label(t->id) + "##" + std::to_string(t->id);
            if (ImGui::Selectable(name.c_str(), c.target == t->id)) { app.checkpoint(); c.target = t->id; e.changed = true; }
        };
        std::function<void(const std::vector<CuePtr>&, int)> walk = [&](const std::vector<CuePtr>& list, int depth) {
            for (const auto& t : list) {
                if (t->id != c.id && t->type != CueType::Memo && t->type != CueType::Wait && !show::has_target(t->type)) item(t, depth);
                walk(t->children, depth + 1);
            }
        };
        for (const auto& l : app.ws.lists) { item(l, 0); walk(l->children, 1); }
        ImGui::EndCombo();
    }
    tooltip("One cue, everything in a group, or everything in a cue list");
}

// Ett värde i en fade: en ruta för om det ska ändras, och reglaget.
template <class Slider> void fade_value(EditScope& e, const char* label, bool& on, Slider slider) {
    label_column(label);
    ImGui::PushID(label);
    e.track(ImGui::Checkbox("##on", &on));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220 * e.app.ui_scale);
    ImGui::BeginDisabled(!on);
    slider();
    ImGui::EndDisabled();
    ImGui::PopID();
}

void copy_from_target(App& app, Cue& c) {
    const CuePtr t = app.ws.find(c.target);
    if (!t || !(show::is_visual(t->type) || show::has_audio(t->type))) return;
    c.target_pan = t->pan; c.target_scale = t->scale; c.target_x = t->pos_x; c.target_y = t->pos_y; c.target_rotation = t->rotation;
}

void draw_group(App& app, EditScope& e, Cue& c) {
    const float s = app.ui_scale;
    using show::GroupMode;
    label_column("GO starts");
    ImGui::SetNextItemWidth(330 * s);
    const struct { GroupMode mode; const char* name; const char* help; } modes[] = {
        {GroupMode::FirstEnter, "The first cue, and opens the group", "Standby moves to the next cue inside the group. Each GO starts one more, and after the last one standby leaves the group."},
        {GroupMode::FirstNext, "The first cue, and goes past the group", "Standby moves to the cue after the group. The other cues inside start only with auto-continue or auto-follow."},
        {GroupMode::Together, "All cues at the same time", "Every cue inside starts at once, each with its own pre-wait."},
        {GroupMode::Playlist, "A playlist, one cue after another", "The cues play in order by themselves. Pre-wait works, but Continue on the cues inside is not used."},
        {GroupMode::Random, "One cue at random", "Every cue plays once before any of them comes back. Standby moves to the cue after the group."},
        {GroupMode::Slideshow, "A slideshow of the pictures and videos", "Pictures, videos, text and NDI in the group are shown one after another, sized for the output. The Fit setting on those cues is not used, and other cues in the group are skipped."}};
    const char *name = "", *help = "";
    for (const auto& m : modes) if (m.mode == c.group_mode) { name = m.name; help = m.help; }
    if (ImGui::BeginCombo("##gmode", name)) {
        for (const auto& m : modes) if (ImGui::Selectable(m.name, m.mode == c.group_mode)) {
            app.checkpoint();
            if (m.mode == GroupMode::Slideshow && c.group_mode != m.mode) c.playlist_loop = true;     // ett bildspel går oftast runt
            c.group_mode = m.mode;
            e.changed = true;
        }
        ImGui::EndCombo();
    }
    if (c.runs_itself()) {
        const bool slides = c.group_mode == GroupMode::Slideshow;
        if (slides) {
            label_column("Order");
            int order = c.slide_random;
            ImGui::SetNextItemWidth(330 * s);
            const char* orders[] = {"As in the list", "Random, new each time around"};
            e.track(ImGui::Combo("##order", &order, orders, 2));
            c.slide_random = order == 1;
        }
        label_column("Loop");
        e.track(ImGui::Checkbox("Start again after the last cue", &c.playlist_loop));
        field_seconds(e, "Fade between", c.playlist_fade, 600);
        tooltip("The crossfade between the cues in this group. 0 = cut.");
        field_seconds(e, "Show pictures for", c.playlist_still, 36000);
        tooltip("For images, text and NDI that have no duration of their own");
        if (slides) {
            label_column("Zoom");
            float zoom = float(c.slide_zoom * 100);
            ImGui::SetNextItemWidth(120);
            e.track(ImGui::DragFloat("##zoom", &zoom, 0.2f, 0.0f, 50.0f, zoom > 0 ? "%.0f %%" : "Off"));
            c.slide_zoom = std::clamp(double(zoom) / 100, 0.0, 1.0);
            tooltip("Pictures slowly move closer or further away while they are shown. Videos stand still.");
            label_column("Size");
            int fit = int(c.slide_fit);
            ImGui::SetNextItemWidth(330 * s);
            const char* fits[] = {"Automatic: fill when little is cut off", "Always the whole picture", "Always fill the output"};
            e.track(ImGui::Combo("##slidefit", &fit, fits, 3));
            c.slide_fit = show::SlideFit(fit);
            label_column("Side by side");
            e.track(ImGui::Checkbox("Show two tall pictures together", &c.slide_pairs));
            tooltip("Two pictures that leave much of the output empty share it. In list order they must be next to each other in the list.\nOn a tall output two wide pictures are placed one above the other.");
        }
    }
    ImGui::Spacing();
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", help);
    ImGui::TextDisabled("%d cue(s) inside. Drag cues onto the group to put them inside. Fade, Stop and Wait cues can use the whole group as target.", int(c.children.size()));
    ImGui::PopTextWrapPos();
}

void draw_font(App& app, EditScope& e, Cue& c) {
    const float s = app.ui_scale;
    label_column("Font");
    const std::string prefix = show::FONT_PRESET;
    const std::string shown = c.font.empty() ? "System font" : c.font.compare(0, prefix.size(), prefix) == 0 ? c.font.substr(prefix.size()) : media::utf8_filename(c.font);
    ImGui::SetNextItemWidth(220 * s);
    if (ImGui::BeginCombo("##font", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
        auto choose = [&](const std::string& f) { app.checkpoint(); c.font = f; e.changed = true; };
        if (ImGui::Selectable("System font", c.font.empty())) choose("");
        for (const auto& f : show::font_presets())
            if (!render::font_file(prefix + f.name).empty() && ImGui::Selectable(f.name, c.font == prefix + f.name)) choose(prefix + f.name);
        ImGui::Separator();
        if (ImGui::Selectable("Choose a font file…")) {
            const auto f = open_files("Choose a font", FileFilter::Font, false);
            if (!f.empty()) choose(f[0]);
        }
        ImGui::EndCombo();
    }
    tooltip("The fonts in the list are on both Windows and Mac, so the show looks the same on both");
}

// Flera markerade cuer: det som ändrades på den visade cuen ändras på de andra också.
void apply_to_others(App& app, const Cue& before, const Cue& now) {
    std::vector<CuePtr> others;
    for (uint32_t id : app.picked) if (id != now.id) if (const CuePtr o = app.ws.find(id)) others.push_back(o);
    auto same = [](const auto& a, const auto& b) { return a == b; };
#define EACH(field) if (!same(before.field, now.field)) for (auto& o : others) o->field = now.field
    EACH(armed); EACH(pre_wait); EACH(post_wait); EACH(cont); EACH(level_db); EACH(pan); EACH(fade_in); EACH(sound_in); EACH(sound_out); EACH(output); EACH(layer); EACH(opacity);
    EACH(fit); EACH(scale); EACH(pos_x); EACH(pos_y); EACH(rotation); EACH(duration); EACH(join); EACH(crossfade_time); EACH(loops); EACH(hold_last_frame);
    EACH(second); EACH(stop_others); EACH(stop_others_time); EACH(duck); EACH(duck_db); EACH(duck_time); EACH(font); EACH(font_size); EACH(text_align);
    EACH(fade_time); EACH(curve); EACH(wait_time); EACH(group_mode); EACH(playlist_loop); EACH(playlist_fade); EACH(playlist_still);
    EACH(slide_random); EACH(slide_pairs); EACH(slide_zoom); EACH(slide_fit);
#undef EACH
    for (int k = 0; k < 4; ++k) {
        if (before.text_color[k] != now.text_color[k]) for (auto& o : others) o->text_color[k] = now.text_color[k];
        if (before.text_background[k] != now.text_background[k]) for (auto& o : others) o->text_background[k] = now.text_background[k];
    }
    for (auto& o : others) if (o->cont != show::Continue::AutoFollow) o->post_wait = std::max(0.0, o->post_wait);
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
    tooltip(app.ws.settings.crossfade && app.ws.settings.crossfade_stops
                ? "Crossfade: everything else in the same cue list fades out while this cue fades in.\nPlay together, on top or under leaves the others as they are."
            : sound ? "Crossfade: other audio cues fade out while this one fades in. The sound of videos is not changed."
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
    const bool many = app.picked.size() > 1;
    Cue before;
    if (many) {
        before = c;
        ImGui::TextColored(color::standby, "%d cues selected. Changes to settings here apply to all of them.", int(app.picked.size()));
    }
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
    if (ImGui::ColorButton("##color", c.color[0] + c.color[1] + c.color[2] > 0 ? ImVec4(c.color[0], c.color[1], c.color[2], 1) : ImVec4(0.16f, 0.17f, 0.19f, 1), ImGuiColorEditFlags_NoTooltip))
        ImGui::OpenPopup("colours");
    tooltip("Row colour");
    if (ImGui::BeginPopup("colours")) {
        float rgb[3];
        if (color_buttons(app, rgb)) { set_color(app, rgb); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    if (ImGui::BeginTabBar("tabs")) {
        // Fliken där fältet finns måste vara öppen först.
        const char* want = app.focus_field;
        const bool to_length = want && !std::strcmp(want, "length");
        const ImGuiTabItemFlags length_tab = to_length ? ImGuiTabItemFlags_SetSelected : 0;
        if (ImGui::BeginTabItem("Basics", nullptr, want && !to_length ? ImGuiTabItemFlags_SetSelected : 0)) {
            field_seconds(e, "Pre-wait", c.pre_wait);
            tooltip("Delay between GO and the action");
            const bool follow = c.cont == show::Continue::AutoFollow;
            field_seconds(e, "Post-wait", c.post_wait, 36000, follow ? -36000 : 0);
            tooltip("Auto-continue: delay after this cue starts.\nAuto-follow: delay after it ends. Below zero, for example -3, starts the next cue 3 seconds before this one ends.\nDouble-click to type.");
            if (follow) {
                ImGui::SameLine();
                if (c.post_wait < 0) ImGui::TextDisabled("next cue starts %.2f s before this one ends", -c.post_wait);
                else ImGui::TextDisabled("below zero = start the next cue before this one ends");
            }
            label_column("Continue");
            ImGui::SetNextItemWidth(200 * s);
            int cont = int(c.cont);
            e.track(ImGui::Combo("##cont", &cont, "Do not continue\0Auto-continue (start next)\0Auto-follow (when done)\0"));
            c.cont = show::Continue(cont);
            if (c.cont != show::Continue::AutoFollow) c.post_wait = std::max(0.0, c.post_wait);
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
        const bool clip = (c.type == CueType::Audio || c.type == CueType::Video) && file_exists(c.file) && info_for(c.file).duration > 0;
        if (clip && ImGui::BeginTabItem("Clip")) {
            const double duration = info_for(c.file).duration;
            bool editing = false;
            const bool moved = draw_clip(app, c, duration, 100 * s, editing);
            const auto playing = app.engine->latest(c.id);
            const double at = clip_position(c.id);
            if (playing) {
                if (ImGui::Button(playing->state == show::RunState::Paused ? "▶ Resume" : "❚❚ Pause", ImVec2(130 * s, 0))) app.engine->toggle_pause(playing);
            } else {
                if (ImGui::Button("▶ Play from here", ImVec2(130 * s, 0))) app.engine->start_from(app.ws.find(c.id), std::max(0.0, at - c.in));
                tooltip("Starts the cue at the white line, without its pre-wait");
            }
            ImGui::SameLine();
            ImGui::PushFont(font_mono);
            ImGui::Text("%s / %s", fmt_time(std::max(0.0, at)).c_str(), fmt_time(duration).c_str());
            ImGui::PopFont();
            ImGui::SameLine(0, 20 * s);
            if (ImGui::Button("Set start here")) { app.checkpoint(); c.in = std::max(0.0, at); e.changed = true; }
            ImGui::SameLine();
            if (ImGui::Button("Set end here") && at > c.in + 0.05) { app.checkpoint(); c.out = at; e.changed = true; }
            const ImVec2 row = ImGui::GetCursorPos();
            auto small = [&](int column, const char* label, double& v, double max) {
                ImGui::SetCursorPos(ImVec2(row.x + float(column) * 215 * s, row.y));
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", label);
                ImGui::SameLine(0, 6 * s);
                ImGui::SetCursorPosX(row.x + (float(column) * 215 + 100) * s);
                ImGui::SetNextItemWidth(95 * s);
                float f = float(v);
                ImGui::PushID(label);
                const bool typed = ImGui::DragFloat("##v", &f, 0.05f, 0, float(max), "%.2f s");
                e.track(typed);
                if (typed) v = std::max(0.0, double(f));
                ImGui::PopID();
            };
            small(0, "Start at", c.in, std::max(0.0, duration - 0.05));
            small(1, "End at", c.out, duration);
            tooltip("0 = end of file");
            small(2, "Sound fade in", c.type == CueType::Audio ? c.fade_in : c.sound_in, 600);
            small(3, "Sound fade out", c.sound_out, 600);
            tooltip(c.loops == 0 ? "The cue loops forever, so it has no end to fade out at" : "Fades out the sound at the end of the cue");
            if (moved) e.changed = true;
            if (e.changed && !editing) app.engine->prepare_around_playhead();
            ImGui::EndTabItem();
        }
        if (media && ImGui::BeginTabItem("Media")) {
            label_column("File");
            const bool ok = file_exists(c.file);
            ImGui::TextColored(ok ? ImVec4(1, 1, 1, 1) : color::danger, "%s", c.file.empty() ? "(no file)" : c.file.c_str());
            ImGui::SameLine();
            if (ImGui::Button(c.file.empty() ? "Choose…" : "Replace…")) {
                after_list.push_back([&app, id = c.id] { choose_file(app, id); });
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
            const bool own_sound = c.type == CueType::Video;     // filmens ljud tonar för sig, bilden har sin egen intoning under Picture
            field_seconds(e, own_sound ? "Sound fade in" : "Fade in", own_sound ? c.sound_in : c.fade_in, 600);
            if (c.type == CueType::Video || c.type == CueType::Audio) field_seconds(e, "Sound fade out", c.sound_out, 600);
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
            field_seconds(e, "Fade in", c.fade_in, 600);
            if (show::has_audio(c.type)) tooltip("Picture and sound. Only the sound: see Clip or Level.");
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Text && ImGui::BeginTabItem("Text")) {
            e.track(input_text("##text", c.text, ImGuiInputTextFlags_Multiline, ImVec2(-1, 80 * s)));
            draw_font(app, e, c);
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
            fade_value(e, "Level", c.fade_level, [&] {
                float db = float(c.target_level_db);
                e.track(ImGui::SliderFloat("##v", &db, -60.0f, 12.0f, db <= -60 ? "Silent" : "%.1f dB"));
                c.target_level_db = db;
            });
            fade_value(e, "Opacity", c.fade_opacity, [&] {
                float op = float(c.target_opacity);
                e.track(ImGui::SliderFloat("##v", &op, 0.0f, 1.0f, "%.2f"));
                c.target_opacity = op;
            });
            label_column("Advanced");
            bool advanced = c.fade_advanced;
            if (ImGui::Checkbox("Fade scale, position, rotation and pan too", &advanced)) {
                app.checkpoint();
                // En ny fade tonar ut och stoppar. Den som vill flytta en bild vill inte det, om inget annat redan är valt.
                if (advanced && c.fade_level && c.fade_opacity && c.target_level_db <= -60 && c.target_opacity <= 0 && c.stop_when_done) c.fade_level = c.fade_opacity = c.stop_when_done = false;
                if (advanced && !c.fade_pan && !c.fade_scale && !c.fade_position && !c.fade_rotation) copy_from_target(app, c);
                c.fade_advanced = advanced;
                e.changed = true;
            }
            if (c.fade_advanced) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Copy from the target")) { app.checkpoint(); copy_from_target(app, c); }
                tooltip("Fills in the values the target cue has now, so that you can change them from there");
                fade_value(e, "Scale", c.fade_scale, [&] {
                    float v = float(c.target_scale * 100);
                    e.track(ImGui::DragFloat("##v", &v, 0.5f, 0.0f, 1000.0f, "%.1f %%"));
                    c.target_scale = v / 100.0;
                });
                fade_value(e, "Position", c.fade_position, [&] {
                    float v[2] = {float(c.target_x), float(c.target_y)};
                    e.track(ImGui::DragFloat2("##v", v, 1.0f, -20000, 20000, "%.0f px"));
                    c.target_x = v[0];
                    c.target_y = v[1];
                });
                fade_value(e, "Rotation", c.fade_rotation, [&] {
                    float v = float(c.target_rotation);
                    e.track(ImGui::DragFloat("##v", &v, 0.5f, -3600, 3600, "%.1f°"));
                    c.target_rotation = v;
                });
                fade_value(e, "Pan", c.fade_pan, [&] {
                    float v = float(c.target_pan);
                    e.track(ImGui::SliderFloat("##v", &v, -1.0f, 1.0f, v == 0 ? "Centre" : "%.2f"));
                    c.target_pan = v;
                });
            }
            label_column("When done");
            e.track(ImGui::Checkbox("Stop the target", &c.stop_when_done));
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Stop && ImGui::BeginTabItem("Stop", nullptr, length_tab)) {
            label_column("Stop");
            int mode = int(c.stop_mode);
            ImGui::SetNextItemWidth(200 * s);
            e.track(ImGui::Combo("##mode", &mode, "The target\0Everything\0"));
            c.stop_mode = show::StopMode(mode);
            if (c.stop_mode == show::StopMode::Target) target_combo(app, e, c);
            field_seconds(e, "Fade out", c.fade_time, 600);
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Wait && ImGui::BeginTabItem("Wait", nullptr, length_tab)) {
            label_column("Wait");
            int until = c.wait_for_target ? 1 : 0;
            ImGui::SetNextItemWidth(280 * s);
            e.track(ImGui::Combo("##until", &until, "For a time\0Until a cue, group or list has ended\0"));
            c.wait_for_target = until == 1;
            if (c.wait_for_target) target_combo(app, e, c);
            else field_seconds(e, "Wait for", c.wait_time);
            ImGui::TextDisabled("Use with auto-follow to time the next cue.");
            ImGui::EndTabItem();
        }
        if (c.type == CueType::Group && ImGui::BeginTabItem("Group")) {
            draw_group(app, e, c);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    // Fliken öppnas först i nästa bildruta. Finns fältet inte alls ska kommandot inte ligga kvar.
    static int waited = 0;
    waited = app.focus_field ? waited + 1 : 0;
    if (waited > 3) app.focus_field = nullptr;
    if (many) apply_to_others(app, before, c);
    if (e.changed) app.update_title();
    ImGui::EndChild();
}

// ---------- fönster: utgångar, inställningar, om ----------

void sink_status(App& app, size_t o, render::Outputs::Kind k) {
    if (const auto* s = app.outputs.sink(o, k)) ImGui::TextColored(s->running() ? color::running : color::danger, "%s%s", s->status().c_str(), sink_note(app, *s));
    else if (k == render::Outputs::DECKLINK) ImGui::TextDisabled("Starting…");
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
            ImGui::BeginDisabled(app.locked());
            label_column("Name");
            ImGui::SetNextItemWidth(220);
            e.track(input_text("##name", out.name));
            ImGui::EndDisabled();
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
                        if (d.index != 0 && !app.sync.following()) { out.width = d.w; out.height = d.h; }
                    }
                }
                ImGui::EndCombo();
            }
            if (!out.stage && out.display >= 0 && out.display < int(disp.size())) {
                static std::map<int, std::string> card;      // slås upp ibland, inte varje bildruta
                static double looked = -100;
                if (ImGui::GetTime() - looked > 2) { looked = ImGui::GetTime(); card.clear(); for (const auto& d : disp) card[d.index] = render::card_of_screen(d.x, d.y, d.w, d.h); }
                if (const std::string& on = card[out.display]; render::other_card(app.gl_renderer, on)) {
                    label_column("");
                    ImGui::PushStyleColor(ImGuiCol_Text, color::standby);
                    ImGui::TextWrapped("This screen is connected to %s, but WL Cue uses %s. Heavy videos play better on a screen connected to the same card.", on.c_str(), app.gl_renderer.substr(0, app.gl_renderer.find('/')).c_str());
                    ImGui::PopStyleColor();
                }
            }
            label_column("Resolution");
            int res[2] = {out.width, out.height};
            ImGui::SetNextItemWidth(220);
            ImGui::BeginDisabled(app.locked());
            e.track(ImGui::InputInt2("##res", res));
            ImGui::EndDisabled();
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
                if (!app.locked() && ImGui::SmallButton("Remove")) {
                    app.checkpoint();
                    show::remove_output(app.ws, o);
                    ImGui::PopID();
                    break;
                }
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (app.sync.following()) ImGui::TextDisabled("Screen, window, delay, NDI and DeckLink are set for this computer. The rest comes from the main computer.");
        ImGui::BeginDisabled(app.locked());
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
        ImGui::EndDisabled();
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
    double seconds = 0, bytes = 0, original = 0, before = 0;      // before: det som redan står i kön
    bool all_known = true, unknown = false;
    for (const auto& i : items) {
        if (i.state == State::Asking) {
            ++asking;
            unknown = unknown || i.unknown;
            all_known = all_known && i.seconds >= 0;
            seconds += std::max(0.0, i.seconds);
            bytes += std::max(0.0, i.bytes);
            original += i.original_bytes;
        } else if (i.state == State::Queued || i.state == State::Running) { ++waiting; before += std::max(0.0, i.seconds); }
        else ++finished;
    }
    const float s = app.ui_scale;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760 * s, 0));
    if (ImGui::Begin("Convert to WLC1", &app.convert_window, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (asking) {
            ImGui::Text("Convert %s to WLC1?", asking == 1 ? "this video" : (std::to_string(asking) + " videos").c_str());
            ImGui::TextDisabled("WLC1 is decoded on the graphics card, so it plays with less load on the computer.");
            ImGui::TextDisabled("The new file is saved next to the original, and the original is kept.");
            ImGui::Spacing();
        }
        const float line = ImGui::GetFrameHeightWithSpacing();
        const float h = std::min(float(items.size()) + 1.2f, 9.0f) * line;
        if (ImGui::BeginTable("files", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH, ImVec2(0, h))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 210 * s);
            ImGui::TableSetupColumn("Original size", ImGuiTableColumnFlags_WidthFixed, 95 * s);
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
                if (i.original_bytes > 0) ImGui::TextUnformatted(file_size(i.original_bytes).c_str());
                ImGui::TableSetColumnIndex(3);
                if (i.bytes > 0 && i.state != State::Failed && i.state != State::Canceled) ImGui::TextUnformatted(file_size(i.bytes).c_str());
                ImGui::TableSetColumnIndex(4);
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
                ImGui::Text("Total: %s, from %s to about %s", about_time(seconds).c_str(), file_size(original).c_str(), file_size(bytes).c_str());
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
        label_column("");
        e.track(ImGui::Checkbox("Also fade out everything else in the same cue list", &app.ws.settings.crossfade_stops));
        tooltip("Other layers and audio too. Cues in other lists go on, and so do cues started by the same GO.\nA cue set to Play on top, Play under or Play together leaves the others as they are.");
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
        static const auto all_cards = render::cards();
        if (all_cards.size() > 1) {
            static const render::CardChoice at_start = render::card_choice();
            static render::CardChoice choice = at_start;
            const char* const names[2] = {"The fastest card (recommended)", "The power saving card"};
            label_column("Graphics card");
            ImGui::SetNextItemWidth(300);
            int pick = int(choice);
            if (ImGui::Combo("##card", &pick, names, 2)) {
                if (render::choose_card(render::CardChoice(pick))) choice = render::CardChoice(pick);
                else app.set_status("Windows did not save the choice of graphics card");
            }
            std::string list;
            for (const auto& c : all_cards) list += (list.empty() ? "" : "\n") + c;
            tooltip(("Only for this computer. Cards:\n" + list).c_str());
            if (choice != at_start) ImGui::TextColored(color::standby, "Restart WL Cue to change the graphics card.");
        }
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
        ImGui::BulletText("N, Q, O  Edit number, name, notes. Double-click a name to edit it in the list");
        ImGui::BulletText("E, D, W  Edit pre-wait, duration, post-wait");
        ImGui::BulletText("C  Change how the cue continues");
        ImGui::BulletText("Up / Down  Move standby");
        ImGui::BulletText("%s", keys("Ctrl+Up / Ctrl+Down  Move the selected cue"));
        ImGui::BulletText("%s", keys("Ctrl+Left / Ctrl+Right  Previous / next cue list"));
        ImGui::BulletText("%s", keys("Shift or Ctrl+click  Select more cues, Ctrl+A  all"));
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
            const auto& cap = app.capacity.result;
            if (cap.known) {
                if (cap.count_clean() < 1) std::snprintf(buf, sizeof buf, "4K50: too slow");
                else std::snprintf(buf, sizeof buf, "4K50: about %s", cap.text().c_str());
            } else std::snprintf(buf, sizeof buf, "%s", app.capacity.busy() ? "4K50: measuring..." : "4K50: not measured yet");
            perf_row("WLC1", buf);
            if (cap.known && ImGui::IsItemHovered())
                ImGui::SetTooltip("An estimate for 10 bit 4:2:2 in Standard quality.\nThe low number is for grainy pictures (%.0f MB/s for each video), the high one for clean pictures.\n"
                                  "The %s sets the limit. The disk reads %.0f MB/s (%s).\n"
                                  "Measured when nothing is playing. Sound, NDI and other programs can lower the number.",
                                  cap.film_mb, cap.limit(), cap.disk_mb, cap.volume.c_str());
            if (cap.known && !app.capacity.busy()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Again")) app.capacity.again();
                tooltip("Measure again. Takes a few seconds, and stops if you start a cue.");
            }
            if (cap.known && !cap.remote.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, color::standby);
                perf_row("", (cap.remote + " is on").c_str());
                ImGui::PopStyleColor();
                tooltip("Someone is connected to this computer. That takes power from heavy videos. Disconnect before the show.");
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
        const std::string lists = app.ws.lists.size() > 1 ? " in " + std::to_string(app.ws.lists.size()) + " lists" : "";
        const std::string picked = app.picked.size() > 1 ? "  ·  " + std::to_string(app.picked.size()) + " selected" : "";
        ImGui::TextDisabled("%d cues%s  ·  %d output(s)%s", n, lists.c_str(), int(app.ws.outputs.size()), picked.c_str());
    }
    draw_computers_status(app);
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
    if (what != App::AfterDiscard::Quit && app.sync.config().role == netsync::Role::Follower) { app.set_status("Shows are opened on the main computer"); return; }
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

void step_list(App& app, int by) {
    const auto& all = app.ws.lists;
    const int n = int(all.size()), at = int(std::find(all.begin(), all.end(), app.ws.list()) - all.begin());
    app.show_list(all[size_t((at + by + n) % n)]->id);
}

void draw_menu(App& app) {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        const bool own = app.sync.config().role != netsync::Role::Follower;     // en extra dator arbetar i huvuddatorns visning
        ImGui::BeginDisabled(!own);
        if (ImGui::MenuItem("New", keys("Ctrl+N"))) request_discard(app, App::AfterDiscard::New);
        if (ImGui::MenuItem("Open…", keys("Ctrl+O"))) request_discard(app, App::AfterDiscard::Open);
        if (ImGui::MenuItem("Save", keys("Ctrl+S"))) app.save_workspace(false);
        if (ImGui::MenuItem("Save as…", keys("Ctrl+Shift+S"))) app.save_workspace(true);
        ImGui::EndDisabled();
        ImGui::BeginDisabled(app.locked());
        ImGui::Separator();
        if (ImGui::MenuItem("Add media files…", keys("Ctrl+I"))) app.add_files(open_files("Add media", FileFilter::Media, true));
        ImGui::EndDisabled();
        ImGui::Separator();
        if (ImGui::MenuItem("Quit")) app.quit_requested = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit", !app.locked())) {
        if (ImGui::MenuItem("Undo", keys("Ctrl+Z"), false, !app.undo.empty())) app.do_undo();
        if (ImGui::MenuItem("Redo", keys("Ctrl+Y"), false, !app.redo.empty())) app.do_redo();
        ImGui::Separator();
        const bool sel = app.ws.find(app.selected) != nullptr;
        if (ImGui::MenuItem("Copy", keys("Ctrl+C"), false, sel)) app.copy_selected();
        if (ImGui::MenuItem("Paste", keys("Ctrl+V"), false, can_paste())) app.paste();
        if (ImGui::MenuItem("Duplicate", keys("Ctrl+D"), false, sel)) app.duplicate_selected();
        if (ImGui::MenuItem("Put in a group", keys("Ctrl+G"), false, sel)) app.group_selected();
        if (ImGui::MenuItem("Move up", keys("Ctrl+Up"), false, sel)) app.move_selected(-1);
        if (ImGui::MenuItem("Move down", keys("Ctrl+Down"), false, sel)) app.move_selected(1);
        if (ImGui::MenuItem("Delete", "Del", false, sel)) app.delete_selected();
        if (ImGui::MenuItem("Select all", keys("Ctrl+A"))) app.select_all();
        ImGui::Separator();
        if (ImGui::MenuItem("Renumber all cues")) {
            app.checkpoint();
            int n = 1;
            app.ws.for_each([&](const CuePtr& c, int) { if (c->type != CueType::Memo) c->number = std::to_string(n++); });
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Cue", !app.locked())) {
        for (const auto& it : NEW_CUES)
            if (ImGui::MenuItem((std::string(type_icon(it.t)) + "  " + it.name).c_str(), keys(it.key))) app.add_cue(it.t);
        ImGui::Separator();
        if (ImGui::MenuItem("New cue list")) app.add_list();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Show")) {
        ImGui::BeginDisabled(app.locked());
        if (ImGui::MenuItem("GO", "Space")) app.engine->go();
        if (ImGui::MenuItem("Stop all", "Esc")) app.panic();
        if (ImGui::MenuItem("Pause all", "P")) app.engine->pause_all();
        if (ImGui::MenuItem("Resume all")) app.engine->resume_all();
        ImGui::Separator();
        const bool sel = app.ws.find(app.selected) != nullptr;
        if (ImGui::MenuItem("Start selected cue", "V", false, sel)) app.start_selected();
        if (ImGui::MenuItem("Stop selected cue", "S", false, sel)) app.stop_selected();
        if (ImGui::MenuItem("Pause selected cue", "Shift+P", false, sel)) app.pause_selected();
        ImGui::Separator();
        if (ImGui::MenuItem("Crossfade to the next cue", nullptr, app.ws.settings.crossfade)) {
            app.checkpoint();
            app.ws.settings.crossfade = !app.ws.settings.crossfade;
            if (app.ws.settings.crossfade) app.ws.settings.crossfade_stops = true;
        }
        tooltip("Everything else in the same cue list fades out while the next cue fades in. More choices in Window > Settings.");
        ImGui::Separator();
        if (ImGui::MenuItem("Previous cue list", keys("Ctrl+Left"), false, app.ws.lists.size() > 1)) step_list(app, -1);
        if (ImGui::MenuItem("Next cue list", keys("Ctrl+Right"), false, app.ws.lists.size() > 1)) step_list(app, 1);
        ImGui::EndDisabled();
        ImGui::Separator();
        bool live = app.outputs.live();
        if (ImGui::MenuItem("Outputs live on screens", keys("Ctrl+L"), &live)) app.set_live(live);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Window")) {
        ImGui::MenuItem("Outputs…", nullptr, &app.outputs_window);
        ImGui::MenuItem("Mapping…", nullptr, &app.mapping_window, !app.locked());
        ImGui::MenuItem("Settings…", nullptr, &app.settings_window);
        ImGui::MenuItem("Computers…", nullptr, &app.sync_window);
        tooltip("Play the same show on several computers in sync");
        if (ImGui::MenuItem("Conversions…", nullptr, app.convert_window, !app.converter.items().empty())) app.convert_window = true;
        if (ImGui::BeginMenu("Cue list size")) {
            const char* names[LIST_SIZES] = {"Small", "Normal", "Large", "Extra large"};
            for (int k = 0; k < LIST_SIZES; ++k) if (ImGui::MenuItem(names[k], nullptr, app.list_size == k)) app.set_list_size(k);
            ImGui::EndMenu();
        }
        ImGui::MenuItem("Performance", keys("Ctrl+Shift+P"), &app.perf_open);
        ImGui::Separator();
        if (ImGui::MenuItem("Show log")) crashlog::show();
        tooltip("A text file with what has happened, for finding out why something went wrong");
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
    if (pressed(ImGuiKey_Escape)) {
        // En öppen meny eller fråga stängs först. Nästa Esc stoppar.
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) { ImGui::ClosePopupToLevel(0, true); app.after_discard = App::AfterDiscard::None; return; }
        app.panic();
    }
    if (app.confirm_discard || ImGui::GetTopMostPopupModal()) return;
    if (app.locked()) {
        if (ctrl && pressed(ImGuiKey_L)) app.set_live(!app.outputs.live());
        if (ctrl && shift && pressed(ImGuiKey_P)) app.perf_open = !app.perf_open;
        return;
    }
    if (const CuePtr c = app.ws.find(app.selected); c && !ctrl && !io.KeyAlt) {
        if (pressed(ImGuiKey_S)) app.stop_selected();
        if (pressed(ImGuiKey_V)) app.start_selected();
        if (shift && pressed(ImGuiKey_P)) app.pause_selected();
        if (pressed(ImGuiKey_N)) app.focus_field = "number";
        if (pressed(ImGuiKey_Q)) app.focus_field = "name";
        if (pressed(ImGuiKey_O)) app.focus_field = "notes";
        if (pressed(ImGuiKey_E)) app.focus_field = "Pre-wait";
        if (pressed(ImGuiKey_W)) app.focus_field = "Post-wait";
        if (pressed(ImGuiKey_D) && (c->type == CueType::Fade || c->type == CueType::Stop || c->type == CueType::Wait ||
                                    (show::is_visual(c->type) && c->type != CueType::Video))) app.focus_field = "length";
        if (pressed(ImGuiKey_C)) {
            app.checkpoint();
            const auto cont = show::Continue((int(c->cont) + 1) % 3);
            for (uint32_t id : app.picked) if (const CuePtr x = app.ws.find(id)) { x->cont = cont; if (cont != show::Continue::AutoFollow) x->post_wait = std::max(0.0, x->post_wait); }
        }
    }
    if (!ctrl && pressed(ImGuiKey_Home) && !app.ws.cues().empty()) { app.engine->set_playhead(app.ws.cues().front()->id); app.select(app.engine->playhead); }
    if (!ctrl && pressed(ImGuiKey_End) && !app.ws.cues().empty()) { app.engine->set_playhead(app.ws.cues().back()->id); app.select(app.engine->playhead); }
    if (!ctrl && !shift && pressed(ImGuiKey_P)) {
        bool any_running = false;
        for (const auto& i : app.engine->instances()) any_running = any_running || i->state == show::RunState::Running;
        if (any_running) app.engine->pause_all(); else app.engine->resume_all();
    }
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_UpArrow)) { app.engine->move_playhead(-1); app.select(app.engine->playhead); }
    if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { app.engine->move_playhead(1); app.select(app.engine->playhead); }
    if (ctrl && app.ws.lists.size() > 1 && pressed(ImGuiKey_LeftArrow)) step_list(app, -1);
    if (ctrl && app.ws.lists.size() > 1 && pressed(ImGuiKey_RightArrow)) step_list(app, 1);
    if (ctrl && pressed(ImGuiKey_A)) app.select_all();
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
        if (pressed(ImGuiKey_C)) app.copy_selected();
        if (pressed(ImGuiKey_V)) app.paste();
        if (pressed(ImGuiKey_D)) app.duplicate_selected();
        if (pressed(ImGuiKey_G)) app.group_selected();
        if (pressed(ImGuiKey_I)) app.add_files(open_files("Add media", FileFilter::Media, true));
        if (pressed(ImGuiKey_L)) app.set_live(!app.outputs.live());
        if (shift && pressed(ImGuiKey_P)) app.perf_open = !app.perf_open;
        const CueType keys[] = {CueType::Video, CueType::Audio, CueType::Image, CueType::Text, CueType::Fade,
                                CueType::Stop, CueType::Group, CueType::Wait, CueType::Memo};
        for (int k = 0; k < 9; ++k) if (pressed(ImGuiKey(ImGuiKey_1 + k))) app.add_cue(keys[k]);
        if (pressed(ImGuiKey_0)) app.add_cue(CueType::Ndi);
    }
}

// Stängdes programmet oväntat förra gången? En liten ruta i hörnet, som aldrig tar tangentbordet: mellanslag ska vara GO.
void draw_last_time(App& app) {
    if (crashlog::last_time().empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float s = app.ui_scale;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12 * s, vp->WorkPos.y + vp->WorkSize.y - 44 * s), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(380 * s, 0));
    if (ImGui::Begin("WL Cue closed unexpectedly last time", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::TextWrapped("%s", crashlog::last_time().c_str());
        ImGui::Spacing();
        bool close = false;
        if (ImGui::Button("Show log", ImVec2(110 * s, 0))) { crashlog::show(); close = true; }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(110 * s, 0))) close = true;
        if (close) crashlog::dismiss();
    }
    ImGui::End();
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
    ImGui::BeginDisabled(app.locked());
    draw_header(app);
    draw_quick_row(app);
    ImGui::EndDisabled();

    const float s = app.ui_scale;
    const float status_h = 30 * s;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float right_w = std::clamp(avail.x * 0.28f, 260 * s, 480 * s);
    const float inspector_h = std::clamp(avail.y * 0.36f, 200 * s, 360 * s);
    const float main_h = avail.y - status_h - ImGui::GetStyle().ItemSpacing.y;
    const float left_w = avail.x - right_w - ImGui::GetStyle().ItemSpacing.x;

    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    ImGui::BeginDisabled(app.locked());
    draw_list_tabs(app, left_w - 4 * 30 * s - 6 * s);
    ImGui::SameLine(0, 6 * s);
    draw_list_sizes(app);
    ImGui::PopStyleVar();
    draw_cue_list(app, ImVec2(left_w, main_h - inspector_h - 30 * s - ImGui::GetStyle().ItemSpacing.y));
    draw_inspector(app, ImVec2(left_w, inspector_h));
    ImGui::EndDisabled();
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    const float previews_h = main_h * 0.52f;
    draw_previews(app, ImVec2(right_w, previews_h));
    ImGui::BeginDisabled(app.locked());
    draw_active(app, ImVec2(right_w, main_h - previews_h - ImGui::GetStyle().ItemSpacing.y));
    ImGui::EndDisabled();
    ImGui::EndGroup();
    draw_status_bar(app, status_h);
    if (const ImGuiPayload* p = ImGui::GetDragDropPayload(); p && p->IsDataType("WLCUE_CUE") && !dragged.empty()) {
        if (dragged.size() > 1) ImGui::SetTooltip("%d cues", int(dragged.size()));
        else ImGui::SetTooltip("%s", app.ws.label(dragged[0]).c_str());
    }
    // Ändringar i listan, nu när inget längre går igenom den.
    const auto todo = std::exchange(after_list, {});
    for (const auto& f : todo) f();
    const ImVec2 corner(vp->WorkPos.x + vp->WorkSize.x - 8 * s, vp->WorkPos.y + vp->WorkSize.y - status_h - 10 * s);
    ImGui::End();

    draw_outputs_window(app);
    if (!app.locked()) draw_mapping_window(app);
    draw_settings_window(app);
    draw_computers_window(app);
    draw_convert_window(app);
    draw_convert_quit(app);
    draw_about(app);
    draw_perf(app, corner);
    draw_last_time(app);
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
