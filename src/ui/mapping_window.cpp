// Mappningsfönstret: den virtuella utgången till vänster, skärmen som det valda området hamnar på till höger.
#include "ui/mapping_window.h"
#include "render/gl_api.h"
#include "show/mapping.h"
#include "ui/theme.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>

using show::Output;
using show::Region;

namespace ui {

namespace {

ImU32 region_color(size_t i, float a) {
    static const ImVec4 c[] = {{0.20f, 0.80f, 0.75f, 1}, {0.98f, 0.70f, 0.20f, 1}, {0.45f, 0.65f, 1.0f, 1}, {0.95f, 0.45f, 0.65f, 1}, {0.55f, 0.85f, 0.35f, 1}, {0.75f, 0.55f, 1.0f, 1}};
    ImVec4 v = c[i % 6];
    v.w = a;
    return ImGui::ColorConvertFloat4ToU32(v);
}

void track(App& app, bool changed) {
    if (ImGui::IsItemActivated()) app.begin_edit();
    if (changed && app.undo_pending.empty()) app.checkpoint();
    if (ImGui::IsItemDeactivatedAfterEdit() || ImGui::IsItemDeactivated()) app.end_edit();
}

void label(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(110.0f * ImGui::GetFontSize() / 15.0f);
}

void tip(const char* text) { if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", text); }

// En bildyta i fönstret, med omräkning mellan bildpunkter i bilden och på skärmen.
struct View {
    ImVec2 at, size;
    float scale = 1;
    ImVec2 to(double x, double y) const { return {at.x + float(x) * scale, at.y + float(y) * scale}; }
};

// Bilden med lite luft runt om, så att det som ligger utanför kanten också går att ta tag i.
View begin_view(const char* id, GLuint tex, int w, int h, ImVec2 area) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float pad = 14 * ImGui::GetFontSize() / 15.0f;
    View v;
    v.scale = std::max(0.001f, std::min((area.x - 2 * pad) / float(w), (area.y - 2 * pad) / float(h)));
    v.size = {float(w) * v.scale, float(h) * v.scale};
    v.at = {std::floor(p.x + (area.x - v.size.x) / 2), std::floor(p.y + (area.y - v.size.y) / 2)};
    ImGui::InvisibleButton(id, area);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p, {p.x + area.x, p.y + area.y}, true);
    dl->AddRectFilled(p, {p.x + area.x, p.y + area.y}, IM_COL32(16, 17, 20, 255), 4);
    dl->AddRectFilled(v.at, {v.at.x + v.size.x, v.at.y + v.size.y}, IM_COL32(0, 0, 0, 255));
    if (tex) {
        dl->AddCallback([](const ImDrawList*, const ImDrawCmd*) { glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }, nullptr);
        dl->AddImage(ImTextureID(intptr_t(tex)), v.at, {v.at.x + v.size.x, v.at.y + v.size.y}, {0, 1}, {1, 0});
        dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }
    dl->AddRect(v.at, {v.at.x + v.size.x, v.at.y + v.size.y}, IM_COL32(110, 116, 126, 255));
    return v;
}
void end_view() { ImGui::GetWindowDrawList()->PopClipRect(); }

bool near_point(ImVec2 a, ImVec2 b, float r) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) <= r * r; }

double snap(double v, const std::vector<double>& to, double reach) {
    double best = v, d = reach;
    for (double t : to) if (std::abs(t - v) < d) { d = std::abs(t - v); best = t; }
    return best;
}

bool inside(const ImVec2 q[4], ImVec2 p) {
    bool in = false;
    for (int i = 0, j = 3; i < 4; j = i++)
        if ((q[i].y > p.y) != (q[j].y > p.y) && p.x < (q[j].x - q[i].x) * (p.y - q[i].y) / (q[j].y - q[i].y) + q[i].x) in = !in;
    return in;
}

struct Drag { int handle = -1; Region from; ImVec2 mouse; };   // handle 0..3 = hörn, 4 = hela området

