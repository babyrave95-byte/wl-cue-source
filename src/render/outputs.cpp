#include "render/outputs.h"
#include "render/mapped_memory.h"
#include "show/slideshow.h"
#include "render/text_raster.h"
#include "io/decklink.h"
#include "io/ndi.h"
#include "ui/logo.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>

namespace render {

std::vector<DisplayInfo> displays() {
    std::vector<DisplayInfo> out;
    const int n = SDL_GetNumVideoDisplays();
    for (int i = 0; i < n; ++i) {
        SDL_Rect r{};
        SDL_GetDisplayBounds(i, &r);
        SDL_DisplayMode mode{};
        SDL_GetCurrentDisplayMode(i, &mode);
        const char* name = SDL_GetDisplayName(i);
        out.push_back({i, name ? name : "Display", r.x, r.y, r.w, r.h, float(mode.refresh_rate)});
    }
    return out;
}

bool Outputs::init(SDL_GLContext ctx) {
    ctx_ = ctx;
    if (!painter.init()) return false;
#if !defined(__APPLE__)
    query_ok_ = glGenQueries && glBeginQuery && glEndQuery && glGetQueryObjectiv && glGetQueryObjectui64v;
#else
    query_ok_ = true;
#endif
    if (query_ok_) glGenQueries(2, query_);
    mapped_memory().init();
    return true;
}

void Outputs::shutdown() {
    clear_still();
    speed_test(nullptr, 0);
    close_sinks();
    close_windows();
    for (auto& [k, l] : layers_) l.pic.release();
    layers_.clear();
    for (auto& c : coming_) c.pic.release();
    coming_.clear();
    for (auto& t : targets_) painter.free_target(t);
    targets_.clear();
    for (auto& d : delayed_) free_delayed(d);
    delayed_.clear();
    for (auto& t : mix_) painter.free_target(t);
    mix_.clear();
    mapped_memory().shutdown();
    painter.shutdown();
}

static uint32_t text_hash(const show::Cue& c) {
    std::string key = c.text + "|" + c.font + "|" + std::to_string(c.font_size) + "|" + std::to_string(c.text_align);
    for (float f : c.text_color) key += "|" + std::to_string(f);
    for (float f : c.text_background) key += "|" + std::to_string(f);
    uint32_t h = 2166136261u;
    for (unsigned char ch : key) { h ^= ch; h *= 16777619u; }
    return h ? h : 1;
}

void Outputs::feed_coming(const show::Engine& engine) {
    for (auto& c : coming_) c.wanted = false;
    for (const auto& f : engine.coming_stills()) {
        if (f->is_wlc1_buffer) continue;
        auto it = std::find_if(coming_.begin(), coming_.end(), [&](const Coming& c) { return c.frame == f; });
        if (it == coming_.end()) { coming_.emplace_back(); it = coming_.end() - 1; it->frame = f; }
        it->wanted = true;
    }
    for (auto it = coming_.begin(); it != coming_.end();) {
        if (!it->wanted) { it->pic.release(); it = coming_.erase(it); }
        else ++it;
    }
    for (auto& c : coming_)
        if (!c.ready) { c.ready = c.pic.feed(*c.frame, 2 << 20); break; }
}

void Outputs::render(show::Workspace& ws, show::Engine& engine) {
    // Grafikkortets tid för förra bildrutan (resultatet finns först en bildruta senare).
    if (query_ok_ && query_[query_turn_ ^ 1]) {
        GLint ready = 0;
        glGetQueryObjectiv(query_[query_turn_ ^ 1], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            GLuint64 ns = 0;
            glGetQueryObjectui64v(query_[query_turn_ ^ 1], GL_QUERY_RESULT, &ns);
            gpu_ms_ = double(ns) * 1e-6;
        }
    }
    if (query_ok_) glBeginQuery(GL_TIME_ELAPSED, query_[query_turn_]);

    mapped_memory().tick(engine.now(), !layers_.empty());
    for (auto& [k, l] : layers_) l.seen = false;
    // Nya bilder till grafikkortet, i tre steg så att alla lagers kopiering kan göras parallellt:
    // mappa buffertarna, kopiera (flera trådar), avkoda till texturerna.
    struct Item { const show::Instance* inst; Layer* layer; };
    std::vector<Item> items;
    struct Upload { Layer* layer; media::FramePtr frame; };
    std::vector<Upload> uploads;
    for (const auto& i : engine.instances()) {
        const show::Cue& c = *i->cue;
        if (!show::is_visual(c.type) || i->state == show::RunState::PreWait || i->state == show::RunState::Done) continue;
        Layer& l = layers_[i->serial];
        l.seen = true;
        l.serial = i->serial;
        if (c.type == show::CueType::Text) {
            const uint32_t h = text_hash(c);
            if (h != l.text_hash) {
                TextStyle st;
                st.font_path = c.font;
                st.size_px = float(c.font_size);
                std::copy(c.text_color, c.text_color + 4, st.color);
                std::copy(c.text_background, c.text_background + 4, st.background);
                st.align = c.text_align;
                std::string err;
                TextImage img = rasterize_text(c.text, st, err);
                if (img.width > 0) {
                    // Rak alfa från processorn: förmultiplicera för lagerblandningen.
                    l.pic.upload_rgba(img.rgba.data(), img.width, img.height);
                    l.pic.has_alpha = true;
                }
                l.text_hash = h;
            }
        } else if (i->pending_frame) {
            media::FramePtr f = std::move(const_cast<show::Instance&>(*i).pending_frame);
            if (f->still && !f->is_wlc1_buffer) {
                l.pic.release();
                const auto it = std::find_if(coming_.begin(), coming_.end(), [&](const Coming& c) { return c.frame == f; });
                if (it != coming_.end()) { l.pic = it->pic; coming_.erase(it); }
                while (!l.pic.valid) l.pic.feed(*f, SIZE_MAX / 2);       // resten, om den inte hann fram
            } else uploads.push_back({&l, std::move(f)});
        }
        items.push_back({i.get(), &l});
    }
    if (!uploads.empty()) {
        copies_.clear();
        for (auto& u : uploads) u.layer->pic.begin_upload(*u.frame, copies_);
        copy_pool_.run(copies_);
        for (auto& u : uploads) u.layer->pic.end_upload(*u.frame);
    }
    for (auto it = layers_.begin(); it != layers_.end();) {
        if (!it->second.seen) { it->second.pic.release(); it = layers_.erase(it); }
        else ++it;
    }
    feed_coming(engine);
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { 
        return a.inst->cue->layer != b.inst->cue->layer ? a.inst->cue->layer < b.inst->cue->layer : a.inst->order < b.inst->order;
    });

