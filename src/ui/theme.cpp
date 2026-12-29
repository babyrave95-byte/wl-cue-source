#include "ui/theme.h"
#include "render/text_raster.h"
#include <filesystem>

namespace ui {

ImFont* font_big = nullptr;
ImFont* font_mono = nullptr;
ImFont* font_list[LIST_SIZES] = {};
ImFont* font_list_mono[LIST_SIZES] = {};

void apply_theme(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowRounding = 6;
    s.ChildRounding = 6;
    s.FrameRounding = 4;
    s.PopupRounding = 6;
    s.GrabRounding = 4;
    s.TabRounding = 4;
    s.ScrollbarRounding = 6;
    s.WindowBorderSize = 0;
    s.FrameBorderSize = 0;
    s.ItemSpacing = ImVec2(8, 6);
    s.FramePadding = ImVec2(8, 5);
    s.CellPadding = ImVec2(6, 4);
    s.WindowPadding = ImVec2(10, 10);
    ImVec4* c = s.Colors;
    const ImVec4 bg{0.075f, 0.082f, 0.094f, 1}, panel = color::panel, frame{0.16f, 0.175f, 0.195f, 1};
    const ImVec4 hover{0.21f, 0.235f, 0.26f, 1}, active{0.25f, 0.28f, 0.31f, 1};
    const ImVec4 text{0.90f, 0.92f, 0.93f, 1};
    const ImVec4 acc = color::accent, acc_dim{acc.x * 0.55f, acc.y * 0.55f, acc.z * 0.55f, 1};
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = color::muted;
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_ChildBg] = panel;
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.13f, 0.15f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.22f, 0.24f, 0.27f, 1);
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = hover;
    c[ImGuiCol_FrameBgActive] = active;
    c[ImGuiCol_TitleBg] = bg;
    c[ImGuiCol_TitleBgActive] = panel;
    c[ImGuiCol_MenuBarBg] = ImVec4(0.095f, 0.103f, 0.118f, 1);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = frame;
    c[ImGuiCol_ScrollbarGrabHovered] = hover;
    c[ImGuiCol_ScrollbarGrabActive] = active;
    c[ImGuiCol_CheckMark] = acc;
    c[ImGuiCol_SliderGrab] = acc;
    c[ImGuiCol_SliderGrabActive] = ImVec4(acc.x * 1.15f, acc.y * 1.15f, acc.z * 1.15f, 1);
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = hover;
    c[ImGuiCol_ButtonActive] = active;
    c[ImGuiCol_Header] = ImVec4(acc_dim.x, acc_dim.y, acc_dim.z, 0.55f);
    c[ImGuiCol_HeaderHovered] = ImVec4(acc_dim.x, acc_dim.y, acc_dim.z, 0.75f);
    c[ImGuiCol_HeaderActive] = acc_dim;
    c[ImGuiCol_Separator] = ImVec4(0.22f, 0.24f, 0.27f, 1);
    c[ImGuiCol_Tab] = panel;
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = frame;
    c[ImGuiCol_TabSelectedOverline] = acc;
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.13f, 0.14f, 0.16f, 1);
    c[ImGuiCol_TableBorderStrong] = ImVec4(0.2f, 0.22f, 0.25f, 1);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.16f, 0.17f, 0.19f, 1);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_PlotLines] = acc;
    c[ImGuiCol_PlotHistogram] = acc;
    c[ImGuiCol_DragDropTarget] = color::standby;
    c[ImGuiCol_NavHighlight] = acc;
    s.ScaleAllSizes(scale);
}

void load_fonts(float scale, float density) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    // Latin med åäö och några tecken till (pilar, punkter).
    static const ImWchar ranges[] = {0x0020, 0x017F, 0x2010, 0x2027, 0x2190, 0x21FF, 0x221E, 0x221E, 0x25A0, 0x25FF, 0x2600, 0x26FF, 0x2700, 0x27BF, 0};
    // Symboler (♪ ✎ ❚) som standardtypsnittet kanske saknar hämtas från ett symboltypsnitt.
    static const ImWchar symbol_ranges[] = {0x2190, 0x21FF, 0x221E, 0x221E, 0x25A0, 0x25FF, 0x2600, 0x26FF, 0x2700, 0x27BF, 0};
    auto merge_symbols = [&](float size) {
        for (const char* f : {"C:\\Windows\\Fonts\\seguisym.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                              "/System/Library/Fonts/Apple Symbols.ttf", "/System/Library/Fonts/ZapfDingbats.ttf"}) {
            std::error_code ec;
            if (!std::filesystem::exists(f, ec)) continue;
            ImFontConfig m;
            m.MergeMode = true;
            m.OversampleH = 2;
            m.RasterizerDensity = density;
            io.Fonts->AddFontFromFileTTF(f, size, &m, symbol_ranges);
#if defined(__APPLE__)
            continue;                    // pennan (Memo) finns bara i Zapf Dingbats
#endif
            return;
        }
    };
    const std::string path = render::default_font_path();
    ImFont* base = nullptr;
    if (!path.empty()) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.RasterizerDensity = density;
        base = io.Fonts->AddFontFromFileTTF(path.c_str(), 15.0f * scale, &cfg, ranges);
        if (base) merge_symbols(15.0f * scale);
        font_big = io.Fonts->AddFontFromFileTTF(path.c_str(), 30.0f * scale, &cfg, ranges);
        if (font_big) merge_symbols(30.0f * scale);   // knapparna för tomma cuer
    }
    if (!base) {
        ImFontConfig cfg;
        cfg.SizePixels = 13.0f * scale;
        base = io.Fonts->AddFontDefault(&cfg);
        cfg.SizePixels = 26.0f * scale;
        font_big = io.Fonts->AddFontDefault(&cfg);
    }
    std::string mono;
    for (const char* m : {"C:\\Windows\\Fonts\\consola.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/System/Library/Fonts/Menlo.ttc"}) {
        std::error_code ec;
        if (std::filesystem::exists(m, ec)) { mono = m; break; }
    }
    ImFontConfig mono_cfg;
    mono_cfg.RasterizerDensity = density;
    font_mono = mono.empty() ? base : io.Fonts->AddFontFromFileTTF(mono.c_str(), 14.0f * scale, &mono_cfg, ranges);
    if (!font_mono) font_mono = base;
    // Den andra storleken är den vanliga. Teckensnitten laddas i rätt storlek, så att även stor text blir skarp.
    const float text_px[LIST_SIZES] = {13, 15, 20, 27}, time_px[LIST_SIZES] = {12, 14, 18, 24};
    for (int k = 0; k < LIST_SIZES; ++k) {
        font_list[k] = base;
        font_list_mono[k] = font_mono;
        if (k == 1) continue;
        ImFontConfig cfg;
        cfg.RasterizerDensity = density;
        if (!path.empty())
            if (ImFont* f = io.Fonts->AddFontFromFileTTF(path.c_str(), text_px[k] * scale, &cfg, ranges)) { font_list[k] = f; merge_symbols(text_px[k] * scale); }
        if (!mono.empty())
            if (ImFont* f = io.Fonts->AddFontFromFileTTF(mono.c_str(), time_px[k] * scale, &cfg, ranges)) font_list_mono[k] = f;
    }
    io.FontDefault = base;
}

}
