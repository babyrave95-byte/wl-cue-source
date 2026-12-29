// Ett låtsat DeckLink-kort för tester på Linux och Mac: samma gränssnitt som drivrutinens bibliotek, med en klocka i egen tråd.
// Lägg mappen med biblioteket i LD_LIBRARY_PATH så hittar programmet kortet "Fake DeckLink".
// WLCUE_FAKE_DECKLINK_OUT=<fil>: varje visad bild skrivs dit (BGRA), och fil.txt får vad som har hänt.
#include "linux/DeckLinkAPI.h"
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
extern "C" const void* CFStringCreateWithCString(const void* allocator, const char* text, uint32_t encoding);
static const char* text(const char* s) { return static_cast<const char*>(CFStringCreateWithCString(nullptr, s, 0x08000100)); }
#else
static const char* text(const char* s) { return strdup(s); }
#endif

namespace {

template <class I> struct Com : I {
    std::atomic<ULONG> refs{1};
    virtual ~Com() = default;
    HRESULT QueryInterface(REFIID, void** p) override { *p = nullptr; return E_NOINTERFACE; }
    ULONG AddRef() override { return ++refs; }
    ULONG Release() override { const ULONG n = --refs; if (!n) delete this; return n; }
};

struct ModeInfo { BMDDisplayMode id; const char* name; int w, h; BMDTimeValue dur; BMDTimeScale scale; BMDFieldDominance f; };
const ModeInfo MODES[] = {{bmdModeHD1080p25, "1080p25", 1920, 1080, 1000, 25000, bmdProgressiveFrame},
                          {bmdModeHD1080i50, "1080i50", 1920, 1080, 1000, 25000, bmdUpperFieldFirst},
                          {bmdModeHD1080p50, "1080p50", 1920, 1080, 1000, 50000, bmdProgressiveFrame},
                          {bmdModeHD1080p5994, "1080p59.94", 1920, 1080, 1001, 60000, bmdProgressiveFrame},
                          {bmdModeHD720p50, "720p50", 1280, 720, 1000, 50000, bmdProgressiveFrame}};

struct Mode : Com<IDeckLinkDisplayMode> {
    const ModeInfo& m;
    explicit Mode(const ModeInfo& x) : m(x) {}
    HRESULT GetName(const char** n) override { *n = text(m.name); return S_OK; }
    BMDDisplayMode GetDisplayMode() override { return m.id; }
    long GetWidth() override { return m.w; }
    long GetHeight() override { return m.h; }
    HRESULT GetFrameRate(BMDTimeValue* d, BMDTimeScale* s) override { *d = m.dur; *s = m.scale; return S_OK; }
    BMDFieldDominance GetFieldDominance() override { return m.f; }
    BMDDisplayModeFlags GetFlags() override { return 0; }
};
struct ModeIterator : Com<IDeckLinkDisplayModeIterator> {
    size_t at = 0;
    HRESULT Next(IDeckLinkDisplayMode** m) override {
        if (at >= sizeof MODES / sizeof *MODES) { *m = nullptr; return S_FALSE; }
        *m = new Mode(MODES[at++]);
        return S_OK;
    }
};

struct Frame : Com<IDeckLinkMutableVideoFrame> {
    long w, h, row;
    std::vector<uint8_t> px;
    Frame(long a, long b, long r) : w(a), h(b), row(r), px(size_t(r * b)) {}
    long GetWidth() override { return w; }
    long GetHeight() override { return h; }
    long GetRowBytes() override { return row; }
    BMDPixelFormat GetPixelFormat() override { return bmdFormat8BitBGRA; }
    BMDFrameFlags GetFlags() override { return 0; }
    HRESULT GetBytes(void** p) override { *p = px.data(); return S_OK; }
    HRESULT GetTimecode(BMDTimecodeFormat, IDeckLinkTimecode**) override { return E_NOTIMPL; }
    HRESULT GetAncillaryData(IDeckLinkVideoFrameAncillary**) override { return E_NOTIMPL; }
    HRESULT SetFlags(BMDFrameFlags) override { return S_OK; }
    HRESULT SetTimecode(BMDTimecodeFormat, IDeckLinkTimecode*) override { return S_OK; }
    HRESULT SetTimecodeFromComponents(BMDTimecodeFormat, uint8_t, uint8_t, uint8_t, uint8_t, BMDTimecodeFlags) override { return S_OK; }
    HRESULT SetAncillaryData(IDeckLinkVideoFrameAncillary*) override { return S_OK; }
    HRESULT SetTimecodeUserBits(BMDTimecodeFormat, BMDTimecodeUserBits) override { return S_OK; }
};

// Alla gränssnitt på samma kort. Ligger kvar under hela processen.
struct Card {
    std::mutex m;
    std::condition_variable cv;
    std::thread clock;
    std::atomic<bool> run{false};
    bool video = false, audio = false;
    int key = 0; // 0 av, 1 extern, 2 intern
    ModeInfo mode = MODES[0];
    struct Item { IDeckLinkVideoFrame* f; BMDTimeValue at; };
    std::deque<Item> queue;
    IDeckLinkVideoOutputCallback* cb = nullptr;
    std::atomic<int64_t> shown{0}, samples{0}, empty{0}, late{0}, bad_audio{0}, changed{0};
    int64_t next_sample = 0;
    double peak = 0;
    std::chrono::steady_clock::time_point started;
    std::vector<uint8_t> last;
    std::string log;

