#include "ui/clip_view.h"
#include "ui/theme.h"
#include "media/audio_source.h"
#include "media/video_source.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace ui {
namespace {

ImU32 u32(ImVec4 c, float a = 1) { c.w *= a; return ImGui::ColorConvertFloat4ToU32(c); }

std::string clock_text(double s) {
    char buf[32];
    s = std::max(0.0, s);
    std::snprintf(buf, sizeof buf, "%d:%05.2f", int(s / 60), std::floor(std::fmod(s, 60.0) * 100) / 100);
    return buf;
}

// ---------- vågformen ----------

struct Wave {
    static constexpr int N = 2000;
    std::vector<float> peak = std::vector<float>(N);
    std::atomic<int> filled{0};          // så många är klara
    std::string file;
    int track = 0;
    double duration = 0;
};

// Läser igenom ljudet en gång per fil, i en egen tråd. Spelar något går det långsammare, så att disken räcker till det.
class Waves {
public:
    std::shared_ptr<Wave> get(const std::string& file, int track, double duration, bool busy) {
        busy_ = busy;
        const std::string key = file + "|" + std::to_string(track) + "|" + std::to_string(duration);
        std::lock_guard<std::mutex> l(m_);
        auto& w = all_[key];
        if (!w) {
            w = std::make_shared<Wave>();
            w->file = file;
            w->track = track;
            w->duration = duration;
            todo_.push_front(w);                 // den som visas nu först
            if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
            cv_.notify_one();
        }
        return w;
    }
    void stop() {
        { std::lock_guard<std::mutex> l(m_); quit_ = true; }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

private:
    void work() {
        for (;;) {
            std::shared_ptr<Wave> w;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [&] { return quit_ || !todo_.empty(); });
                if (quit_) return;
                w = todo_.front();
                todo_.pop_front();
            }
            media::AudioSource a;
            std::string error;
            const double total = w->duration * media::AudioSource::RATE;
            if (total < 1 || !a.open(w->file, w->track, error)) { w->filled = Wave::N; continue; }
            a.set_range(0, 0, 1);
            a.prepare();
            std::vector<float> buf(4800 * 2);
            int64_t at = 0;
            while (!quit_) {
                const int n = a.read(buf.data(), 4800);
                if (!n) {
                    if (a.finished()) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                for (int i = 0; i < n; ++i) {
                    const int b = std::min(Wave::N - 1, int(double(at + i) * Wave::N / total));
                    w->peak[size_t(b)] = std::max({w->peak[size_t(b)], std::fabs(buf[size_t(i) * 2]), std::fabs(buf[size_t(i) * 2 + 1])});
                }
                at += n;
                w->filled = std::max(w->filled.load(), std::min(Wave::N - 1, int(double(at) * Wave::N / total)));
                if (busy_) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            w->filled = Wave::N;
        }
    }
    std::map<std::string, std::shared_ptr<Wave>> all_;
    std::deque<std::shared_ptr<Wave>> todo_;
    std::mutex m_;
    std::condition_variable cv_;
    std::thread thread_;
    std::atomic<bool> quit_{false}, busy_{false};
};
Waves waves;

// ---------- bilden av platsen ----------

class Stills {
public:
    void ask(const std::string& file, double at, bool light) {
        std::lock_guard<std::mutex> l(m_);
        if (file == file_ && std::abs(at - at_) < 0.001) return;
        file_ = file;
        at_ = at;
        light_ = light;
        ++wanted_;
        if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
        cv_.notify_one();
    }
    media::FramePtr take() { std::lock_guard<std::mutex> l(m_); return std::move(frame_); }
    void stop() {
        { std::lock_guard<std::mutex> l(m_); quit_ = true; }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

private:
    void work() {
        std::unique_ptr<media::VideoSource> v;
        std::string open;
        bool opened_light = false;
        uint64_t done = 0;
        for (;;) {
            std::string file;
            double at;
            bool light;
            {
                std::unique_lock<std::mutex> l(m_);
                // Den som inte har behövts på en stund stängs, så att den inte håller minne under visningen.
                if (!cv_.wait_for(l, std::chrono::seconds(5), [&] { return quit_ || wanted_ != done; })) { l.unlock(); v.reset(); open.clear(); continue; }
                if (quit_) return;
                done = wanted_;
                light = light_;
                file = file_;
                at = at_;
            }
            std::string error;
            if (file != open || light != opened_light || !v) {
                v = std::make_unique<media::VideoSource>();
                if (light) v->set_light();
                opened_light = light;
                open = file;
                if (file.empty() || !v->open(file, error)) { v.reset(); continue; }
            }
            v->set_range(at, 0, 1);
            v->prepare();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(light ? 15 : 4);
            media::FramePtr f;
            while (!quit_ && !(light && wanted_ != done) && !(f = v->frame_at(0)) && !v->finished(1e9) && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            v->stop();
            std::lock_guard<std::mutex> l(m_);
            if (f && file == file_) frame_ = std::move(f);
        }
    }
    std::string file_;
    double at_ = -1;
    std::atomic<uint64_t> wanted_{0};
    bool light_ = false;
    media::FramePtr frame_;
    std::mutex m_;
    std::condition_variable cv_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
};
Stills stills;

uint32_t marker_cue = 0;                 // cuen som visas, och platsen i den
double marker = 0;
double wheel_time = -1;                  // spolat med hjulet: hoppa när det har stannat

}

double clip_position(uint32_t id) { return id == marker_cue ? marker : -1; }
void clip_shutdown() { waves.stop(); stills.stop(); }

bool draw_clip(App& app, show::Cue& c, double duration, float height, bool& editing) {
    const float s = app.ui_scale;
    show::Engine& eng = *app.engine;
    const double end = c.out > c.in ? std::min(c.out, duration) : duration;
    const double lap = std::max(0.01, end - c.in);
    double& sound_in = c.type == show::CueType::Audio ? c.fade_in : c.sound_in;
    if (marker_cue != c.id) { marker_cue = c.id; marker = c.in; wheel_time = -1; }
    marker = std::clamp(marker, std::min(c.in, end), end);
    const show::InstancePtr playing = eng.latest(c.id);
    const bool busy = !eng.instances().empty();

    enum class Grab { None, Scrub, In, Out, FadeIn, FadeOut };
    static Grab grab = Grab::None;
    static uint32_t still_cue = 0;
    const bool video = c.type == show::CueType::Video;
    if (video) {
        // Bilden, till vänster om vågformen. Följer platsen man spolar till, inte det som spelar.
        static std::string still_file;
        const media::FramePtr f = stills.take();
        if (still_cue != c.id || still_file != c.file) { app.outputs.clear_still(); still_cue = c.id; still_file = c.file; }
        const float w = std::round(height * 16 / 9);
        const GLuint tex = app.outputs.still(f.get(), int(w * 2), int(height * 2));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w, p.y + height), IM_COL32(0, 0, 0, 255), 3 * s);
        if (tex) ImGui::Image(ImTextureID(intptr_t(tex)), ImVec2(w, height), ImVec2(0, 1), ImVec2(1, 0));
        else ImGui::Dummy(ImVec2(w, height));
        ImGui::SameLine(0, 8 * s);
    }