void draw_canvas(App& app, size_t stage, int& selected, ImVec2 area) {
    Output& s = app.ws.outputs[stage];
    static Drag drag;
    const View v = begin_view("##canvas", app.outputs.preview(stage), s.width, s.height, area);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 m = ImGui::GetIO().MousePos;
    const float reach = 9 * app.ui_scale;
    auto corner = [&](const Region& r, int i) { return v.to(r.x + (i == 1 || i == 2 ? r.w : 0), r.y + (i >= 2 ? r.h : 0)); };
    if (ImGui::IsItemActivated()) {
        drag.handle = -1;
        if (selected >= 0) for (int i = 0; i < 4; ++i) if (near_point(m, corner(s.regions[size_t(selected)], i), reach)) drag.handle = i;
        if (drag.handle < 0) {
            // Det valda området först, så att ett område under ett annat går att flytta. Annars det översta.
            auto hit = [&](int i) { const ImVec2 a = corner(s.regions[size_t(i)], 0), b = corner(s.regions[size_t(i)], 2); return m.x >= a.x && m.x < b.x && m.y >= a.y && m.y < b.y; };
            int found = selected >= 0 && hit(selected) ? selected : -1;
            for (int i = int(s.regions.size()) - 1; i >= 0 && found < 0; --i) if (hit(i)) found = i;
            selected = found;
            if (found >= 0) drag.handle = 4;
        }
        if (drag.handle >= 0) { drag.from = s.regions[size_t(selected)]; drag.mouse = m; app.begin_edit(); }
    }
    if (ImGui::IsItemActive() && drag.handle >= 0 && selected >= 0 && ImGui::IsMouseDragging(0, 3)) {
        Region& r = s.regions[size_t(selected)];
        const double dx = (m.x - drag.mouse.x) / v.scale, dy = (m.y - drag.mouse.y) / v.scale;
        std::vector<double> xs{0, double(s.width)}, ys{0, double(s.height)};
        for (size_t i = 0; i < s.regions.size(); ++i) {
            if (int(i) == selected) continue;
            const Region& o = s.regions[i];
            xs.push_back(o.x); xs.push_back(o.x + o.w);
            ys.push_back(o.y); ys.push_back(o.y + o.h);
        }
        const double d = ImGui::GetIO().KeyAlt ? 0 : reach / v.scale;
        const Region& f = drag.from;
        if (drag.handle == 4) {
            double x = f.x + dx, y = f.y + dy;
            const double sx = snap(x, xs, d), ex = snap(x + f.w, xs, d) - f.w, sy = snap(y, ys, d), ey = snap(y + f.h, ys, d) - f.h;
            x = sx != x ? sx : ex;
            y = sy != y ? sy : ey;
            r.x = int(std::lround(x));
            r.y = int(std::lround(y));
        } else {
            double x0 = f.x, y0 = f.y, x1 = f.x + f.w, y1 = f.y + f.h;
            double& x = drag.handle == 1 || drag.handle == 2 ? x1 : x0;
            double& y = drag.handle >= 2 ? y1 : y0;
            x = snap(x + dx, xs, d);
            y = snap(y + dy, ys, d);
            if (x1 - x0 >= 16 && y1 - y0 >= 16) {
                r.x = int(std::lround(x0)); r.y = int(std::lround(y0));
                r.w = int(std::lround(x1)) - r.x; r.h = int(std::lround(y1)) - r.y;
            }
        }
    }
    if (ImGui::IsItemDeactivated()) { app.end_edit(); drag.handle = -1; }
    for (size_t i = 0; i < s.regions.size(); ++i) {
        const Region& r = s.regions[i];
        const bool sel = int(i) == selected;
        const ImVec2 a = corner(r, 0), b = corner(r, 2);
        dl->AddRectFilled(a, b, region_color(i, sel ? 0.18f : 0.08f));
        dl->AddRect(a, b, region_color(i, r.enabled ? 1.0f : 0.4f), 0, 0, sel ? 3.0f : 1.5f);
        std::string name = r.output < int(app.ws.outputs.size()) ? app.ws.outputs[size_t(r.output)].name : "?";
        if (r.output < int(app.ws.outputs.size()) && app.ws.outputs[size_t(r.output)].delay_ms > 0)
            name += "  +" + std::to_string(int(std::lround(app.ws.outputs[size_t(r.output)].delay_ms))) + " ms";
        const ImVec2 t = ImGui::CalcTextSize(name.c_str());
        dl->AddRectFilled({a.x + 3, a.y + 3}, {a.x + t.x + 11, a.y + t.y + 7}, IM_COL32(0, 0, 0, 190), 3);
        dl->AddText({a.x + 7, a.y + 5}, region_color(i, 1), name.c_str());
        if (sel) for (int k = 0; k < 4; ++k) dl->AddRectFilled({corner(r, k).x - 5, corner(r, k).y - 5}, {corner(r, k).x + 5, corner(r, k).y + 5}, region_color(i, 1));
    }
    end_view();
}