    double seconds() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); }

    void tick() {
        const auto step = std::chrono::duration<double>(double(mode.dur) / double(mode.scale));
        for (int64_t n = 0; run; ++n) {
            std::this_thread::sleep_until(started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(step * double(n + 1)));
            if (!run) break;
            Item i{nullptr, 0};
            IDeckLinkVideoOutputCallback* c;
            {
                std::lock_guard<std::mutex> l(m);
                if (!queue.empty() && queue.front().at <= n * mode.dur) { i = queue.front(); queue.pop_front(); }
                c = cb;
            }
            if (!i.f) { ++empty; continue; }
            ++shown;
            const bool is_late = i.at < n * mode.dur;
            if (is_late) ++late;
            void* p;
            i.f->GetBytes(&p);
            const size_t size = size_t(i.f->GetRowBytes() * i.f->GetHeight());
            if (last.size() != size || std::memcmp(last.data(), p, size) != 0) { ++changed; last.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + size); }
            if (c) c->ScheduledFrameCompleted(i.f, is_late ? bmdOutputFrameDisplayedLate : bmdOutputFrameCompleted);
            i.f->Release();
        }
    }
    void stop() {
        if (!run.exchange(false)) return;
        clock.join();
        for (auto& i : queue) { if (cb) cb->ScheduledFrameCompleted(i.f, bmdOutputFrameFlushed); i.f->Release(); }
        queue.clear();
        if (cb) cb->ScheduledPlaybackHasStopped();
        if (const char* out = std::getenv("WLCUE_FAKE_DECKLINK_OUT")) {
            if (FILE* f = std::fopen(out, "wb")) { std::fwrite(last.data(), 1, last.size(), f); std::fclose(f); }
            if (FILE* f = std::fopen((std::string(out) + ".txt").c_str(), "w")) {
                std::fprintf(f, "mode=%s key=%d shown=%lld changed=%lld late=%lld empty=%lld samples=%lld bad_audio=%lld peak=%.3f seconds=%.2f\n", mode.name, key,
                             (long long)shown, (long long)changed, (long long)late, (long long)empty, (long long)samples, (long long)bad_audio, peak, seconds());
                std::fclose(f);
            }
        }
    }
};
Card& card() { static Card* c = new Card; return *c; }

