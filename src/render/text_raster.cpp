#include "render/text_raster.h"
#include "show/cue.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

namespace render {

namespace {
struct Font {
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
};
std::mutex g_mtx;
std::map<std::string, std::shared_ptr<Font>> g_fonts;

std::shared_ptr<Font> load_font(const std::string& path) {
    std::lock_guard<std::mutex> lock(g_mtx);
    auto it = g_fonts.find(path);
    if (it != g_fonts.end()) return it->second;
#if defined(_WIN32)
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
#else
    std::ifstream f(path, std::ios::binary);
#endif
    if (!f) return nullptr;
    auto font = std::make_shared<Font>();
    font->data.assign(std::istreambuf_iterator<char>(f), {});
    const int offset = stbtt_GetFontOffsetForIndex(font->data.data(), 0);
    if (offset < 0 || !stbtt_InitFont(&font->info, font->data.data(), offset)) return nullptr;
    g_fonts[path] = font;
    return font;
}

std::vector<uint32_t> decode_utf8(const std::string& s) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = c;
        int extra = 0;
        if (c >= 0xF0) { cp = c & 0x07; extra = 3; }
        else if (c >= 0xE0) { cp = c & 0x0F; extra = 2; }
        else if (c >= 0xC0) { cp = c & 0x1F; extra = 1; }
        ++i;
        for (int k = 0; k < extra && i < s.size(); ++k, ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
        out.push_back(cp);
    }
    return out;
}
}

std::string default_font_path() {
    const char* candidates[] = {
#if defined(_WIN32)
        "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf", "C:\\Windows\\Fonts\\calibri.ttf",
#elif defined(__APPLE__)
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
#endif
    };
    for (const char* c : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(c, ec)) return c;
    }
    return {};
}

std::string font_file(const std::string& font) {
    const std::string prefix = show::FONT_PRESET;
    if (font.compare(0, prefix.size(), prefix) != 0) return font;
    static std::map<std::string, std::string> found;     // frågas varje bildruta medan listan med typsnitt är öppen
    const auto known = found.find(font);
    if (known != found.end()) return known->second;
    std::string& file = found[font];
    for (const auto& f : show::font_presets()) {
        if (font != prefix + f.name) continue;
#if defined(_WIN32)
        const std::vector<std::string> places = {std::string("C:\\Windows\\Fonts\\") + f.windows};
#elif defined(__APPLE__)
        const std::vector<std::string> places = {std::string("/System/Library/Fonts/Supplemental/") + f.mac, std::string("/Library/Fonts/") + f.mac};
#else
        const std::vector<std::string> places = {std::string("/usr/share/fonts/truetype/msttcorefonts/") + f.windows};
#endif
        std::error_code ec;
        for (const auto& p : places) if (std::filesystem::exists(p, ec)) { file = p; break; }
    }
    return file;
}

TextImage rasterize_text(const std::string& utf8, const TextStyle& st, std::string& error) {
    TextImage img;
    std::string path = font_file(st.font_path);
    auto font = path.empty() ? nullptr : load_font(path);
    if (!font) {
        // Saknas typsnittet på den här datorn visas texten ändå, med systemets.
        path = default_font_path();
        font = path.empty() ? nullptr : load_font(path);
    }
    if (!font) { error = "Font not found: " + (path.empty() ? std::string("(none)") : path); return img; }
    const float scale = stbtt_ScaleForPixelHeight(&font->info, std::max(4.0f, st.size_px));
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&font->info, &ascent, &descent, &gap);
    const float line_h = float(ascent - descent) * scale * st.line_spacing;

    // Dela i rader och mät dem.
    std::vector<std::vector<uint32_t>> lines(1);
    for (uint32_t cp : decode_utf8(utf8)) {
        if (cp == '\n') lines.emplace_back();
        else if (cp != '\r') lines.back().push_back(cp);
    }
    std::vector<float> widths;
    float max_w = 1;
    for (const auto& line : lines) {
        float w = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&font->info, int(line[i]), &adv, &lsb);
            w += float(adv) * scale;
            if (i + 1 < line.size()) w += float(stbtt_GetCodepointKernAdvance(&font->info, int(line[i]), int(line[i + 1]))) * scale;
        }
        widths.push_back(w);
        max_w = std::max(max_w, w);
    }
    const int pad = std::max(0, st.padding);
    img.width = int(std::ceil(max_w)) + pad * 2;
    img.height = int(std::ceil(line_h * float(lines.size()))) + pad * 2;
    if (img.width > 8192 || img.height > 8192) { error = "Text is too large"; img = TextImage{}; return img; }
    std::vector<float> coverage(size_t(img.width) * img.height, 0.0f);
    std::vector<unsigned char> glyph;
    for (size_t li = 0; li < lines.size(); ++li) {
        const auto& line = lines[li];
        float x = float(pad);
        if (st.align == 1) x += (max_w - widths[li]) * 0.5f;
        else if (st.align == 2) x += max_w - widths[li];
        const float baseline = float(pad) + line_h * float(li) + float(ascent) * scale;
        for (size_t i = 0; i < line.size(); ++i) {
            const int cp = int(line[i]);
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(&font->info, cp, &adv, &lsb);
            const float shift = x - std::floor(x);
            int x0, y0, x1, y1;
            stbtt_GetCodepointBitmapBoxSubpixel(&font->info, cp, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
            const int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0) {
                glyph.assign(size_t(gw) * gh, 0);
                stbtt_MakeCodepointBitmapSubpixel(&font->info, glyph.data(), gw, gh, gw, scale, scale, shift, 0, cp);
                const int ox = int(std::floor(x)) + x0, oy = int(std::lround(baseline)) + y0;
                for (int y = 0; y < gh; ++y)
                    for (int gx = 0; gx < gw; ++gx) {
                        const int px = ox + gx, py = oy + y;
                        if (px < 0 || py < 0 || px >= img.width || py >= img.height) continue;
                        float& c = coverage[size_t(py) * img.width + px];
                        c = std::min(1.0f, c + glyph[size_t(y) * gw + gx] / 255.0f);
                    }
            }
            x += float(adv) * scale;
            if (i + 1 < line.size()) x += float(stbtt_GetCodepointKernAdvance(&font->info, cp, int(line[i + 1]))) * scale;
        }
    }
    // Text över bakgrund, rak (inte förmultiplicerad) alfa.
    img.rgba.resize(size_t(img.width) * img.height * 4);
    for (size_t i = 0; i < coverage.size(); ++i) {
        const float ta = coverage[i] * st.color[3], ba = st.background[3] * (1.0f - ta);
        const float a = ta + ba;
        for (int c = 0; c < 3; ++c) {
            const float v = a > 0 ? (st.color[c] * ta + st.background[c] * ba) / a : 0.0f;
            img.rgba[i * 4 + size_t(c)] = uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
        img.rgba[i * 4 + 3] = uint8_t(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
    }
    return img;
}

}