void draw_screen(App& app, size_t stage, int selected, ImVec2 area) {
    Output& s = app.ws.outputs[stage];
    Region& r = s.regions[size_t(selected)];
    const Output& screen = app.ws.outputs[size_t(r.output)];
    static Drag drag;
    const View v = begin_view("##screen", app.outputs.preview(size_t(r.output)), screen.width, screen.height, area);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 m = ImGui::GetIO().MousePos;
    const float reach = 10 * app.ui_scale;
    auto points = [&](ImVec2 q[4]) { for (int i = 0; i < 4; ++i) q[i] = v.to(r.corner[i][0] * screen.width, r.corner[i][1] * screen.height); };
    ImVec2 q[4];
    points(q);
    if (ImGui::IsItemActivated()) {
        drag.handle = -1;
        for (int i = 0; i < 4; ++i) if (near_point(m, q[i], reach)) drag.handle = i;
        if (drag.handle < 0 && inside(q, m)) drag.handle = 4;
        if (drag.handle >= 0) { drag.from = r; drag.mouse = m; app.begin_edit(); }
    }
    if (ImGui::IsItemActive() && drag.handle >= 0 && ImGui::IsMouseDragging(0, 3)) {
        const double dx = (m.x - drag.mouse.x) / v.size.x, dy = (m.y - drag.mouse.y) / v.size.y;
        const bool free = ImGui::GetIO().KeyAlt;
        const std::vector<double> edges{0, 0.5, 1};
        const double rx = free ? 0 : reach / v.size.x, ry = free ? 0 : reach / v.size.y;
        Region next = r;
        if (drag.handle < 4) {
            next.corner[drag.handle][0] = snap(drag.from.corner[drag.handle][0] + dx, edges, rx);
            next.corner[drag.handle][1] = snap(drag.from.corner[drag.handle][1] + dy, edges, ry);
        } else for (int i = 0; i < 4; ++i) { next.corner[i][0] = drag.from.corner[i][0] + dx; next.corner[i][1] = drag.from.corner[i][1] + dy; }
        if (show::convex(next.corner)) r = next;
        points(q);
    }
    if (ImGui::IsItemDeactivated()) { app.end_edit(); drag.handle = -1; }
    const ImU32 col = region_color(size_t(selected), 1);
    dl->AddPolyline(q, 4, col, ImDrawFlags_Closed, 2);
    const char* names[] = {"1", "2", "3", "4"};
    for (int i = 0; i < 4; ++i) {
        dl->AddCircleFilled(q[i], 7 * app.ui_scale, col);
        const ImVec2 t = ImGui::CalcTextSize(names[i]);
        dl->AddText({q[i].x - t.x / 2, q[i].y - t.y / 2}, IM_COL32(0, 0, 0, 255), names[i]);
    }
    end_view();
}