struct Output : Com<IDeckLinkOutput> {
    HRESULT DoesSupportVideoMode(BMDVideoConnection, BMDDisplayMode m, BMDPixelFormat p, BMDVideoOutputConversionMode, BMDSupportedVideoModeFlags f, BMDDisplayMode* a, bool* s) override {
        *a = m;
        *s = p == bmdFormat8BitBGRA && !((f & bmdSupportedVideoModeKeying) && m == bmdModeHD1080p5994); // ett format utan key
        return S_OK;
    }
    HRESULT GetDisplayMode(BMDDisplayMode, IDeckLinkDisplayMode**) override { return E_NOTIMPL; }
    HRESULT GetDisplayModeIterator(IDeckLinkDisplayModeIterator** i) override { *i = new ModeIterator; return S_OK; }
    HRESULT SetScreenPreviewCallback(IDeckLinkScreenPreviewCallback*) override { return E_NOTIMPL; }
    HRESULT EnableVideoOutput(BMDDisplayMode id, BMDVideoOutputFlags) override {
        Card& c = card();
        if (c.video) return E_ACCESSDENIED;
        for (const auto& m : MODES) if (m.id == id) { c.mode = m; c.video = true; return S_OK; }
        return E_INVALIDARG;
    }
    HRESULT DisableVideoOutput() override { card().stop(); card().video = false; return S_OK; }
    HRESULT SetVideoOutputFrameMemoryAllocator(IDeckLinkMemoryAllocator*) override { return S_OK; }
    HRESULT CreateVideoFrame(int32_t w, int32_t h, int32_t r, BMDPixelFormat, BMDFrameFlags, IDeckLinkMutableVideoFrame** f) override { *f = new Frame(w, h, r); return S_OK; }
    HRESULT CreateAncillaryData(BMDPixelFormat, IDeckLinkVideoFrameAncillary**) override { return E_NOTIMPL; }
    HRESULT DisplayVideoFrameSync(IDeckLinkVideoFrame*) override { return E_NOTIMPL; }
    HRESULT ScheduleVideoFrame(IDeckLinkVideoFrame* f, BMDTimeValue at, BMDTimeValue, BMDTimeScale) override {
        f->AddRef();
        std::lock_guard<std::mutex> l(card().m);
        card().queue.push_back({f, at});
        return S_OK;
    }
    HRESULT SetScheduledFrameCompletionCallback(IDeckLinkVideoOutputCallback* cb) override {
        std::lock_guard<std::mutex> l(card().m);
        if (cb) cb->AddRef();
        if (card().cb) card().cb->Release();
        card().cb = cb;
        return S_OK;
    }
    HRESULT GetBufferedVideoFrameCount(uint32_t* n) override { *n = uint32_t(card().queue.size()); return S_OK; }
    HRESULT EnableAudioOutput(BMDAudioSampleRate, BMDAudioSampleType t, uint32_t ch, BMDAudioOutputStreamType) override {
        if (t != bmdAudioSampleType32bitInteger || ch != 2) return E_INVALIDARG;
        card().audio = true;
        card().next_sample = 0;
        return S_OK;
    }
    HRESULT DisableAudioOutput() override { card().audio = false; return S_OK; }
    HRESULT WriteAudioSamplesSync(void*, uint32_t, uint32_t*) override { return E_NOTIMPL; }
    HRESULT BeginAudioPreroll() override { return S_OK; }
    HRESULT EndAudioPreroll() override { return S_OK; }
    HRESULT ScheduleAudioSamples(void* b, uint32_t n, BMDTimeValue at, BMDTimeScale scale, uint32_t* w) override {
        Card& c = card();
        if (scale != 48000 || at != c.next_sample) ++c.bad_audio; // glapp eller överlapp
        c.next_sample = at + n;
        for (uint32_t i = 0; i < n * 2; ++i) c.peak = std::max(c.peak, std::abs(static_cast<int32_t*>(b)[i] / 2147483648.0));
        c.samples += n;
        *w = n;
        return S_OK;
    }
    HRESULT GetBufferedAudioSampleFrameCount(uint32_t*) override { return E_NOTIMPL; }
    HRESULT FlushBufferedAudioSamples() override { return S_OK; }
    HRESULT SetAudioCallback(IDeckLinkAudioOutputCallback*) override { return S_OK; }
    HRESULT StartScheduledPlayback(BMDTimeValue, BMDTimeScale, double) override {
        Card& c = card();
        c.shown = c.samples = c.empty = c.late = c.bad_audio = c.changed = 0;
        c.started = std::chrono::steady_clock::now();
        c.run = true;
        c.clock = std::thread([&c] { c.tick(); });
        return S_OK;
    }
    HRESULT StopScheduledPlayback(BMDTimeValue, BMDTimeValue*, BMDTimeScale) override { card().stop(); return S_OK; }
    HRESULT IsScheduledPlaybackRunning(bool* a) override { *a = card().run; return S_OK; }
    HRESULT GetScheduledStreamTime(BMDTimeScale s, BMDTimeValue* t, double* v) override { *t = BMDTimeValue(card().seconds() * double(s)); *v = 1; return S_OK; }
    HRESULT GetReferenceStatus(BMDReferenceStatus*) override { return E_NOTIMPL; }
    HRESULT GetHardwareReferenceClock(BMDTimeScale, BMDTimeValue*, BMDTimeValue*, BMDTimeValue*) override { return E_NOTIMPL; }
    HRESULT GetFrameCompletionReferenceTimestamp(IDeckLinkVideoFrame*, BMDTimeScale, BMDTimeValue*) override { return E_NOTIMPL; }
};
struct Keyer : Com<IDeckLinkKeyer> {
    HRESULT Enable(bool ext) override { if (!card().video) return E_FAIL; card().key = ext ? 1 : 2; return S_OK; }
    HRESULT SetLevel(uint8_t) override { return S_OK; }
    HRESULT RampUp(uint32_t) override { return S_OK; }
    HRESULT RampDown(uint32_t) override { return S_OK; }
    HRESULT Disable() override { if (!card().run) card().key = 0; return S_OK; }
};
struct Attributes : Com<IDeckLinkProfileAttributes> {
    HRESULT GetFlag(BMDDeckLinkAttributeID id, bool* v) override { *v = id == BMDDeckLinkSupportsExternalKeying; return S_OK; } // ingen intern keyer
    HRESULT GetInt(BMDDeckLinkAttributeID, int64_t* v) override { *v = 3; return S_OK; }
    HRESULT GetFloat(BMDDeckLinkAttributeID, double*) override { return E_NOTIMPL; }
    HRESULT GetString(BMDDeckLinkAttributeID, const char**) override { return E_NOTIMPL; }
};
struct Device : Com<IDeckLink> {
    HRESULT QueryInterface(REFIID iid, void** p) override {
        auto is = [&](REFIID x) { return std::memcmp(&iid, &x, sizeof iid) == 0; };
        if (is(IID_IDeckLinkOutput)) *p = static_cast<IDeckLinkOutput*>(new Output);
        else if (is(IID_IDeckLinkKeyer)) *p = static_cast<IDeckLinkKeyer*>(new Keyer);
        else if (is(IID_IDeckLinkProfileAttributes)) *p = static_cast<IDeckLinkProfileAttributes*>(new Attributes);
        else { *p = nullptr; return E_NOINTERFACE; }
        return S_OK;
    }
    HRESULT GetModelName(const char** n) override { *n = text("Fake DeckLink"); return S_OK; }
    HRESULT GetDisplayName(const char** n) override { *n = text("Fake DeckLink"); return S_OK; }
};
struct Iterator : Com<IDeckLinkIterator> {
    bool given = false;
    HRESULT Next(IDeckLink** d) override {
        if (given) { *d = nullptr; return S_FALSE; }
        given = true;
        *d = new Device;
        return S_OK;
    }
};

}

extern "C" IDeckLinkIterator* CreateDeckLinkIteratorInstance_0004() { return new Iterator; }
