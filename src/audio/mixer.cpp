#include "audio/mixer.h"
#include <SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace audio {

using Clock = std::chrono::steady_clock;

struct Mixer::Impl {
    SDL_AudioDeviceID dev = 0;
    std::string name;
    int buffer = 512;
    std::mutex voices_mtx;               // tas kort av mixertråden
    std::vector<VoicePtr> voices;
    std::vector<std::shared_ptr<AudioTap>> taps;
    std::atomic<int64_t> rendered{0};    // sampel som mixats
    // Klockan: senaste mixblockets tid och position, så att now() kan räkna mellan blocken.
    mutable std::mutex stamp_mtx;        // tid och position måste läsas tillsammans
    int64_t stamp_samples = 0;
    int64_t stamp_ns = 0;
    Clock::time_point epoch = Clock::now();
    std::atomic<uint64_t> callbacks{0}, under{0};
    std::atomic<double> load{0};
    std::vector<float> scratch;
    float* master = nullptr;

    int64_t ns_now() const { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - epoch).count(); }

    // Ljudkortet hämtar blocken ojämnt, ibland två tätt efter varandra. Tiden jämnas ut, annars hoppar klockan lika mycket
    // och bilder tappas. Den följer ändå ljudkortets takt, eftersom en del av felet rättas för varje block.
    void stamp(int frames) {
        const int64_t t = ns_now();
        std::lock_guard<std::mutex> lock(stamp_mtx);
        const int64_t expected = stamp_ns + int64_t(frames) * 1000000000 / RATE;
        const int64_t error = t - expected;
        const bool lost = stamp_samples == 0 || std::llabs(error) > 50000000; // början, eller ett avbrott i ljudet
        stamp_ns = lost ? t : expected + error / 16;
        stamp_samples = rendered.load();
    }

    void mix(float* out, int frames, float master_gain, std::atomic<float>& pl, std::atomic<float>& pr) {
        const auto t0 = Clock::now();
        std::memset(out, 0, size_t(frames) * 2 * sizeof(float));
        scratch.resize(size_t(frames) * 2);
        const int64_t pos = rendered.load();
        std::vector<VoicePtr> active;
        {
            std::lock_guard<std::mutex> lock(voices_mtx);
            active = voices;
        }
        for (auto& v : active) {
            if (v->done) continue;
            if (v->stopped) { v->done = true; continue; }
            if (v->paused) { v->peak_l = v->peak_r = 0; continue; }
            int offset = 0;
            if (v->start_sample > pos) {
                if (v->start_sample >= pos + frames) continue;
                offset = int(v->start_sample - pos);
            }
            const int want = frames - offset;
            const int got = v->source->read(scratch.data(), want);
            if (got < want && v->source->finished()) v->done = true;
            const float target = v->gain.load();
            float g = v->applied_gain < 0 ? target : v->applied_gain;
            const float step = got > 0 ? (target - g) / float(got) : 0.0f;
            const float pan = std::clamp(v->pan.load(), -1.0f, 1.0f);
            const float gl = pan > 0 ? 1.0f - pan : 1.0f, gr = pan < 0 ? 1.0f + pan : 1.0f;
            float peak_l = 0, peak_r = 0;
            for (int i = 0; i < got; ++i) {
                g += step;
                const float l = scratch[size_t(i) * 2] * g * gl, r = scratch[size_t(i) * 2 + 1] * g * gr;
                out[size_t(offset + i) * 2] += l;
                out[size_t(offset + i) * 2 + 1] += r;
                peak_l = std::max(peak_l, std::fabs(l));
                peak_r = std::max(peak_r, std::fabs(r));
            }
            v->applied_gain = target;
            v->peak_l = std::max(peak_l, v->peak_l.load() * 0.9f);
            v->peak_r = std::max(peak_r, v->peak_r.load() * 0.9f);
        }
        float ml = 0, mr = 0;
        for (int i = 0; i < frames; ++i) {
            float& l = out[size_t(i) * 2];
            float& r = out[size_t(i) * 2 + 1];
            l = std::clamp(l * master_gain, -1.0f, 1.0f);
            r = std::clamp(r * master_gain, -1.0f, 1.0f);
            ml = std::max(ml, std::fabs(l));
            mr = std::max(mr, std::fabs(r));
        }
        {
            std::lock_guard<std::mutex> lock(voices_mtx);
            for (auto& t : taps) t->push(out, frames);
        }
        pl = std::max(ml, pl.load() * 0.9f);
        pr = std::max(mr, pr.load() * 0.9f);
        rendered += frames;
        stamp(frames);
        ++callbacks;
        const double took = std::chrono::duration<double>(Clock::now() - t0).count();
        load = load * 0.95 + 0.05 * (took / (double(frames) / RATE));
    }
};

