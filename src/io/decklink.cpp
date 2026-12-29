#include "io/decklink.h"

#if defined(_WIN32)
#include <windows.h>
#include "win/DeckLinkAPI.h"
using DlBool = BOOL;
using DlString = BSTR;
using DlCount = unsigned int;
#define DL_IID(T) __uuidof(T)
#elif defined(__linux__) || defined(__APPLE__)
// Gränssnitten är desamma på Mac och Linux: samma ordning, samma id-nummer. Bara texterna skiljer, på Mac är de CFString.
// CoreFoundation kan inte tas in här, eftersom SDK:ts Linux-filer har egna definitioner av samma namn.
#include "linux/DeckLinkAPI.h"
using DlBool = bool;
using DlString = const char*;
using DlCount = uint32_t;
#define DL_IID(T) IID_##T
#define WLCUE_DECKLINK 1
#endif
#if defined(__APPLE__)
#include <dlfcn.h>
extern "C" {
unsigned char CFStringGetCString(const void* s, char* buffer, long size, uint32_t encoding);
void CFRelease(const void* p);
}
#ifndef WLCUE_DECKLINK_LIBRARY           // testet pekar ut ett låtsat kort
#define WLCUE_DECKLINK_LIBRARY "/Library/Frameworks/DeckLinkAPI.framework/DeckLinkAPI"
#endif
#endif
#if defined(_WIN32)
#define WLCUE_DECKLINK 1
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace io {

#if defined(WLCUE_DECKLINK)

namespace {

// Räknad COM-pekare.
template <class T> class Ptr {
public:
    Ptr() = default;
    ~Ptr() { reset(); }
    Ptr(const Ptr&) = delete;
    Ptr& operator=(const Ptr&) = delete;
    Ptr(Ptr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    Ptr& operator=(Ptr&& o) noexcept { std::swap(p_, o.p_); return *this; }
    void reset() { if (p_) p_->Release(); p_ = nullptr; }
    T** out() { reset(); return &p_; }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
private:
    T* p_ = nullptr;
};

// Allt mot korten görs i egna trådar, så att COM alltid är startat på samma sätt oavsett vad resten av programmet gör.
struct Com {
#if defined(_WIN32)
    HRESULT r = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Com() { if (SUCCEEDED(r)) CoUninitialize(); }
#else
    ~Com() {}
#endif
};

std::string take(DlString s) {
    if (!s) return {};
#if defined(_WIN32)
    const int len = int(SysStringLen(s));
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, s, len, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, len, out.data(), int(out.size()), nullptr, nullptr);
    SysFreeString(s);
    return out;
#elif defined(__APPLE__)
    char out[1024] = "";
    CFStringGetCString(s, out, sizeof out, 0x08000100 /* UTF-8 */);
    CFRelease(s);
    return out;
#else
    std::string out = s;
    std::free(const_cast<char*>(s));
    return out;
#endif
}

Ptr<IDeckLinkIterator> make_iterator() {
    Ptr<IDeckLinkIterator> it;
#if defined(_WIN32)
    CoCreateInstance(__uuidof(CDeckLinkIterator), nullptr, CLSCTX_ALL, __uuidof(IDeckLinkIterator), reinterpret_cast<void**>(it.out()));
#elif defined(__APPLE__)
    // Följer med Blackmagics Desktop Video. Söks på nytt tills det finns, så att man kan installera det utan att starta om.
    using Create = IDeckLinkIterator* (*)();
    static std::atomic<Create> create{nullptr};
    if (!create)
        if (void* lib = dlopen(WLCUE_DECKLINK_LIBRARY, RTLD_NOW | RTLD_LOCAL)) create = reinterpret_cast<Create>(dlsym(lib, "CreateDeckLinkIteratorInstance_0004"));
    if (create) *it.out() = create.load()();
#else
    *it.out() = CreateDeckLinkIteratorInstance();
#endif
    return it;
}

template <class T> Ptr<T> query(IUnknown* p, decltype(DL_IID(IUnknown)) iid) {
    Ptr<T> out;
    if (p->QueryInterface(iid, reinterpret_cast<void**>(out.out())) != S_OK) return {};
    return out;
}

bool flag(IDeckLinkProfileAttributes* a, BMDDeckLinkAttributeID id) {
    DlBool v = false;
    return a && a->GetFlag(id, &v) == S_OK && v;
}

std::string mode_id(uint32_t m) { return {char(m >> 24), char(m >> 16), char(m >> 8), char(m)}; }

std::string device_name(IDeckLink* d) {
    DlString s = nullptr;
    return d->GetDisplayName(&s) == S_OK ? take(s) : std::string();
}

bool supports(IDeckLinkOutput* out, BMDDisplayMode mode, bool keying) {
    DlBool ok = false;
    BMDDisplayMode actual{};
    return out->DoesSupportVideoMode(bmdVideoConnectionUnspecified, mode, bmdFormat8BitBGRA, bmdNoVideoOutputConversion,
                                     keying ? bmdSupportedVideoModeKeying : bmdSupportedVideoModeDefault, &actual, &ok) == S_OK && ok;
}

std::vector<DeckLinkDevice> scan() {
    std::vector<DeckLinkDevice> found;
    Ptr<IDeckLinkIterator> it = make_iterator();
    if (!it) return found;
    Ptr<IDeckLink> card;
    while (it->Next(card.out()) == S_OK) {
        auto out = query<IDeckLinkOutput>(card.get(), DL_IID(IDeckLinkOutput));
        if (!out) continue; // bara ingång
        DeckLinkDevice d;
        d.name = device_name(card.get());
        const auto attr = query<IDeckLinkProfileAttributes>(card.get(), DL_IID(IDeckLinkProfileAttributes));
        d.external_key = flag(attr.get(), BMDDeckLinkSupportsExternalKeying);
        d.internal_key = flag(attr.get(), BMDDeckLinkSupportsInternalKeying);
        Ptr<IDeckLinkDisplayModeIterator> modes;
        if (out->GetDisplayModeIterator(modes.out()) != S_OK) continue;
        Ptr<IDeckLinkDisplayMode> m;
        while (modes->Next(m.out()) == S_OK) {
            const BMDDisplayMode id = m->GetDisplayMode();
            if (!supports(out.get(), id, false)) continue;
            DeckLinkMode dm;
            dm.id = mode_id(uint32_t(id));
            DlString s = nullptr;
            if (m->GetName(&s) == S_OK) dm.name = take(s);
            dm.width = int(m->GetWidth());
            dm.height = int(m->GetHeight());
            BMDTimeValue dur = 0;
            BMDTimeScale scale = 0;
            if (m->GetFrameRate(&dur, &scale) == S_OK && dur > 0) dm.fps = double(scale) / double(dur);
            const BMDFieldDominance f = m->GetFieldDominance();
            dm.interlaced = f == bmdLowerFieldFirst || f == bmdUpperFieldFirst;
            dm.keying = supports(out.get(), id, true);
            d.modes.push_back(dm);
        }
        found.push_back(std::move(d));
    }
    return found;
}

class DeckLinkSink;

// Kortet håller en referens till det här objektet och ropar från sin egen tråd. Utgången kan därför kopplas loss från det.
class Callback final : public IDeckLinkVideoOutputCallback {
public:
    explicit Callback(DeckLinkSink* s) : sink_(s) {}
    virtual ~Callback() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** p) override {
        const auto a = DL_IID(IUnknown), b = DL_IID(IDeckLinkVideoOutputCallback);
        if (std::memcmp(&iid, &a, 16) == 0 || std::memcmp(&iid, &b, 16) == 0) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE ScheduledFrameCompleted(IDeckLinkVideoFrame* f, BMDOutputFrameCompletionResult r) override;
    HRESULT STDMETHODCALLTYPE ScheduledPlaybackHasStopped() override {
        { std::lock_guard<std::mutex> l(m_); stopped_ = true; }
        cv_.notify_all();
        return S_OK;
    }
    void detach() { std::lock_guard<std::mutex> l(m_); sink_ = nullptr; }
    void wait_stopped() {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, std::chrono::milliseconds(500), [&] { return stopped_; });
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    DeckLinkSink* sink_;
    bool stopped_ = false;
    std::atomic<ULONG> refs_{1};
};

class DeckLinkSink : public VideoSink {
public:
    explicit DeckLinkSink(const DeckLinkSinkConfig& c) : c_(c) { thread_ = std::thread([this] { run(); }); }
    ~DeckLinkSink() override { request_stop(); thread_.join(); }

    // Kortets tråd: bilden har visats. Fyll den med den senaste och köa den igen.
    void completed(IDeckLinkVideoFrame* f, BMDOutputFrameCompletionResult r) {
        if (stop_ || r == bmdOutputFrameFlushed) return;
        if (r == bmdOutputFrameDisplayedLate || r == bmdOutputFrameDropped) ++late_;
        // Har kortet hunnit förbi det vi har köat: fortsätt en bild fram, annars skulle varje bild därefter också komma för sent.
        BMDTimeValue at = 0;
        double speed = 0;
        if (out_->GetScheduledStreamTime(scale_, &at, &speed) == S_OK && at >= next_ * dur_) next_ = at / dur_ + 2;
        schedule(f);
        tick();
    }

private:
    void run() {
        Com com;
        do {
            const std::string error = start();
            if (error.empty()) {
                int64_t shown = -1;
                do {
                    const int64_t late = late_;
                    if (late == shown) continue;
                    shown = late;
                    set_status("DeckLink: " + label_ + (late ? ", " + std::to_string(late) + " late frames" : ""), true);
                } while (!wait_stop(std::chrono::milliseconds(500)));
            } else {
                set_status("DeckLink: " + error, false);
            }
            close();
        } while (!wait_stop(std::chrono::seconds(3))); // kortet kan vara upptaget eller urdraget: försök igen
    }

    std::string start() {
        Ptr<IDeckLinkIterator> it = make_iterator();
        if (!it) return "Desktop Video is not installed";
        Ptr<IDeckLink> card;
        bool found = false;
        while (!found && it->Next(card.out()) == S_OK) found = device_name(card.get()) == c_.device;
        if (!found) return c_.device + " is not connected";
        out_ = query<IDeckLinkOutput>(card.get(), DL_IID(IDeckLinkOutput));
        if (!out_) return c_.device + " has no output";
        Ptr<IDeckLinkDisplayModeIterator> modes;
        Ptr<IDeckLinkDisplayMode> mode;
        bool have = false;
        if (out_->GetDisplayModeIterator(modes.out()) == S_OK)
            while (!have && modes->Next(mode.out()) == S_OK) have = mode_id(uint32_t(mode->GetDisplayMode())) == c_.mode;
        if (!have) return "choose a video format";
        const BMDDisplayMode id = mode->GetDisplayMode();
        if (mode->GetFrameRate(&dur_, &scale_) != S_OK || dur_ <= 0) return "unknown frame rate";
        const int w = int(mode->GetWidth()), h = int(mode->GetHeight());
        DlString name = nullptr;
        label_ = mode->GetName(&name) == S_OK ? take(name) : c_.mode;

        const auto attr = query<IDeckLinkProfileAttributes>(card.get(), DL_IID(IDeckLinkProfileAttributes));
        const bool key = c_.key != KeyMode::Off, external = c_.key == KeyMode::External;
        if (key && !flag(attr.get(), external ? BMDDeckLinkSupportsExternalKeying : BMDDeckLinkSupportsInternalKeying))
            return external ? "this card cannot send key and fill. On cards with several connectors, choose a two-connector (full duplex) profile in Desktop Video Setup"
                            : "this card has no internal keyer in its current profile";
        if (key && !supports(out_.get(), id, true)) return "this card cannot key in " + label_;

        if (out_->EnableVideoOutput(id, bmdVideoOutputFlagDefault) != S_OK) return "the output is in use by another program";
        video_on_ = true;
        keyer_ = query<IDeckLinkKeyer>(card.get(), DL_IID(IDeckLinkKeyer));
        if (key) {
            if (!keyer_ || keyer_->Enable(external) != S_OK) return "the keyer could not be started";
            keyer_->SetLevel(255);
            label_ += external ? ", key + fill" : ", internal key";
        } else if (keyer_) {
            keyer_->Disable();
        }
        if (c_.audio) {
            audio_on_ = out_->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, 2, bmdAudioOutputStreamTimestamped) == S_OK;
            if (audio_on_) out_->BeginAudioPreroll();
            else label_ += ", no audio";
        }
        callback_ = new Callback(this);
        out_->SetScheduledFrameCompletionCallback(callback_);
        width_ = w;
        height_ = h;
        next_ = 0;
        late_ = 0;
        int64_t preroll = 0;
        if (attr) attr->GetInt(BMDDeckLinkMinimumPrerollFrames, &preroll);
        preroll = std::clamp<int64_t>(preroll, 3, 8);
        for (int64_t i = 0; i < preroll; ++i) {
            Ptr<IDeckLinkMutableVideoFrame> f;
            if (out_->CreateVideoFrame(w, h, w * 4, bmdFormat8BitBGRA, bmdFrameFlagDefault, f.out()) != S_OK) return "not enough memory for the video frames";
            if (!schedule(f.get())) return "the card did not accept the video frames";
            frames_.push_back(std::move(f));
        }
        if (audio_on_) out_->EndAudioPreroll();
        if (out_->StartScheduledPlayback(0, scale_, 1.0) != S_OK) return "playback could not be started";
        return {};
    }

    bool schedule(IDeckLinkVideoFrame* f) {
        void* dst = nullptr;
        if (f->GetBytes(&dst) != S_OK || !dst) return false;
        const size_t size = size_t(width_) * size_t(height_) * 4;
        const SinkFramePtr src = latest();
        // Tills första bilden i rätt storlek kommer: svart och helt genomskinligt.
        if (src && src->width == width_ && src->height == height_) std::memcpy(dst, src->bgra.data(), size);
        else std::memset(dst, 0, size);
        const int64_t k = next_++;
        if (audio_on_) {
            // Lika många ljudsampel som bilden är lång. I 29,97 och 59,94 varierar antalet, så räkna från början varje gång.
            const int64_t from = k * dur_ * audio::AudioTap::RATE / scale_, to = (k + 1) * dur_ * audio::AudioTap::RATE / scale_;
            const int n = int(to - from);
            fbuf_.resize(size_t(n) * 2);
            ibuf_.resize(size_t(n) * 2);
            c_.audio->pull(fbuf_.data(), n);
            for (size_t i = 0; i < fbuf_.size(); ++i) ibuf_[i] = int32_t(std::lround(std::clamp(double(fbuf_[i]), -1.0, 1.0) * 2147483647.0));
            DlCount written = 0;
            out_->ScheduleAudioSamples(ibuf_.data(), DlCount(n), from, audio::AudioTap::RATE, &written);
        }
        return out_->ScheduleVideoFrame(f, k * dur_, dur_, scale_) == S_OK;
    }

    void close() {
        set_running_false();
        if (callback_) callback_->detach();
        if (out_) {
            DlBool active = false;
            if (video_on_ && out_->IsScheduledPlaybackRunning(&active) == S_OK && active) {
                out_->StopScheduledPlayback(0, nullptr, scale_);
                callback_->wait_stopped();
            }
            out_->SetScheduledFrameCompletionCallback(nullptr);
            if (keyer_ && video_on_ && c_.key != KeyMode::Off) keyer_->Disable();
            if (audio_on_) out_->DisableAudioOutput();
            if (video_on_) out_->DisableVideoOutput();
        }
        if (callback_) { callback_->Release(); callback_ = nullptr; }
        frames_.clear();
        keyer_.reset();
        out_.reset();
        video_on_ = audio_on_ = false;
        width_ = height_ = 0;
    }
    void set_running_false() {
        { std::lock_guard<std::mutex> l(m_); running_ = false; }
        cv_.notify_all();
    }

    DeckLinkSinkConfig c_;
    std::thread thread_;
    Ptr<IDeckLinkOutput> out_;
    Ptr<IDeckLinkKeyer> keyer_;
    std::vector<Ptr<IDeckLinkMutableVideoFrame>> frames_;
    Callback* callback_ = nullptr;
    bool video_on_ = false, audio_on_ = false;
    std::string label_;
    BMDTimeValue dur_ = 1;
    BMDTimeScale scale_ = 50;
    int64_t next_ = 0;                   // nästa bild att köa. Start-tråden före start, sedan bara kortets tråd
    std::atomic<int64_t> late_{0};
    std::vector<float> fbuf_;
    std::vector<int32_t> ibuf_;
};

HRESULT STDMETHODCALLTYPE Callback::ScheduledFrameCompleted(IDeckLinkVideoFrame* f, BMDOutputFrameCompletionResult r) {
    std::lock_guard<std::mutex> l(m_);
    if (sink_) sink_->completed(f, r);
    return S_OK;
}

}

const std::vector<DeckLinkDevice>& decklink_devices(bool rescan) {
    static std::vector<DeckLinkDevice> found;
    static bool done = false;
    if (rescan || !done) {
        done = true;
        std::thread([&] { Com com; found = scan(); }).join();
    }
    return found;
}

std::unique_ptr<VideoSink> make_decklink_sink(const DeckLinkSinkConfig& c) { return std::make_unique<DeckLinkSink>(c); }

#else // andra system

namespace {
class NoSink : public VideoSink {
public:
    NoSink() { set_status("DeckLink: not available on this system", false); }
};
}
const std::vector<DeckLinkDevice>& decklink_devices(bool) { static const std::vector<DeckLinkDevice> none; return none; }
std::unique_ptr<VideoSink> make_decklink_sink(const DeckLinkSinkConfig&) { return std::make_unique<NoSink>(); }

#endif

}