    const float width = std::max(100 * s, ImGui::GetContentRegionAvail().x);
    ImGui::InvisibleButton("clip", ImVec2(width, height));
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
    const bool hover = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const ImVec2 mouse = ImGui::GetMousePos();
    const float x0 = a.x + 5 * s, w = width - 10 * s;
    auto x_of = [&](double t) { return x0 + float(std::clamp(t / duration, 0.0, 1.0)) * w; };
    const double at = std::clamp(double(mouse.x - x0) / w, 0.0, 1.0) * duration;
    const double fade_l = std::min(sound_in, lap), fade_r = std::min(c.sound_out, lap);

    // Övre halvan: toningens handtag. Nedre halvan: start och slut. Annars spolas klippet.
    auto near_to = [&](double t) { return std::abs(mouse.x - x_of(t)) <= 7 * s; };
    const bool top = mouse.y < a.y + height * 0.45f;
    Grab over = Grab::Scrub;
    if (top && near_to(c.in + fade_l)) over = Grab::FadeIn;
    else if (top && near_to(end - fade_r)) over = Grab::FadeOut;
    else if (!top && near_to(c.in)) over = Grab::In;
    else if (!top && near_to(end)) over = Grab::Out;
    if (ImGui::IsItemActivated()) {
        grab = over;
        if (grab != Grab::Scrub) app.checkpoint();
    }
    bool changed = false;
    double jump = -1;
    editing = active && grab != Grab::Scrub;
    if (active) {
        const double least = std::min(0.05, duration / 2);
        switch (grab) {
            case Grab::Scrub: marker = std::clamp(at, c.in, end); wheel_time = -1; break;
            case Grab::In: c.in = std::clamp(at, 0.0, end - least); marker = c.in; changed = true; break;
            case Grab::Out: {
                const double t = std::clamp(at, c.in + least, duration);
                c.out = t >= duration - 0.001 ? 0 : t;
                marker = t;
                changed = true;
                break;
            }
            case Grab::FadeIn: sound_in = std::clamp(at - c.in, 0.0, lap - fade_r); changed = true; break;
            case Grab::FadeOut: c.sound_out = std::clamp(end - at, 0.0, lap - fade_l); changed = true; break;
            case Grab::None: break;
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (grab == Grab::Scrub && playing) jump = marker;
        if (grab != Grab::Scrub) { changed = true; editing = false; }   // läs in cuen igen nu när det är klart
        grab = Grab::None;
    }

    // Var det spelar, och hur långt in i varvet
    double play_at = -1, laps = 0;
    if (playing) {
        const double going = eng.seeking(*playing), e = going >= 0 ? going : playing->elapsed(eng.now());
        laps = std::floor(e / lap);
        if (c.loops > 0) laps = std::min(laps, double(c.loops - 1));
        play_at = std::min(c.in + e - laps * lap, end);
    }
    if (playing && !active && wheel_time < 0) marker = play_at;

    // Hjulet (eller två fingrar) spolar. Spelar cuen hoppar den dit när hjulet har stannat.
    const ImGuiIO& io = ImGui::GetIO();
    const float wheel = std::abs(io.MouseWheelH) > std::abs(io.MouseWheel) ? -io.MouseWheelH : -io.MouseWheel;
    if (hover && !active && wheel != 0) {
        marker = std::clamp(marker + double(wheel) * std::clamp(duration / 200, 0.04, 5.0), c.in, end);
        wheel_time = ImGui::GetTime();
    }
    if (wheel_time >= 0 && ImGui::GetTime() - wheel_time > 0.25) {
        if (playing) jump = marker;
        wheel_time = -1;
    }
    if (jump >= 0 && playing) eng.seek(playing, laps * lap + jump - c.in);
    const bool scrubbing = (active && grab != Grab::FadeIn && grab != Grab::FadeOut) || wheel_time >= 0;
    // Spelar något läses bilden först när markören har stått still en stund, så att det som spelar inte tappar bilder.
    static double shown_marker = -1, moved = 0;
    if (marker != shown_marker) { shown_marker = marker; moved = ImGui::GetTime(); }
    if (video && (!playing || scrubbing) && (!busy || ImGui::GetTime() - moved > 0.15)) stills.ask(c.file, std::min(marker, std::max(0.0, duration - 0.08)), busy);

    // ---------- rita ----------
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, IM_COL32(20, 22, 25, 255), 3 * s);
    dl->PushClipRect(a, b, true);
    const auto wave = waves.get(c.file, c.audio_track, duration, busy);
    const float mid = (a.y + b.y) / 2, half = height / 2 - 4 * s;
    auto fade_at = [&](double t) {
        double g = 1;
        if (fade_l > 0) g = std::min(g, show::apply_curve(show::Curve::SCurve, (t - c.in) / fade_l));
        if (fade_r > 0) g = std::min(g, show::apply_curve(show::Curve::SCurve, (end - t) / fade_r));
        return float(g);
    };
    const int filled = wave->filled, columns = int(w);
    for (int k = 0; k < columns; ++k) {
        const int from = int(int64_t(k) * Wave::N / columns), to = std::max(from + 1, int(int64_t(k + 1) * Wave::N / columns));
        if (from >= filled) break;
        float v = 0;
        for (int n = from; n < std::min(to, Wave::N); ++n) v = std::max(v, wave->peak[size_t(n)]);
        const double t = (k + 0.5) / columns * duration;
        const bool in_use = t >= c.in && t <= end;
        const float h = std::max(0.5f, std::sqrt(std::min(1.0f, v)) * half * (in_use ? fade_at(t) : 1));
        dl->AddRectFilled(ImVec2(x0 + float(k), mid - h), ImVec2(x0 + float(k) + 1, mid + h), u32(color::accent, in_use ? 0.75f : 0.2f));
    }
    if (filled < Wave::N) dl->AddText(ImVec2(a.x + 10 * s, b.y - ImGui::GetTextLineHeight() - 3 * s), u32(color::muted), "Reading the sound…");
    const float xi = x_of(c.in), xo = x_of(end);
    dl->AddRectFilled(a, ImVec2(xi, b.y), IM_COL32(0, 0, 0, 120));
    dl->AddRectFilled(ImVec2(xo, a.y), b, IM_COL32(0, 0, 0, 120));
    // Toningen som en linje, och handtagen
    auto level_line = [&](double t0, double t1) {
        ImVec2 pts[25];
        for (int n = 0; n < 25; ++n) { const double t = t0 + (t1 - t0) * n / 24; pts[n] = ImVec2(x_of(t), b.y - 4 * s - (height - 10 * s) * fade_at(t)); }
        dl->AddPolyline(pts, 25, u32(color::standby), 0, 1.5f * s);
    };
    if (fade_l > 0) level_line(c.in, c.in + fade_l);
    if (fade_r > 0) level_line(end - fade_r, end);
    auto handle = [&](double t, bool fade, Grab g) {
        const float x = x_of(t);
        const bool lit = (active ? grab : hover ? over : Grab::None) == g;
        if (fade) {
            dl->AddCircleFilled(ImVec2(x, a.y + 7 * s), (lit ? 6 : 4.5f) * s, u32(color::standby));
        } else {
            dl->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), u32(color::accent), 1.5f * s);
            dl->AddRectFilled(ImVec2(x - (lit ? 4 : 3) * s, b.y - 20 * s), ImVec2(x + (lit ? 4 : 3) * s, b.y), u32(color::accent), 2 * s);
        }
    };
    handle(c.in, false, Grab::In);
    handle(end, false, Grab::Out);
    handle(c.in + fade_l, true, Grab::FadeIn);
    handle(end - fade_r, true, Grab::FadeOut);
    if (play_at >= 0) dl->AddLine(ImVec2(x_of(play_at), a.y), ImVec2(x_of(play_at), b.y), u32(color::running), 2 * s);
    if (!playing || scrubbing) dl->AddLine(ImVec2(x_of(marker), a.y), ImVec2(x_of(marker), b.y), IM_COL32(255, 255, 255, 230), 1.5f * s);
    dl->PopClipRect();

    if (hover || active) {
        const Grab g = active ? grab : over;
        if (g != Grab::Scrub) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const double fi = std::min(sound_in, lap);
        if (g == Grab::FadeIn) ImGui::SetTooltip("Sound fade in  %.2f s", fi);
        else if (g == Grab::FadeOut) ImGui::SetTooltip("Sound fade out  %.2f s", c.sound_out);
        else if (g == Grab::In) ImGui::SetTooltip("Start at  %s", clock_text(c.in).c_str());
        else if (g == Grab::Out) ImGui::SetTooltip("End at  %s", clock_text(end).c_str());
        else if (active || wheel_time >= 0) ImGui::SetTooltip("%s", clock_text(marker).c_str());
        else ImGui::SetTooltip("%s%s", clock_text(at).c_str(), playing ? "\nDrag or scroll to move. The cue jumps there when you let go." : "\nDrag or scroll to look through the clip.");
    }
    return changed;
}

}