Mixer::Mixer() : d_(new Impl) {}
Mixer::~Mixer() { close(); }

static void SDLCALL callback(void* user, Uint8* stream, int len) {
    auto* m = static_cast<Mixer*>(user);
    m->render(reinterpret_cast<float*>(stream), len / int(2 * sizeof(float)));
}

bool Mixer::open(const std::string& device, std::string& error) {
    close();
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { error = SDL_GetError(); return false; }
    SDL_AudioSpec want{}, have{};
    want.freq = RATE;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = Uint16(d_->buffer);
    want.callback = callback;
    want.userdata = this;
    d_->dev = SDL_OpenAudioDevice(device.empty() ? nullptr : device.c_str(), 0, &want, &have, 0);
    if (!d_->dev) { error = std::string("No audio device: ") + SDL_GetError(); return false; }
    d_->buffer = have.samples;
    d_->name = device.empty() ? "System default" : device;
    {
        std::lock_guard<std::mutex> lock(d_->stamp_mtx);
        d_->stamp_ns = d_->ns_now();
    }
    SDL_PauseAudioDevice(d_->dev, 0);
    return true;
}

void Mixer::close() {
    if (d_->dev) { SDL_CloseAudioDevice(d_->dev); d_->dev = 0; }
}

std::vector<DeviceInfo> Mixer::devices() {
    std::vector<DeviceInfo> out;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) return out;
    const int n = SDL_GetNumAudioDevices(0);
    for (int i = 0; i < n; ++i) if (const char* name = SDL_GetAudioDeviceName(i, 0)) out.push_back({name});
    return out;
}

std::string Mixer::device_name() const { return d_->dev ? d_->name : "No audio device"; }
bool Mixer::has_device() const { return d_->dev != 0; }

double Mixer::now() const {
    if (!d_->dev) return double(d_->ns_now()) * 1e-9;
    // Sist mixade sampel minus det som ligger i ljudkortets buffert, plus tiden sedan blocket.
    int64_t samples, ns;
    {
        std::lock_guard<std::mutex> lock(d_->stamp_mtx);
        samples = d_->stamp_samples;
        ns = d_->stamp_ns;
    }
    // Ett block kan komma sent. Klockan går vidare så länge, men stannar om ljudet har stannat.
    const double since = double(d_->ns_now() - ns) * 1e-9;
    return double(samples - 2 * d_->buffer) / RATE + std::min(since, 2.0 * d_->buffer / RATE);
}

int64_t Mixer::start_point() const {
    if (!d_->dev) return std::llround(now() * RATE);
    // Nästa block som mixas. Det hörs efter ljudkortets buffert, då klockan når samma tid.
    return d_->rendered.load() + d_->buffer;
}

void Mixer::add(const VoicePtr& v) {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    d_->voices.push_back(v);
}

void Mixer::remove_finished() {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    d_->voices.erase(std::remove_if(d_->voices.begin(), d_->voices.end(), [](const VoicePtr& v) { return v->done; }), d_->voices.end());
}

void Mixer::add_tap(const std::shared_ptr<AudioTap>& t) {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    d_->taps.push_back(t);
}

void Mixer::remove_tap(const std::shared_ptr<AudioTap>& t) {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    d_->taps.erase(std::remove(d_->taps.begin(), d_->taps.end(), t), d_->taps.end());
}

void Mixer::stop_all() {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    for (auto& v : d_->voices) v->stopped = true;
}

uint64_t Mixer::underruns() const {
    uint64_t n = 0;
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    for (auto& v : d_->voices) n += v->source->underruns();
    return n + d_->under;
}
uint64_t Mixer::callbacks() const { return d_->callbacks; }
double Mixer::latency_ms() const { return d_->dev ? 2000.0 * d_->buffer / RATE : 0; }
double Mixer::callback_load() const { return d_->load; }
int Mixer::voices() const {
    std::lock_guard<std::mutex> lock(d_->voices_mtx);
    return int(d_->voices.size());
}

void Mixer::render(float* out, int frames) { d_->mix(out, frames, master_gain, master_peak_l, master_peak_r); }

}
