#include "io/ndi.h"
#define PROCESSINGNDILIB_STATIC // bara typerna används, inga importerade funktioner
#include "Processing.NDI.Lib.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace io {

namespace {

#define WLCUE_NDI_FUNCTIONS(X) \
    X(initialize) X(version) X(find_create_v2) X(find_get_current_sources) \
    X(send_create) X(send_destroy) X(send_send_video_v2) X(send_send_audio_v3) X(send_get_no_connections) \
    X(recv_create_v3) X(recv_destroy) X(recv_get_no_connections) \
    X(framesync_create) X(framesync_destroy) X(framesync_capture_video) X(framesync_free_video) \
    X(framesync_capture_audio_v2) X(framesync_free_audio_v2)

struct Api {
#define X(n) decltype(&NDIlib_##n) n = nullptr;
    WLCUE_NDI_FUNCTIONS(X)
#undef X
};

#if defined(_WIN32)
const char* const HOW = "NDI Runtime is not installed. Install NDI Tools or the runtime from ndi.video and try again";
void* open_library() {
    namespace fs = std::filesystem;
    std::vector<fs::path> dirs;
    wchar_t exe[4096];
    const DWORD n = GetModuleFileNameW(nullptr, exe, 4096);
    if (n > 0 && n < 4096) dirs.push_back(fs::path(exe).parent_path());
    for (const wchar_t* v : {L"NDI_RUNTIME_DIR_V6", L"NDI_RUNTIME_DIR_V5"}) if (const wchar_t* d = _wgetenv(v)) dirs.push_back(d);
    // Bara dessa mappar, aldrig arbetskatalogen.
    for (const auto& d : dirs)
        if (HMODULE h = LoadLibraryExW((d / L"Processing.NDI.Lib.x64.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) return h;
    return nullptr;
}
void* symbol(void* lib, const char* name) { return reinterpret_cast<void*>(GetProcAddress(HMODULE(lib), name)); }
#else
#if defined(__APPLE__)
const char* const HOW = "NDI is not installed. Install NDI Tools from ndi.video and try again";
// NDI Tools lägger biblioteket inne i sina egna program. SDK:t och andra installationer lägger det i /usr/local/lib.
void* open_library() {
    namespace fs = std::filesystem;
    std::vector<std::string> files;
    for (const char* v : {"NDI_RUNTIME_DIR_V6", "NDI_RUNTIME_DIR_V5"}) if (const char* d = std::getenv(v)) files.push_back(std::string(d) + "/libndi.dylib");
    files.push_back("/usr/local/lib/libndi.dylib");
    files.push_back("/Library/NDI SDK for Apple/lib/macOS/libndi.dylib");
    std::error_code ec;
    for (fs::directory_iterator it("/Applications", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().string().rfind("NDI ", 0) == 0) files.push_back((it->path() / "Contents/Frameworks/libndi.dylib").string());
    files.push_back("/Library/CoreMediaIO/Plug-Ins/DAL/NDIVideoOut.plugin/Contents/Frameworks/libndi.dylib");
    for (const auto& f : files) if (void* h = dlopen(f.c_str(), RTLD_NOW | RTLD_LOCAL)) return h;
    return nullptr;
}
#else
const char* const HOW = "The NDI library (libndi) is not installed. Get it from ndi.video and try again";
void* open_library() {
    for (const char* v : {"NDI_RUNTIME_DIR_V6", "NDI_RUNTIME_DIR_V5"})
        if (const char* d = std::getenv(v))
            for (const char* f : {"libndi.so.6", "libndi.so.5", "libndi.dylib"})
                if (void* h = dlopen((std::string(d) + "/" + f).c_str(), RTLD_NOW | RTLD_LOCAL)) return h;
    for (const char* f : {"libndi.so.6", "libndi.so.5", "libndi.dylib"}) if (void* h = dlopen(f, RTLD_NOW | RTLD_LOCAL)) return h;
    return nullptr;
}
#endif
void* symbol(void* lib, const char* name) { return dlsym(lib, name); }
#endif

// Laddas en gång och ligger kvar tills programmet avslutas. Misslyckas det görs ett nytt försök tidigast efter tre sekunder,
// så att man kan installera NDI utan att starta om.
const Api* api(std::string* error = nullptr) {
    using Clock = std::chrono::steady_clock;
    static std::mutex m;
    static Api a;
    static bool loaded = false, tried = false;
    static Clock::time_point last;
    static std::string why;
    std::lock_guard<std::mutex> l(m);
    if (!loaded && (!tried || Clock::now() - last > std::chrono::seconds(3))) {
        tried = true;
        last = Clock::now();
        void* lib = open_library();
        if (!lib) why = HOW;
        else {
            const char* missing = nullptr;
#define X(n) if (!(a.n = reinterpret_cast<decltype(a.n)>(symbol(lib, "NDIlib_" #n)))) missing = #n;
            WLCUE_NDI_FUNCTIONS(X)
#undef X
            if (missing) why = std::string("The installed NDI Runtime is too old (missing ") + missing + ")";
            else if (!a.initialize()) why = "This processor cannot run NDI";
            else loaded = true;
        }
    }
    if (!loaded && error) *error = why;
    return loaded ? &a : nullptr;
}

class NdiSink : public VideoSink {
public:
    explicit NdiSink(const NdiSinkConfig& c) : c_(c) { thread_ = std::thread([this] { run(); }); }
    ~NdiSink() override { request_stop(); thread_.join(); }

private:
    void run() {
        const Api* ndi = nullptr;
        NDIlib_send_instance_t send = nullptr;
        do {
            std::string error;
            ndi = api(&error);
            if (ndi) {
                NDIlib_send_create_t d;
                d.p_ndi_name = c_.name.c_str();
                d.clock_video = true;    // send_send_video väntar in bildfrekvensen
                d.clock_audio = false;
                send = ndi->send_create(&d);
                if (!send) error = "NDI could not create the source (is the name already in use?)";
            }
            if (!send) set_status(error, false);
        } while (!send && !wait_stop(std::chrono::seconds(4)));
        if (!send) return;
        set_status("NDI: sending", true);
        std::vector<float> audio, planar;
        int receivers = -1;
        auto checked = std::chrono::steady_clock::time_point{};
        while (!stop_) {
            const auto now = std::chrono::steady_clock::now();
            if (now - checked > std::chrono::milliseconds(500)) {
                checked = now;
                const int n = ndi->send_get_no_connections(send, 0);
                if (n != receivers) { receivers = n; set_status("NDI: sending, " + std::to_string(n) + (n == 1 ? " receiver" : " receivers"), true); }
            }
            if (c_.audio) {
                if (const int n = c_.audio->drain(audio)) {
                    planar.resize(audio.size());
                    for (int i = 0; i < n; ++i) { planar[size_t(i)] = audio[size_t(i) * 2]; planar[size_t(n + i)] = audio[size_t(i) * 2 + 1]; }
                    NDIlib_audio_frame_v3_t a;
                    a.sample_rate = audio::AudioTap::RATE;
                    a.no_channels = 2;
                    a.no_samples = n;
                    a.p_data = reinterpret_cast<uint8_t*>(planar.data());
                    a.channel_stride_in_bytes = n * int(sizeof(float));
                    ndi->send_send_audio_v3(send, &a);
                }
            }
            const SinkFramePtr f = latest();
            if (!f) { wait_stop(std::chrono::milliseconds(5)); continue; }
            tick();
            NDIlib_video_frame_v2_t v;
            v.xres = f->width;
            v.yres = f->height;
            v.FourCC = f->alpha ? NDIlib_FourCC_video_type_BGRA : NDIlib_FourCC_video_type_BGRX;
            v.frame_rate_N = c_.rate_n;
            v.frame_rate_D = c_.rate_d;
            v.frame_format_type = NDIlib_frame_format_type_progressive;
            v.p_data = const_cast<uint8_t*>(f->bgra.data());
            v.line_stride_in_bytes = f->width * 4;
            ndi->send_send_video_v2(send, &v); // 'f' behövs inte efter anropet
        }
        ndi->send_destroy(send);
    }

    NdiSinkConfig c_;
    std::thread thread_;
};

}

bool ndi_available(std::string& error) { return api(&error) != nullptr; }

std::string ndi_version() {
    const Api* a = api();
    return a ? a->version() : "";
}

std::vector<std::string> ndi_sources() {
    static std::mutex m;
    static NDIlib_find_instance_t find = nullptr;
    std::vector<std::string> out;
    const Api* a = api();
    if (!a) return out;
    std::lock_guard<std::mutex> l(m);
    if (!find) find = a->find_create_v2(nullptr);
    if (!find) return out;
    uint32_t n = 0;
    const NDIlib_source_t* s = a->find_get_current_sources(find, &n);
    for (uint32_t i = 0; i < n; ++i) if (s[i].p_ndi_name) out.push_back(s[i].p_ndi_name);
    return out;
}

std::unique_ptr<VideoSink> make_ndi_sink(const NdiSinkConfig& c) { return std::make_unique<NdiSink>(c); }

// ---------- mottagning ----------

// Lever tills både källan och den sista bilden från den är släppta: bilderna ligger i NDI:s eget minne.
struct NdiSource::State {
    const Api* a = nullptr;
    NDIlib_recv_instance_t recv = nullptr;
    NDIlib_framesync_instance_t sync = nullptr;
    ~State() {
        if (!recv) return;
        // Nedkopplingen tar 10-20 ms. Gör den vid sidan av, så att ingen bildruta tappas när en cue stoppas.
        std::thread([a = a, sync = sync, recv = recv] {
            if (sync) a->framesync_destroy(sync);
            a->recv_destroy(recv);
        }).detach();
    }
};

NdiSource::~NdiSource() { stop(); }

std::shared_ptr<NdiSource::State> NdiSource::state() const {
    std::lock_guard<std::mutex> l(m_);
    return s_;
}

bool NdiSource::open(const std::string& name, bool premultiplied, std::string& error) {
    auto s = std::make_shared<State>();
    s->a = api(&error);
    if (!s->a) return false;
    // Bara namnet: NDI hittar källan själv, även om den dyker upp först senare eller försvinner och kommer tillbaka.
    NDIlib_recv_create_v3_t d;
    d.source_to_connect_to.p_ndi_name = name.c_str();
    d.color_format = NDIlib_recv_color_format_RGBX_RGBA;
    d.bandwidth = NDIlib_recv_bandwidth_highest;
    d.allow_video_fields = false;
    d.p_ndi_recv_name = "WL Cue";
    s->recv = s->a->recv_create_v3(&d);
    if (s->recv) s->sync = s->a->framesync_create(s->recv);
    if (!s->sync) { error = "NDI could not create a receiver"; return false; }
    premultiplied_ = premultiplied;
    std::lock_guard<std::mutex> l(m_);
    s_ = s;
    return true;
}

media::FramePtr NdiSource::frame() {
    const auto s = state();
    if (!s) return nullptr;
    NDIlib_video_frame_v2_t v;
    s->a->framesync_capture_video(s->sync, &v, NDIlib_frame_format_type_progressive);
    const bool rgba = v.FourCC == NDIlib_FourCC_video_type_RGBA || v.FourCC == NDIlib_FourCC_video_type_RGBX;
    // Samma bild kan komma flera gånger. Ladda bara upp den en gång.
    const bool repeat = v.timestamp == last_stamp_ && v.timestamp != NDIlib_recv_timestamp_undefined && v.xres == last_w_ && v.yres == last_h_;
    if (!v.p_data || v.xres <= 0 || v.yres <= 0 || !rgba || repeat) {
        s->a->framesync_free_video(s->sync, &v);
        return nullptr;
    }
    last_stamp_ = v.timestamp;
    last_w_ = v.xres;
    last_h_ = v.yres;
    auto f = std::make_shared<media::VideoFrame>();
    f->width = v.xres;
    f->height = v.yres;
    // Avlånga bildpunkter (SD): bilden visas i det bildformat som sändaren anger.
    if (v.picture_aspect_ratio > 0) {
        const int w = int(std::lround(double(v.yres) * v.picture_aspect_ratio));
        if (std::abs(w - v.xres) * 100 > v.xres && w > 0 && w < 32768) f->width = w;
    }
    f->kind = media::PictureKind::RGBA;
    f->has_alpha = v.FourCC == NDIlib_FourCC_video_type_RGBA;
    f->premultiplied = premultiplied_;
    media::PlaneView p;
    p.data = v.p_data;
    p.width = v.xres;
    p.height = v.yres;
    p.stride = v.line_stride_in_bytes ? v.line_stride_in_bytes : v.xres * 4;
    p.components = 4;
    f->planes.push_back(p);
    f->owner = std::shared_ptr<void>(v.p_data, [s, v](void*) mutable { s->a->framesync_free_video(s->sync, &v); });
    return f;
}

bool NdiSource::connected() const {
    const auto s = state();
    return s && s->a->recv_get_no_connections(s->recv) > 0;
}

int NdiSource::read(float* out, int frames) {
    std::memset(out, 0, size_t(frames) * 2 * sizeof(float));
    std::unique_lock<std::mutex> l(m_, std::try_to_lock); // låset hålls bara korta stunder; vänta ändå aldrig i ljudtråden
    if (!l || !s_) return frames;
    NDIlib_audio_frame_v3_t a;
    s_->a->framesync_capture_audio_v2(s_->sync, &a, audio::AudioTap::RATE, 2, frames);
    if (a.p_data && a.no_channels >= 1 && a.FourCC == NDIlib_FourCC_audio_type_FLTP) {
        const float* left = reinterpret_cast<const float*>(a.p_data);
        const float* right = a.no_channels > 1 ? reinterpret_cast<const float*>(a.p_data + a.channel_stride_in_bytes) : left;
        for (int i = 0; i < std::min(frames, a.no_samples); ++i) { out[i * 2] = left[i]; out[i * 2 + 1] = right[i]; }
    }
    s_->a->framesync_free_audio_v2(s_->sync, &a);
    return frames;
}

bool NdiSource::finished() const { return !state(); }

void NdiSource::stop() {
    std::shared_ptr<State> s; // släpps efter låset, så att ljudtråden inte får vänta på nedkopplingen
    {
        std::lock_guard<std::mutex> l(m_);
        s.swap(s_);
    }
}

}