    drawn_ = 0;
    targets_.resize(ws.outputs.size());
    mix_.resize(std::max(mix_.size(), ws.outputs.size()));
    // De virtuella utgångarna först, eftersom de andra visar delar av dem.
    std::vector<size_t> turn;
    for (bool stage : {true, false}) for (size_t o = 0; o < ws.outputs.size(); ++o) if (ws.outputs[o].stage == stage) turn.push_back(o);
    for (const size_t o : turn) {
        const show::Output& out = ws.outputs[o];
        Painter::Target& t = targets_[o];
        painter.ensure_target(t, out.width, out.height);
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        glViewport(0, 0, t.w, t.h);
        if (out.has_alpha()) glClearColor(0, 0, 0, 0);
        else glClearColor(out.background[0], out.background[1], out.background[2], 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (!out.stage)
            for (size_t s = 0; s < ws.outputs.size(); ++s)
                if (ws.outputs[s].stage && ws.outputs[s].enabled)
                    for (const auto& r : ws.outputs[s].regions) if (r.output == int(o)) painter.draw_region(targets_[s], r, t.w, t.h);
        if (out.test_pattern) {
            // Testbild: rutnät, färgfält och mittkors, för att rikta projektorer.
            const float bars[8][4] = {{1,1,1,1},{1,1,0,1},{0,1,1,1},{0,1,0,1},{1,0,1,1},{1,0,0,1},{0,0,1,1},{0,0,0,1}};
            const float bw = float(t.w) / 8.0f;
            for (int b = 0; b < 8; ++b) painter.fill(bw * float(b), float(t.h) * 0.35f, bw + 1, float(t.h) * 0.3f, bars[b], t.w, t.h);
            const float grid[4] = {0.5f, 0.5f, 0.5f, 1.0f}, cross[4] = {1, 0.25f, 0.2f, 1};
            for (int x = 0; x <= 16; ++x) painter.fill(float(t.w) * float(x) / 16.0f - 1, 0, 2, float(t.h), grid, t.w, t.h);
            for (int y = 0; y <= 9; ++y) painter.fill(0, float(t.h) * float(y) / 9.0f - 1, float(t.w), 2, grid, t.w, t.h);
            painter.fill(float(t.w) / 2 - 2, 0, 4, float(t.h), cross, t.w, t.h);
            painter.fill(0, float(t.h) / 2 - 2, float(t.w), 4, cross, t.w, t.h);
            // Virtuell utgång: ram runt varje område, så att skarvarna går att rikta.
            const float frame[4] = {1, 0.75f, 0.1f, 1};
            for (const auto& r : out.regions) {
                const float x = float(r.x), y = float(r.y), w = float(r.w), h = float(r.h), n = 4;
                painter.fill(x, y, w, n, frame, t.w, t.h);
                painter.fill(x, y + h - n, w, n, frame, t.w, t.h);
                painter.fill(x, y, n, h, frame, t.w, t.h);
                painter.fill(x + w - n, y, n, h, frame, t.w, t.h);
            }
        }
        auto draw = [&](const Item& it, float amount, bool add) {
            const show::Cue& c = *it.inst->cue;
            const Picture& p = it.layer->pic;
            float w = float(p.shown_width()), h = float(p.shown_height());
            const float ow = float(t.w), oh = float(t.h);
            switch (c.fit) {
                case show::Fit::Fit: { const float s = std::min(ow / w, oh / h); w *= s; h *= s; break; }
                case show::Fit::Fill: { const float s = std::max(ow / w, oh / h); w *= s; h *= s; break; }
                case show::Fit::Stretch: w = ow; h = oh; break;
                case show::Fit::Native: break;
            }
            const show::Instance& in = *it.inst;
            show::SlideBox slide;
            const bool sliding = in.slideshow && c.type != show::CueType::Text;     // en text i ett bildspel ligger där den ställts
            if (sliding) {
                const double len = in.action_length();
                show::Slide s;
                s.picture = double(p.shown_width()) / p.shown_height();
                s.mate = in.mate;
                s.slot = in.slot;
                s.seed = in.slide;
                s.progress = len > 0 ? in.elapsed(engine.now()) / len : 0;
                slide = show::slide_box(s, in.slide_fit, c.type == show::CueType::Image ? in.slide_zoom : 0, out.width, out.height);
                w = float(slide.w);
                h = float(slide.h);
            }
            if (c.type == show::CueType::Text && c.fit != show::Fit::Native) { w = float(p.width); h = float(p.height); }
            w *= float(it.inst->live.scale);
            h *= float(it.inst->live.scale);
            Quad q;
            q.w = w;
            q.h = h;
            q.x = (ow - w) * 0.5f + float(slide.x) * float(it.inst->live.scale) + float(it.inst->live.pos_x);
            q.y = (oh - h) * 0.5f + float(slide.y) * float(it.inst->live.scale) - float(it.inst->live.pos_y);
            q.soft = sliding;
            q.rotation = float(it.inst->live.rotation);
            q.opacity = float(it.inst->out_opacity) * amount;
            painter.draw(p, q, t.w, t.h, add);
            ++drawn_;
        };
        // Ett lager i taget. Mitt i en övergång blandas det gamla och det nya för sig, i ett eget bildmål. Då blir det varken
        // mörkare halvvägs eller en kant där bilderna är olika stora eller genomskinliga.
        std::vector<Item> layer;
        for (size_t from = 0, to = 0; from < items.size(); from = to) {
            layer.clear();
            bool mixing = false;
            for (; to < items.size() && items[to].inst->cue->layer == items[from].inst->cue->layer; ++to) {
                if (items[to].inst->cue->output != int(o) || !items[to].layer->pic.valid) continue;
                layer.push_back(items[to]);
                mixing = mixing || items[to].inst->mix < 1;
            }
            size_t k = 0;
            // Det som ligger underst i lagret och inte ersätts är inte med i övergången.
            for (; k < layer.size() && (!mixing || (!layer[k].inst->leaving_to && layer[k].inst->mix >= 1)); ++k) draw(layer[k], 1, false);
            if (k == layer.size()) continue;
            painter.ensure_target(mix_[o], t.w, t.h);
            glBindFramebuffer(GL_FRAMEBUFFER, mix_[o].fbo);
            glViewport(0, 0, t.w, t.h);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            for (size_t first = k; k < layer.size(); ++k) {
                const float x = float(layer[k].inst->mix);
                // Två bilder bredvid varandra i ett bildspel är en och samma övergång.
                const bool with_last = k > first && layer[k].inst->slide && layer[k].inst->slide == layer[k - 1].inst->slide;
                if (x < 1 && !with_last) painter.dim(1 - x, t.w, t.h);
                draw(layer[k], x, x < 1);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glViewport(0, 0, t.w, t.h);
            painter.draw_target(mix_[o], t.w, t.h);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (query_ok_) { glEndQuery(GL_TIME_ELAPSED); query_turn_ ^= 1; }
    delay(ws);
    uploaded_ = 0;
    for (auto& [k, l] : layers_) uploaded_ += l.pic.upload_bytes;
}

void Outputs::free_delayed(Delayed& d) {
    for (auto& t : d.slots) painter.free_target(t);
    d = Delayed{};
}

const Painter::Target& Outputs::sent(size_t o) const {
    if (o < delayed_.size() && delayed_[o].shown >= 0) return delayed_[o].slots[size_t(delayed_[o].shown)];
    return targets_[o];
}

// Sparar bilden som just ritades för utgångar med fördröjning, och väljer den som ska skickas ut nu.
void Outputs::delay(show::Workspace& ws) {
    for (size_t o = ws.outputs.size(); o < delayed_.size(); ++o) free_delayed(delayed_[o]);
    delayed_.resize(ws.outputs.size());
    const double now = double(SDL_GetPerformanceCounter()) / double(SDL_GetPerformanceFrequency());
    for (size_t o = 0; o < ws.outputs.size(); ++o) {
        const show::Output& out = ws.outputs[o];
        const Painter::Target& t = targets_[o];
        Delayed& d = delayed_[o];
        if (d.shown >= 0 && (out.delay_ms <= 0 || out.stage || !out.enabled || d.w != t.w || d.h != t.h)) free_delayed(d);
        if (out.delay_ms <= 0 || out.stage || !out.enabled || !t.fbo) continue;
        d.w = t.w;
        d.h = t.h;
        // Högst 1 GB per utgång: en halv sekund i 4K och 60 bilder per sekund. Räcker det inte sparas var annan bild.
        const int most = int((int64_t(1) << 30) / (int64_t(t.w) * t.h * 4));
        const int slot = d.line.push(now, out.delay_ms / 1000, most);
        if (slot >= 0) {
            d.slots.resize(std::max(d.slots.size(), size_t(slot) + 1));
            painter.ensure_target(d.slots[size_t(slot)], t.w, t.h);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, t.fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, d.slots[size_t(slot)].fbo);
            glBlitFramebuffer(0, 0, t.w, t.h, 0, 0, t.w, t.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        d.shown = d.line.show(now, out.delay_ms / 1000);
        // Efter en sänkning finns det platser över: lämna tillbaka minnet, men behåll de två som används härnäst.
        const auto& free = d.line.free_slots();
        for (size_t i = 0; i + 2 < free.size(); ++i) if (d.slots[size_t(free[i])].fbo) painter.free_target(d.slots[size_t(free[i])]);
    }
}

void Outputs::set_live(bool live) {
    live_ = live;
    if (!live) close_windows();       // NDI och DeckLink följer med i nästa send()
}

double Outputs::speed_test(const media::FramePtr& f, int n) {
    if (!f || n <= 0) {
        for (auto& p : speed_) p.release();
        speed_.clear();
        painter.free_target(speed_target_);
        speed_target_ = Painter::Target{};
        return 0;
    }
    if (int(speed_.size()) < n) speed_.resize(size_t(n));
    painter.ensure_target(speed_target_, 3840, 2160);
    glFinish();
    const auto t = std::chrono::steady_clock::now();
    copies_.clear();
    for (int i = 0; i < n; ++i) speed_[size_t(i)].begin_upload(*f, copies_);
    copy_pool_.run(copies_);
    glBindFramebuffer(GL_FRAMEBUFFER, speed_target_.fbo);
    glViewport(0, 0, 3840, 2160);
    for (int i = 0; i < n; ++i) {
        speed_[size_t(i)].end_upload(*f);
        Quad q;
        q.w = 3840;
        q.h = 2160;
        painter.draw(speed_[size_t(i)], q, 3840, 2160);
    }
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

GLuint Outputs::still(const media::VideoFrame* f, int w, int h) {
    if (f) still_.upload(*f);
    if (!still_.valid || still_.width <= 0 || still_.height <= 0) return 0;
    if (f || still_target_.w != w || still_target_.h != h) {
        painter.ensure_target(still_target_, w, h);
        glBindFramebuffer(GL_FRAMEBUFFER, still_target_.fbo);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        const float k = std::min(float(w) / float(still_.width), float(h) / float(still_.height));
        Quad q;
        q.w = float(still_.width) * k;
        q.h = float(still_.height) * k;
        q.x = (float(w) - q.w) / 2;
        q.y = (float(h) - q.h) / 2;
        painter.draw(still_, q, w, h);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    return still_target_.tex;
}

void Outputs::clear_still() {
    still_.release();
    still_ = Picture{};
    painter.free_target(still_target_);
    still_target_ = Painter::Target{};
}

GLuint Outputs::preview(size_t o) const { return o < targets_.size() ? targets_[o].tex : 0; }
int Outputs::preview_w(size_t o) const { return o < targets_.size() ? targets_[o].w : 0; }
int Outputs::preview_h(size_t o) const { return o < targets_.size() ? targets_[o].h : 0; }

bool Outputs::read_pixels(size_t o, std::vector<uint8_t>& rgba, int& w, int& h) {
    if (o >= targets_.size() || !targets_[o].fbo) return false;
    const Painter::Target& t = sent(o);
    w = t.w;
    h = t.h;
    rgba.resize(size_t(w) * h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // Raderna kommer nerifrån och upp.
    for (int y = 0; y < h / 2; ++y)
        std::swap_ranges(rgba.begin() + ptrdiff_t(size_t(y) * w * 4), rgba.begin() + ptrdiff_t(size_t(y + 1) * w * 4),
                         rgba.begin() + ptrdiff_t(size_t(h - 1 - y) * w * 4));
    return true;
}

void Outputs::close_windows() {
    for (auto& w : wins_) close_window(w);
    wins_.clear();
}

bool Outputs::owns_window(Uint32 id) const {
    for (const auto& w : wins_) if (w.window && SDL_GetWindowID(w.window) == id) return true;
    return false;
}

void Outputs::on_window_closed(Uint32 id) {
    for (auto& w : wins_)
        if (w.window && SDL_GetWindowID(w.window) == id) close_window(w);
}

int Outputs::open_windows() const {
    int n = 0;
    for (const auto& w : wins_) n += w.window != nullptr;
    return n;
}

double Outputs::output_fps(size_t o) const { return o < wins_.size() ? wins_[o].fps : 0; }

void Outputs::close_window(Win& w) {
    w.presenter.reset(); // före fönstret, som den visar i
    if (w.window) SDL_DestroyWindow(w.window);
    w.window = nullptr;
}

void Outputs::present(show::Workspace& ws, bool vsync) {
    if (!live_) return;
    SDL_Window* control = SDL_GL_GetCurrentWindow();
    const auto disp = displays();
    wins_.resize(ws.outputs.size());
    bool first_synced = false;
    for (size_t o = 0; o < ws.outputs.size(); ++o) {
        const show::Output& out = ws.outputs[o];
        Win& w = wins_[o];
        const bool want = out.enabled && out.display >= 0;
        const int d = std::clamp(out.display, 0, std::max(0, int(disp.size()) - 1));
        const bool on_other_display = out.display < int(disp.size()) && out.display != 0;
        const bool fullscreen = out.fullscreen && on_other_display;
        if (!want) {
            if (w.window) close_window(w);
            continue;
        }
        if (w.window && (w.display != d || w.fullscreen != fullscreen)) close_window(w);
        if (!w.window) {
            const DisplayInfo& di = disp.empty() ? DisplayInfo{0, "", 0, 0, 1280, 720, 60} : disp[size_t(d)];
            Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_ALLOW_HIGHDPI;
            int x, y, ww, wh;
            if (fullscreen) {
                // Kantlöst fönster som täcker hela skärmen: snabbt att byta, ingen lägesväxling.
                flags |= SDL_WINDOW_BORDERLESS;
                x = di.x; y = di.y; ww = di.w; wh = di.h;
            } else {
                flags |= SDL_WINDOW_RESIZABLE;
                ww = 960; wh = int(960.0 * out.height / std::max(1, out.width));
                x = di.x + 60 + int(o) * 40; y = di.y + 80 + int(o) * 40;
            }
            // Kontrollfönstret behåller tangentbordet, både när bilden kommer upp och när någon klickar på den.
            if (fullscreen) SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "1");
            w.window = SDL_CreateWindow(("WL Cue - " + out.name).c_str(), x, y, ww, wh, flags);
            if (fullscreen) { SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "0"); keep_inactive(w.window); }
            ui::set_window_icon(w.window);
            w.presenter = std::make_unique<WindowPresenter>();
            w.display = d;
            w.fullscreen = fullscreen;
            #if !defined(__APPLE__)                  // på Mac har keep_inactive redan lagt fönstret ännu högre, över menyraden
            if (w.window && fullscreen) SDL_SetWindowAlwaysOnTop(w.window, SDL_TRUE);
#endif
        } else {
            SDL_SetWindowTitle(w.window, ("WL Cue - " + out.name).c_str());
        }
        if (!w.window || o >= targets_.size()) continue;
        SDL_GL_MakeCurrent(w.window, ctx_);
        // Bara den första utgången väntar på skärmen, annars skulle varje fönster vänta i tur och ordning.
        const bool wait = vsync && !first_synced;
        first_synced = first_synced || vsync;
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(w.window, &dw, &dh);
        const Painter::Target& t = sent(o);
        const GLuint screen = w.presenter->begin(w.window, dw, dh);
        glBindFramebuffer(GL_FRAMEBUFFER, screen);
        glViewport(0, 0, dw, dh);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        // Behåll utgångens bildformat i fönstret.
        const float s = std::min(float(dw) / float(t.w), float(dh) / float(t.h));
        const int bw = int(std::lround(float(t.w) * s)), bh = int(std::lround(float(t.h) * s));
        const int bx = (dw - bw) / 2, by = (dh - bh) / 2;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, t.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, screen);
        glBlitFramebuffer(0, 0, t.w, t.h, bx, by, bx + bw, by + bh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        w.presenter->end(w.window, wait);
        ++w.frames;
        const Uint64 now = SDL_GetTicks64();
        if (now - w.last_tick >= 1000) {
            w.fps = double(w.frames - w.last_frames) * 1000.0 / double(now - w.last_tick);
            w.last_frames = w.frames;
            w.last_tick = now;
        }
    }
    for (size_t o = ws.outputs.size(); o < wins_.size(); ++o) close_window(wins_[o]);
    wins_.resize(ws.outputs.size());
    if (control) SDL_GL_MakeCurrent(control, ctx_);
}

// ---------- NDI och DeckLink ----------

const io::VideoSink* Outputs::sink(size_t o, Kind k) const { return o < sinks_.size() ? sinks_[o][k].sink.get() : nullptr; }

void Outputs::close_sink(SinkSlot& s) {
    s.sink.reset(); // väntar tills mottagarens tråd är klar
    if (s.tap && mixer_) mixer_->remove_tap(s.tap);
    s.tap.reset();
    s.tapped = false;
    s.blank.reset();
    s.config.clear();
    for (auto& b : s.rb.slots) {
        if (b.fence) glDeleteSync(b.fence);
        if (b.buf) glDeleteBuffers(1, &b.buf);
    }
    painter.free_target(s.rb.target);
    s.rb = Readback{};
}

void Outputs::close_sinks() {
    for (auto& o : sinks_) for (int k = 0; k < KINDS; ++k) close_sink(o[size_t(k)]);
    sinks_.clear();
}

// Hämtar bilder som grafikkortet är klart med. make_room: vänta in den äldsta om alla buffertar är upptagna.
void Outputs::fetch(Readback& rb, io::VideoSink* sink, bool make_room, std::vector<Fetched>& out) {
    while (rb.count > 0) {
        Readback::Slot& b = rb.slots[rb.head];
        const bool must = make_room && rb.count == 3;
        const GLenum r = glClientWaitSync(b.fence, GL_SYNC_FLUSH_COMMANDS_BIT, must ? GLuint64(1000000000) : 0);
        if (r == GL_TIMEOUT_EXPIRED && !must) return;
        glDeleteSync(b.fence);
        b.fence = nullptr;
        rb.head = (rb.head + 1) % 3;
        --rb.count;
        std::shared_ptr<io::SinkFrame> f;
        for (auto& p : rb.pool) if (p.use_count() == 1) { f = p; break; }
        if (!f) { f = std::make_shared<io::SinkFrame>(); rb.pool.push_back(f); }
        f->width = b.w;
        f->height = b.h;
        f->alpha = b.alpha;
        const size_t size = size_t(b.w) * size_t(b.h) * 4;
        f->bgra.resize(size);
        glBindBuffer(GL_COPY_READ_BUFFER, b.buf);
        const void* src = glMapBufferRange(GL_COPY_READ_BUFFER, 0, GLsizeiptr(size), GL_MAP_READ_BIT);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        if (!src) continue;
        copies_.push_back({f->bgra.data(), src, size});
        out.push_back({&rb, &b, f, sink});
    }
}

void Outputs::read_back(SinkSlot& s, const Painter::Target& src, bool alpha, bool straight) {
    Readback& rb = s.rb;
    if (rb.count == 3) return;
    const int w = s.sink->width() > 0 ? s.sink->width() : src.w, h = s.sink->height() > 0 ? s.sink->height() : src.h;
    painter.ensure_target(rb.target, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, rb.target.fbo);
    painter.draw_for_readback(src, w, h, alpha && straight);
    Readback::Slot& b = rb.slots[(rb.head + rb.count) % 3];
    if (!b.buf) glGenBuffers(1, &b.buf);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, b.buf);
    const GLsizeiptr size = GLsizeiptr(w) * h * 4;
    if (b.cap != size) { glBufferData(GL_PIXEL_PACK_BUFFER, size, nullptr, GL_STREAM_READ); b.cap = size; }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    b.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    b.w = w;
    b.h = h;
    b.alpha = alpha;
    ++rb.count;
}

// Helt genomskinlig med key/fill, annars utgångens bakgrundsfärg.
void Outputs::send_blank(SinkSlot& s, const show::Output& out) {
    Readback& rb = s.rb;
    for (; rb.count > 0; --rb.count, rb.head = (rb.head + 1) % 3) { // bilder från när utgångarna var live
        glDeleteSync(rb.slots[rb.head].fence);
        rb.slots[rb.head].fence = nullptr;
    }
    const int w = s.sink->width() > 0 ? s.sink->width() : out.width, h = s.sink->height() > 0 ? s.sink->height() : out.height;
    uint8_t px[4] = {0, 0, 0, 0};
    if (!out.has_alpha()) {
        for (int c = 0; c < 3; ++c) px[c] = uint8_t(std::lround(std::clamp(out.background[2 - c], 0.0f, 1.0f) * 255));
        px[3] = 255;
    }
    if (s.blank && s.blank->width == w && s.blank->height == h && !std::memcmp(s.blank->bgra.data(), px, 4)) return;
    auto f = std::make_shared<io::SinkFrame>();
    f->width = w;
    f->height = h;
    f->alpha = out.has_alpha();
    f->bgra.resize(size_t(w) * size_t(h) * 4);
    for (size_t i = 0; i < f->bgra.size(); i += 4) std::memcpy(&f->bgra[i], px, 4);
    s.blank = f;
    s.sink->submit(f);
}

void Outputs::send(show::Workspace& ws, audio::Mixer& mixer) {
    mixer_ = &mixer;
    for (size_t o = ws.outputs.size(); o < sinks_.size(); ++o) for (int k = 0; k < KINDS; ++k) close_sink(sinks_[o][size_t(k)]);
    sinks_.resize(ws.outputs.size());
    const Uint64 now = SDL_GetTicks64();
    // Starta och stoppa. Först stoppas allt som ska bort, så att ett kort eller ett namn kan flyttas mellan utgångar.
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t o = 0; o < ws.outputs.size(); ++o) {
            const show::Output& out = ws.outputs[o];
            if (!sinks_[o]) sinks_[o] = std::make_unique<SinkSlot[]>(KINDS);
            for (int k = 0; k < KINDS; ++k) {
                SinkSlot& s = sinks_[o][size_t(k)];
                std::string want;
                if (live_ && out.enabled && k == NDI && out.ndi && !out.ndi_name.empty()) want = "ndi|" + out.ndi_rate + "|" + (out.send_audio ? "a|" : "-|") + out.ndi_name;
                if (out.enabled && k == DECKLINK && !out.decklink.empty())
                    want = "decklink|" + out.decklink_mode + "|" + std::to_string(int(out.key)) + (out.send_audio ? "|a|" : "|-|") + out.decklink;
                if (want != s.wanted) { s.wanted = want; s.wanted_since = now; }
                if (want == s.config) continue;
                // Vänta tills man har skrivit klart namnet, i stället för att starta om för varje bokstav.
                if (s.sink && !want.empty() && now - s.wanted_since < 700) continue;
                if (pass == 0) { close_sink(s); continue; }
                if (s.sink) continue;
                const show::FrameRate rate = show::frame_rate(out.ndi_rate);
                if (out.send_audio) {
                    // Ljudet mixas innan det hörs, och bilden följer det som hörs. Avläsningen tar ytterligare ungefär en bild.
                    const double delay = mixer.latency_ms() / 1000.0 + (k == NDI ? 2.0 * rate.d / rate.n : 0.03);
                    s.tap_delay = delay;
                    s.tap = std::make_shared<audio::AudioTap>(int(delay * audio::AudioTap::RATE));
                }
                if (k == NDI) {
                    s.sink = io::make_ndi_sink({out.ndi_name, rate.n, rate.d, s.tap});
                } else {
                    s.sink = io::make_decklink_sink({out.decklink, out.decklink_mode,
                        out.key == show::KeyOut::External ? io::KeyMode::External : out.key == show::KeyOut::Internal ? io::KeyMode::Internal : io::KeyMode::Off, s.tap});
                }
                s.config = want;
            }
        }
    }
    // Ljudet följer bilden: tyst när utgångarna inte är live.
    for (auto& o : sinks_) for (int k = 0; k < KINDS; ++k) {
        SinkSlot& s = o[size_t(k)];
        if (!s.tap || s.tapped == live_) continue;
        if (live_) mixer.add_tap(s.tap); else mixer.remove_tap(s.tap);
        s.tapped = live_;
    }
    if (!live_) {
        for (size_t o = 0; o < ws.outputs.size(); ++o)
            for (int k = 0; k < KINDS; ++k) if (sinks_[o][size_t(k)].sink) send_blank(sinks_[o][size_t(k)], ws.outputs[o]);
        return;
    }
    // Hämta färdiga bilder (alla kopieringar parallellt) och lämna dem till mottagarna.
    std::vector<Fetched> done;
    copies_.clear();
    for (auto& o : sinks_) for (int k = 0; k < KINDS; ++k) if (o[size_t(k)].sink) fetch(o[size_t(k)].rb, o[size_t(k)].sink.get(), true, done);
    if (!done.empty()) {
        copy_pool_.run(copies_);
        for (auto& f : done) {
            glBindBuffer(GL_COPY_READ_BUFFER, f.slot->buf);
            glUnmapBuffer(GL_COPY_READ_BUFFER);
            f.sink->submit(f.frame);
        }
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
    }
    // Börja läsa tillbaka den bild som just ritades.
    for (size_t o = 0; o < ws.outputs.size() && o < targets_.size(); ++o) {
        const show::Output& out = ws.outputs[o];
        for (int k = 0; k < KINDS; ++k) {
            SinkSlot& s = sinks_[o][size_t(k)];
            if (s.tap) s.tap->set_delay(int((s.tap_delay + out.delay_ms / 1000) * audio::AudioTap::RATE)); // ljudet följer bilden
            s.blank.reset();
            if (s.sink && s.sink->running()) read_back(s, sent(o), out.has_alpha(), k == NDI ? out.ndi_straight : out.key_straight);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

const io::VideoSink* Outputs::clock() const {
    if (!live_ || open_windows() > 0) return nullptr;
    for (Kind k : {DECKLINK, NDI}) for (const auto& o : sinks_) if (o && o[k].sink && o[k].sink->running()) return o[k].sink.get();
    return nullptr;
}

bool Outputs::paced() const { return clock() != nullptr; }

void Outputs::pace() {
    if (auto* s = const_cast<io::VideoSink*>(clock())) s->wait_tick(pace_seen_, std::chrono::milliseconds(60));
}

}
