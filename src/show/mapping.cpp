#include "show/mapping.h"
#include <algorithm>
#include <cmath>

namespace show {

bool convex(const double c[4][2]) {
    double sign = 0;
    for (int i = 0; i < 4; ++i) {
        const double *a = c[i], *b = c[(i + 1) % 4], *d = c[(i + 2) % 4];
        const double cross = (b[0] - a[0]) * (d[1] - b[1]) - (b[1] - a[1]) * (d[0] - b[0]);
        if (std::abs(cross) < 1e-7) return false;
        if (sign != 0 && (cross > 0) != (sign > 0)) return false;
        sign = cross;
    }
    return true;
}

bool region_to_uv(const Region& r, int w, int h, Homography& out) {
    if (!convex(r.corner)) return false;
    double x[4], y[4];
    for (int i = 0; i < 4; ++i) { x[i] = r.corner[i][0] * w; y[i] = r.corner[i][1] * h; }
    // Från enhetskvadraten till de fyra hörnen (Heckbert), och sedan inversen.
    const double sx = x[0] - x[1] + x[2] - x[3], sy = y[0] - y[1] + y[2] - y[3];
    const double dx1 = x[1] - x[2], dy1 = y[1] - y[2], dx2 = x[3] - x[2], dy2 = y[3] - y[2];
    const double det = dx1 * dy2 - dx2 * dy1;
    if (std::abs(det) < 1e-9) return false;
    const double g = (sx * dy2 - dx2 * sy) / det, k = (dx1 * sy - sx * dy1) / det;
    const double a[3][3] = {{x[1] - x[0] + g * x[1], x[3] - x[0] + k * x[3], x[0]}, {y[1] - y[0] + g * y[1], y[3] - y[0] + k * y[3], y[0]}, {g, k, 1}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int p = (j + 1) % 3, q = (j + 2) % 3, s = (i + 1) % 3, t = (i + 2) % 3;
            out.m[i][j] = a[p][s] * a[q][t] - a[p][t] * a[q][s];
        }
    // Nämnaren ska vara positiv inne i området, och talen lagom stora för grafikkortet.
    const double cx = (x[0] + x[1] + x[2] + x[3]) / 4, cy = (y[0] + y[1] + y[2] + y[3]) / 4;
    const double z = out.m[2][0] * cx + out.m[2][1] * cy + out.m[2][2];
    if (std::abs(z) < 1e-12) return false;
    for (auto& row : out.m) for (double& v : row) v /= z;
    return true;
}

static void set_rect(Region& r, double x0, double y0, double x1, double y1) {
    const double c[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    std::copy(&c[0][0], &c[0][0] + 8, &r.corner[0][0]);
}

void fill_screen(Region& r) { set_rect(r, 0, 0, 1, 1); }

void pixel_for_pixel(Region& r, const Output& s) {
    double x = 1e9, y = 1e9;
    for (const auto& c : r.corner) { x = std::min(x, c[0]); y = std::min(y, c[1]); }
    // Hela bildpunkter, annars blir bilden mjuk.
    x = std::round(x * s.width) / s.width;
    y = std::round(y * s.height) / s.height;
    set_rect(r, x, y, x + double(r.w) / s.width, y + double(r.h) / s.height);
}

void rotate_right(Region& r) {
    const Region old = r;
    for (int i = 0; i < 4; ++i) std::copy(old.corner[(i + 1) % 4], old.corner[(i + 1) % 4] + 2, r.corner[i]);
}

void flip(Region& r, bool horizontal) {
    std::swap(r.corner[0], r.corner[horizontal ? 1 : 3]);
    std::swap(r.corner[2], r.corner[horizontal ? 3 : 1]);
}

void add_region(Workspace& ws, size_t stage, int screen) {
    if (stage >= ws.outputs.size() || screen < 0 || screen >= int(ws.outputs.size()) || ws.outputs[size_t(screen)].stage) return;
    Output& s = ws.outputs[stage];
    Region r;
    r.output = screen;
    r.w = ws.outputs[size_t(screen)].width;
    r.h = ws.outputs[size_t(screen)].height;
    for (const auto& o : s.regions) r.x = std::max(r.x, o.x + o.w);
    s.width = std::clamp(std::max(s.width, r.x + r.w), 16, 16384);
    s.height = std::clamp(std::max(s.height, r.h), 16, 16384);
    s.regions.push_back(r);
}

void side_by_side(Workspace& ws, size_t stage) {
    std::vector<int> screens;
    for (const auto& r : ws.outputs[stage].regions) if (std::find(screens.begin(), screens.end(), r.output) == screens.end()) screens.push_back(r.output);
    ws.outputs[stage].regions.clear();
    ws.outputs[stage].width = ws.outputs[stage].height = 16;
    for (int s : screens) add_region(ws, stage, s);
}

void blend_overlaps(Output& stage) {
    for (auto& r : stage.regions) std::fill(std::begin(r.blend), std::end(r.blend), 0);
    for (size_t i = 0; i < stage.regions.size(); ++i)
        for (size_t j = i + 1; j < stage.regions.size(); ++j) {
            Region *a = &stage.regions[i], *b = &stage.regions[j];
            const int ox = std::min(a->x + a->w, b->x + b->w) - std::max(a->x, b->x);
            const int oy = std::min(a->y + a->h, b->y + b->h) - std::max(a->y, b->y);
            if (ox <= 0 || oy <= 0) continue;
            if (ox <= oy) {              // sida vid sida
                if (a->x > b->x) std::swap(a, b);
                if (a->x == b->x) continue;        // samma bild på två skärmar, ingen skarv
                a->blend[2] = std::max(a->blend[2], ox);
                b->blend[0] = std::max(b->blend[0], ox);
            } else {
                if (a->y > b->y) std::swap(a, b);
                if (a->y == b->y) continue;
                a->blend[3] = std::max(a->blend[3], oy);
                b->blend[1] = std::max(b->blend[1], oy);
            }
        }
}

int add_stage(Workspace& ws) {
    Output s;
    int n = 1;
    for (const auto& o : ws.outputs) if (o.stage) ++n;
    s.stage = true;
    s.name = "Virtual " + std::to_string(n);
    s.display = -1;
    s.width = s.height = 16;
    s.transparent = true;                // tomma ytor täcker inte det som ligger under på skärmarna
    s.ndi_name = "WL Cue " + s.name;
    const int screens = int(ws.outputs.size());
    ws.outputs.push_back(s);
    for (int o = 0; o < screens; ++o) if (!ws.outputs[size_t(o)].stage) add_region(ws, size_t(screens), o);
    return screens;
}

void remove_output(Workspace& ws, size_t index) {
    const int o = int(index);
    ws.outputs.erase(ws.outputs.begin() + o);
    ws.for_each([&](const CuePtr& c, int) { if (c->output >= o && c->output > 0) --c->output; });
    for (auto& s : ws.outputs) {
        s.regions.erase(std::remove_if(s.regions.begin(), s.regions.end(), [&](const Region& r) { return r.output == o; }), s.regions.end());
        for (auto& r : s.regions) if (r.output > o) --r.output;
    }
}

}