void draw_region_fields(App& app, size_t stage, int& selected) {
    Output& s = app.ws.outputs[stage];
    Region& r = s.regions[size_t(selected)];
    const float u = app.ui_scale;
    label("Screen");
    ImGui::SetNextItemWidth(140 * u);
    if (ImGui::BeginCombo("##pick", app.ws.outputs[size_t(r.output)].name.c_str())) {
        for (size_t o = 0; o < app.ws.outputs.size(); ++o)
            if (!app.ws.outputs[o].stage && ImGui::Selectable((app.ws.outputs[o].name + "##" + std::to_string(o)).c_str(), r.output == int(o))) { app.checkpoint(); r.output = int(o); }
        ImGui::EndCombo();
    }
    const Output& screen = app.ws.outputs[size_t(r.output)];
    ImGui::SameLine();
    track(app, ImGui::Checkbox("On", &r.enabled));
    ImGui::SameLine();
    if (ImGui::Button("Remove area")) { app.checkpoint(); s.regions.erase(s.regions.begin() + selected); selected = -1; return; }

    // Hör till skärmen och inte till området: allt som visas på skärmen kommer lika mycket senare.
    label("Screen delay");
    float ms = float(screen.delay_ms);
    ImGui::SetNextItemWidth(140 * u);
    const bool later = ImGui::DragFloat("##delay", &ms, 0.5f, 0, float(Output::MAX_DELAY_MS), "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
    track(app, later);
    tip("Shows everything on this screen this much later. Add delay to the fast screens until they match the slowest one.\n"
        "Drag, or double-click to type. Sound sent with NDI or DeckLink from this output follows.");
    if (later) app.ws.outputs[size_t(r.output)].delay_ms = std::round(ms);

    label("Picture x, y");
    int xy[2] = {r.x, r.y}, wh[2] = {r.w, r.h};
    ImGui::SetNextItemWidth(180 * u);
    track(app, ImGui::DragInt2("##xy", xy, 1, -16384, 16384));
    tip("The part of the virtual output that this area shows, in pixels. You can also drag it in the picture to the left.");
    r.x = xy[0]; r.y = xy[1];
    label("Width, height");
    ImGui::SetNextItemWidth(180 * u);
    track(app, ImGui::DragInt2("##wh", wh, 1, 16, 16384));
    r.w = std::clamp(wh[0], 16, 16384); r.h = std::clamp(wh[1], 16, 16384);

    label("On the screen");
    auto button = [&](const char* name, const char* help, auto fn) { if (ImGui::Button(name)) { app.checkpoint(); fn(); } tip(help); ImGui::SameLine(); };
    button("Fill", "Cover the whole screen", [&] { show::fill_screen(r); });
    button("1:1", "One pixel in the picture is one pixel on the screen", [&] { show::pixel_for_pixel(r, screen); });
    button("Rotate", "Turn a quarter clockwise", [&] { show::rotate_right(r); });
    button("Flip H", "Mirror left and right, for rear projection", [&] { show::flip(r, true); });
    button("Flip V", "Mirror up and down", [&] { show::flip(r, false); });
    ImGui::NewLine();
    const char* corners[] = {"1 top left", "2 top right", "3 bottom right", "4 bottom left"};
    for (int i = 0; i < 4; ++i) {
        ImGui::PushID(i);
        if (i % 2 == 0) label(i ? "Corners 3, 4" : "Corners 1, 2"); else ImGui::SameLine();
        float p[2] = {float(r.corner[i][0] * screen.width), float(r.corner[i][1] * screen.height)};
        ImGui::SetNextItemWidth(140 * u);
        const bool changed = ImGui::DragFloat2("##c", p, 0.5f, -32000, 32000, "%.1f");
        track(app, changed);
        tip(corners[i]);
        if (changed) {
            Region next = r;
            next.corner[i][0] = p[0] / screen.width;
            next.corner[i][1] = p[1] / screen.height;
            if (show::convex(next.corner)) r = next;
        }
        ImGui::PopID();
    }
    label("Soft edges");
    ImGui::SetNextItemWidth(288 * u);
    track(app, ImGui::DragInt4("##blend", r.blend, 1, 0, 8192));
    tip("Width in pixels: left, top, right, bottom. For projectors that overlap.");
    for (int i = 0; i < 4; ++i) r.blend[i] = std::clamp(r.blend[i], 0, i % 2 ? r.h : r.w);
    label("Edge curve");
    float g = float(r.gamma), b = float(r.brightness * 100);
    ImGui::SetNextItemWidth(110 * u);
    const bool curve = ImGui::DragFloat("##gamma", &g, 0.01f, 1.0f, 4.0f, "gamma %.2f");
    track(app, curve);
    tip("Match the projector so that the overlap is as bright as the rest. Usually about 2.2.");
    if (curve) r.gamma = std::clamp(double(g), 1.0, 4.0);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170 * u);
    const bool light = ImGui::SliderFloat("##bright", &b, 0, 100, "brightness %.0f %%");
    track(app, light);
    if (light) r.brightness = std::clamp(b / 100.0, 0.0, 1.0);
}

}

int new_virtual_output(App& app) {
    app.checkpoint();
    // En skärm som är ansluten men inte har någon utgång än får en, så att den går att välja.
    for (const auto& d : render::displays()) {
        if (d.index == 0 || std::any_of(app.ws.outputs.begin(), app.ws.outputs.end(), [&](const Output& o) { return o.display == d.index; })) continue;
        Output o;
        o.name = "Output " + std::to_string(app.ws.outputs.size() + 1);
        o.display = d.index;
        o.width = d.w;
        o.height = d.h;
        app.ws.outputs.push_back(o);
    }
    app.mapping_output = show::add_stage(app.ws);
    app.mapping_window = true;
    return app.mapping_output;
}

void draw_mapping_window(App& app) {
    if (!app.mapping_window) return;
    const float u = app.ui_scale;
    auto& outs = app.ws.outputs;
    if (app.mapping_output < 0 || app.mapping_output >= int(outs.size()) || !outs[size_t(app.mapping_output)].stage) {
        const auto it = std::find_if(outs.begin(), outs.end(), [](const Output& o) { return o.stage; });
        app.mapping_output = it == outs.end() ? -1 : int(it - outs.begin());
    }
    ImGui::SetNextWindowSize(ImVec2(1180 * u, 720 * u), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("Mapping", &app.mapping_window)) {
        static int selected = 0;
        static int of = -1;
        if (of != app.mapping_output) { of = app.mapping_output; selected = 0; }
        ImGui::SetNextItemWidth(220 * u);
        if (ImGui::BeginCombo("##stage", app.mapping_output < 0 ? "(no virtual output)" : outs[size_t(app.mapping_output)].name.c_str())) {
            for (size_t o = 0; o < outs.size(); ++o)
                if (outs[o].stage && ImGui::Selectable((outs[o].name + "##" + std::to_string(o)).c_str(), app.mapping_output == int(o))) app.mapping_output = int(o);
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("New virtual output")) new_virtual_output(app);
        if (app.mapping_output < 0) {
            ImGui::TextWrapped("A virtual output is one large picture that is spread over several screens. "
                               "Make one here, then choose it as the output of a cue, under Picture.");
            ImGui::End();
            return;
        }
        const size_t stage = size_t(app.mapping_output);
        ImGui::SameLine();
        int size[2] = {outs[stage].width, outs[stage].height};
        ImGui::SetNextItemWidth(170 * u);
        track(app, ImGui::InputInt2("size", size));
        outs[stage].width = std::clamp(size[0], 16, 16384);
        outs[stage].height = std::clamp(size[1], 16, 16384);
        ImGui::SameLine();
        ImGui::Checkbox("Test pattern", &outs[stage].test_pattern);
        ImGui::SameLine();
        if (ImGui::Button("Side by side")) { app.checkpoint(); show::side_by_side(app.ws, stage); selected = 0; }
        tip("Start over: one area for each screen, in a row");
        ImGui::SameLine();
        if (ImGui::Button("Blend overlaps")) { app.checkpoint(); show::blend_overlaps(outs[stage]); }
        tip("Soft edges where two areas overlap, for projectors");

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Screens:");
        for (size_t o = 0; o < outs.size(); ++o) {
            if (outs[o].stage) continue;
            auto& regions = outs[stage].regions;
            bool on = std::any_of(regions.begin(), regions.end(), [&](const Region& r) { return r.output == int(o); });
            ImGui::SameLine();
            if (ImGui::Checkbox((outs[o].name + "##s" + std::to_string(o)).c_str(), &on)) {
                app.checkpoint();
                if (on) { show::add_region(app.ws, stage, int(o)); selected = int(outs[stage].regions.size()) - 1; }
                else {
                    regions.erase(std::remove_if(regions.begin(), regions.end(), [&](const Region& r) { return r.output == int(o); }), regions.end());
                    selected = regions.empty() ? -1 : 0;
                }
            }
        }
        ImGui::SameLine();
        if (selected >= int(outs[stage].regions.size())) selected = -1;
        const auto first = std::find_if(outs.begin(), outs.end(), [](const Output& o) { return !o.stage; });
        ImGui::BeginDisabled(first == outs.end());
        if (ImGui::Button("+ Area")) {
            app.checkpoint();
            const int screen = selected >= 0 ? outs[stage].regions[size_t(selected)].output : int(first - outs.begin());
            show::add_region(app.ws, stage, screen);
            selected = int(outs[stage].regions.size()) - 1;
        }
        ImGui::EndDisabled();
        tip("One more area, for example to show two parts of the picture on the same screen or LED processor");

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float right = 440 * u, hint = ImGui::GetTextLineHeightWithSpacing();
        ImGui::BeginGroup();
        ImGui::TextColored(color::accent, "Virtual output");
        draw_canvas(app, stage, selected, ImVec2(std::max(120.0f, avail.x - right - 10 * u), std::max(80.0f, avail.y - 2 * hint - 4)));
        ImGui::TextDisabled("Drag the areas or their corners. Alt = no snapping.");
        ImGui::EndGroup();
        ImGui::SameLine();
        ImGui::BeginChild("##right", ImVec2(0, avail.y));
        if (selected >= 0) {
            const auto& r = outs[stage].regions[size_t(selected)];
            ImGui::TextColored(color::accent, "Where it lands on %s", outs[size_t(r.output)].name.c_str());
            draw_screen(app, stage, selected, ImVec2(ImGui::GetContentRegionAvail().x, std::max(120.0f, avail.y - 301 * u)));
            draw_region_fields(app, stage, selected);
        } else ImGui::TextDisabled("Select an area to see where it lands on the screen.");
        ImGui::EndChild();
    }
    ImGui::End();
}

}
