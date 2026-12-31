#include "perf/capacity.h"
#include "computer_settings.h"
#include "media/raw_file.h"
#include "wlc1.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <io.h>
#else
#include <sys/param.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace perf {

namespace {
using Clock = std::chrono::steady_clock;
constexpr int VERSION = 5;               // höjs när mätningen ändras, så att gamla svar inte används
constexpr double RATE = 50;
constexpr double MARGIN = 0.75;          // en uppspelning får aldrig vänta, ett medelvärde räcker inte
constexpr double DISK_MARGIN = 0.65;     // disken mäts ensam. Med grafikkortet igång blev den 10 till 15 % långsammare
constexpr int64_t KEEP = 7 * 24 * 3600;  // så länge gäller ett sparat svar

double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

std::string volume_of(const std::string& path) {
#if defined(__APPLE__)
    struct statfs s;
    return ::statfs(path.c_str(), &s) == 0 ? s.f_mntonname : std::string();
#elif defined(_WIN32)
    return fs::u8path(path).root_path().u8string();
#else
    struct stat s;
    return ::stat(path.c_str(), &s) == 0 ? "disk " + std::to_string(s.st_dev) : std::string();
#endif
}

// En bild i 4K, 10 bitar 4:2:2 i kvaliteten Standard. grain 31 = korn som från en kamera, 3 = ren (tecknat, grafik).
bool make_packet(std::vector<uint8_t>& packet, uint32_t grain_size) {
    wlc1::Header h;
    h.depth = 10;
    h.planes = 3;
    h.chroma_shift = 1;
    h.width = 3840;
    h.height = 2160;
    std::vector<uint16_t> px[3];
    const uint8_t* data[4] = {};
    ptrdiff_t stride[4] = {};
    uint32_t r = 12345;
    for (int i = 0; i < 3; ++i) {
        const int w = i ? 1920 : 3840;
        px[i].resize(size_t(w) * 2160);
        for (int y = 0; y < 2160; ++y)
            for (int x = 0; x < w; ++x) {
                r ^= r << 13; r ^= r >> 17; r ^= r << 5;
                const int grain = int(r & grain_size) + int((r >> 5) & grain_size) - int(grain_size);
                px[i][size_t(y) * size_t(w) + size_t(x)] = uint16_t(300 + (x + y) / 16 + 60 * ((x / 40 + y / 40) & 1) + grain);
            }
        data[i] = reinterpret_cast<const uint8_t*>(px[i].data());
        stride[i] = ptrdiff_t(w) * 2;
    }
    return wlc1::encode(h, data, stride, 2, packet);
}
}

std::string remote_desktop() {
    if (const char* fake = std::getenv("WLCUE_FAKE_REMOTE")) return fake;       // för prov
#if defined(_WIN32)
    if (GetSystemMetrics(SM_REMOTESESSION)) return "Remote Desktop";
    // De här processerna finns bara medan någon är ansluten.
    const std::pair<const wchar_t*, const char*> known[] = {{L"remoting_desktop.exe", "Chrome Remote Desktop"}, {L"TeamViewer_Desktop.exe", "TeamViewer"}};
    std::string found;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return found;
    PROCESSENTRY32W p{};
    p.dwSize = sizeof p;
    for (BOOL more = Process32FirstW(all, &p); more && found.empty(); more = Process32NextW(all, &p))
        for (const auto& [exe, name] : known) if (lstrcmpiW(p.szExeFile, exe) == 0) found = name;
    CloseHandle(all);
    return found;
#else
    return {};
#endif
}

const char* Capacity::limit() const { return gpu < read * MARGIN ? "graphics card" : disk_first ? "disk" : "processor"; }

bool CapacityTest::take_news() { const bool n = news_; news_ = false; return n; }

void CapacityTest::again() { wanted_ = force_ = true; idle_since_ = -1; }

void CapacityTest::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    quit_ = false;
    state_ = State::Rest;
    frame_.reset();
}

void CapacityTest::update(double now, bool idle, uint64_t mark, const std::string& gpu, const Files& files, const Draw& draw) {
    if (mark != mark_) { mark_ = mark; wanted_ = true; if (state_ != State::Rest) quit_ = true; }
    if (!idle) {
        idle_since_ = -1;
        if (state_ != State::Rest) { quit_ = true; wanted_ = true; }
    } else if (idle_since_ < 0) idle_since_ = now;
    if (idle && now >= next_look_) {     // aldrig medan något spelar
        next_look_ = now + 10;
        if (std::string r = remote_desktop(); r != remote_) { remote_ = std::move(r); wanted_ = true; if (state_ != State::Rest) quit_ = true; }
    }

    if (state_ == State::Testing && !quit_) {
        media::FramePtr f;
        { std::lock_guard<std::mutex> l(draw_m_); f = frame_; }
        // Korta omgångar, en per bildruta.
        const double ms = f ? draw(f, batch_) / batch_ : 0;
        if (ms > 0) {
            std::lock_guard<std::mutex> l(draw_m_);
            if (f == frame_) rounds_.push_back(ms);
            batch_ = std::clamp(int(12.0 / ms), 1, 6);
        }
    }
    if (state_ == State::Testing && done_) {
        const bool quit = quit_;
        thread_.join();
        quit_ = false;
        state_ = State::Rest;
        frame_.reset();
        draw(nullptr, 0);                // lämna tillbaka grafikminnet
        if (quit) return;
        force_ = false;
        if (!ok_) return;
        if (saved_) { result = measured_; return; }
        measured_.known = true;
        result = measured_;
        news_ = true;
        if (!result.remote.empty()) return;             // gäller bara så länge någon är ansluten
        auto j = load_computer_settings("capacity.json");
        if (j.value("version", 0) != VERSION || j.value("gpu", "") != gpu_) j = {{"version", VERSION}, {"gpu", gpu_}};
        j["disks"][result.volume] = {{"films", result.films}, {"clean", result.clean}, {"read", result.read}, {"gpu", result.gpu}, {"disk_first", result.disk_first},
                                     {"disk_mb", result.disk_mb}, {"film_mb", result.film_mb}, {"when", int64_t(std::time(nullptr))}};
        save_computer_settings("capacity.json", j);
    } else if (state_ == State::Rest && wanted_ && idle_since_ >= 0 && now - idle_since_ > 4) {
        wanted_ = false;
        done_ = saved_ = ok_ = false;
        rounds_.clear();
        batch_ = 1;
        gpu_ = gpu;
        state_ = State::Testing;
        thread_ = std::thread([this, f = files(), force = force_, remote = remote_] { measured_ = Capacity{}; measured_.remote = remote; read_test(f, gpu_, force); done_ = true; });
    }
}

void CapacityTest::read_test(std::vector<std::string> files, std::string gpu, bool force) {
    media::low_priority();
    const fs::path temp = computer_settings_path("speed-test.tmp");
    std::error_code ec;
    if (temp.empty()) return;
    fs::remove(temp, ec);                // kan ligga kvar efter ett avbrott

    // Disken där visningens filmer ligger. En stor film läses som den är, annars skrivs en egen fil.
    const std::string own = volume_of(temp.parent_path().u8string());
    std::string source;
    uint64_t size = 0;
    measured_.volume = own;
    for (const std::string& f : files) {
        if (quit_) return;
        const uint64_t n = fs::file_size(fs::u8path(f), ec);
        if (ec || n < (uint64_t(256) << 20) || n <= size) continue;
        size = n;
        source = f;
    }
    if (!source.empty()) measured_.volume = volume_of(source);

    if (!force && measured_.remote.empty()) {
        const auto j = load_computer_settings("capacity.json");
        if (j.value("version", 0) == VERSION && j.value("gpu", "") == gpu && j.contains("disks") && j["disks"].contains(measured_.volume)) {
            const auto& d = j["disks"][measured_.volume];
            if (std::abs(int64_t(std::time(nullptr)) - d.value("when", int64_t(0))) < KEEP) {
                measured_.films = d.value("films", 0);
                measured_.clean = d.value("clean", 0);
                measured_.read = d.value("read", 0.0);
                measured_.gpu = d.value("gpu", 0.0);
                measured_.disk_first = d.value("disk_first", false);
                measured_.disk_mb = d.value("disk_mb", 0.0);
                measured_.film_mb = d.value("film_mb", 0.0);
                measured_.known = saved_ = ok_ = true;
                return;
            }
        }
    }

    struct Kind { std::vector<uint8_t> packet; std::shared_ptr<media::VideoFrame> frame; } kinds[2];
    for (int k = 0; k < 2; ++k) {
        auto& [packet, frame] = kinds[k];
        if (!make_packet(packet, k ? 3 : 31) || quit_) return;
        frame = std::make_shared<media::VideoFrame>();
        if (!wlc1::unpack(packet.data(), packet.size(), frame->wlc1, frame->bytes, false)) return;
        frame->is_wlc1_buffer = true;
        frame->width = 3840;
        frame->height = 2160;
        frame->kind = media::PictureKind::YUV;
        frame->depth = 10;
    }
    const std::vector<uint8_t>& packet = kinds[0].packet;
    measured_.film_mb = double(packet.size()) * RATE / 1e6;

    struct Remove { fs::path p; ~Remove() { std::error_code e; if (!p.empty()) fs::remove(p, e); } } remove;
    if (source.empty()) {
        const auto space = fs::space(temp.parent_path(), ec);
        if (ec || space.available < (uint64_t(5) << 30)) return;
        remove.p = temp;
        source = temp.u8string();
#if defined(_WIN32)
        FILE* f = _wfopen(temp.c_str(), L"wb");
#else
        FILE* f = std::fopen(temp.c_str(), "wb");
#if defined(__APPLE__)
        if (f) ::fcntl(::fileno(f), F_NOCACHE, 1);
#endif
#endif
        if (!f) return;
        const auto t = Clock::now();
        for (int i = 0; i < 64 && !quit_ && (i < 8 || seconds_since(t) < 2); ++i)
            if (std::fwrite(packet.data(), 1, packet.size(), f) != packet.size()) break;
        // Ända ner på disken: på Windows tävlade läsningen annars med skrivningen, och disken såg ut att vara tre gånger långsammare.
        std::fflush(f);
#if defined(_WIN32)
        _commit(_fileno(f));
#else
        ::fsync(::fileno(f));
#endif
        const bool fine = std::fclose(f) == 0;
        size = fs::file_size(temp, ec);
        if (!fine || ec || quit_) return;
    }
    if (size / packet.size() < 4) return;

    // Hur stor del av tiden varje film arbetar, i takt eller i full fart. Under 0 = läsfel.
    double bytes_per_second = 0;
    auto run = [&](const Kind& kind, int films, bool unpack, bool paced, double seconds) {
        const int64_t slots = int64_t(size / kind.packet.size());
        std::atomic<bool> counting{false}, end{false}, failed{false};
        std::atomic<int64_t> frames{0}, busy_us{0};
        std::atomic<int> behind{0};
        const auto start = Clock::now();
        std::vector<std::thread> threads;
        for (int n = 0; n < films; ++n)
            threads.emplace_back([&, n] {
                media::RawFile file;
                if (!file.open(source)) { failed = true; return; }
                wlc1::Header h;
                std::vector<uint8_t> out;
                // Filmerna börjar inte exakt samtidigt.
                auto due = start + std::chrono::microseconds(20000 * n / films);
                const auto frame_time = std::chrono::microseconds(int64_t(1e6 / RATE));
                for (int64_t at = slots * n / films; !end && !quit_; at = (at + 1) % slots) {
                    if (paced) std::this_thread::sleep_until(due);
                    const auto t = Clock::now();
                    if (!file.read_packet(at * int64_t(kind.packet.size()), kind.packet.size())) { failed = true; return; }
                    file.prefetch((at + 1) % slots * int64_t(kind.packet.size()), kind.packet.size());
                    if (unpack && !wlc1::unpack(kind.packet.data(), kind.packet.size(), h, out, false)) { failed = true; return; }
                    if (counting) { ++frames; busy_us += int64_t(seconds_since(t) * 1e6); }
                    due += frame_time;
                    if (paced && counting && Clock::now() > due + 2 * frame_time) ++behind;       // uppspelningens kö räcker några bilder
                }
            });
        auto wait = [&](double s) { for (const auto t = Clock::now(); seconds_since(t) < s && !quit_ && !failed;) std::this_thread::sleep_for(std::chrono::milliseconds(5)); };
        wait(0.2);
        counting = true;
        const auto t = Clock::now();
        wait(seconds);
        const double took = seconds_since(t);
        bytes_per_second = double(frames) * double(kind.packet.size()) / took;
        const double busy = double(busy_us) / 1e6 / took / films;
        end = true;
        for (auto& th : threads) th.join();
        if (failed || quit_) return -1.0;
        return behind > films ? std::max(busy, 1.0) : busy;
    };

    // Disken ensam, i full fart. Nära taket hinner varje film för sig i ett kort prov, men en visning hackar: på en MacBook Pro
    // klarade stegen 7 korniga (96 % av disken) där 5 fungerar i verkligheten.
    // Mäts före och efter stegen, och den bästa gäller: annat kan bara göra disken långsammare.
    auto disk = [&] { if (run(kinds[0], 8, false, false, 0.5) < 0) return false; measured_.disk_mb = std::max(measured_.disk_mb, bytes_per_second / 1e6); return true; };
    if (!disk()) return;
    auto disk_films = [&](const Kind& kind) { return DISK_MARGIN * measured_.disk_mb * 1e6 / (double(kind.packet.size()) * RATE); };

    // Stegen: en film till så länge allt hinner med marginal. Rena filmer börjar där de korniga slutade.
    constexpr int MOST = 16;
    std::vector<double> rounds;
    for (int k = 0; k < 2; ++k) {
        int good = k ? measured_.films : 0;
        for (int n = good + 1; n <= MOST; ++n) {
            bool fine = false;
            for (int attempt = 0; attempt < 2 && !fine; ++attempt) {           // något annat på datorn kan störa ett enda försök
                { std::lock_guard<std::mutex> l(draw_m_); rounds_.clear(); frame_ = kinds[k].frame; }
                // De första omgångarna går långsamt innan grafikkortet har vaknat.
                if (n == 1) { for (int w = 0; w < 60 && !quit_; ++w) std::this_thread::sleep_for(std::chrono::milliseconds(10)); std::lock_guard<std::mutex> l(draw_m_); rounds_.clear(); }
                const double busy = run(kinds[k], n, true, true, 0.4);
                if (busy < 0) return;
                { std::lock_guard<std::mutex> l(draw_m_); rounds = rounds_; }
                if (rounds.size() < 4) return;                                 // fönstret ritas inte, så grafikkortet går inte att mäta
                std::nth_element(rounds.begin(), rounds.begin() + ptrdiff_t(rounds.size() / 2), rounds.end());
                const double gpu = MARGIN * 1000.0 / RATE / rounds[rounds.size() / 2], read = n / std::max(0.001, busy);
                if (!k) { measured_.gpu = gpu; measured_.read = read; }
                fine = gpu >= n && busy <= MARGIN;
            }
            if (!fine) break;
            good = n;
        }
        (k ? measured_.clean : measured_.films) = good;
    }
    { std::lock_guard<std::mutex> l(draw_m_); frame_.reset(); }
    if (!disk()) return;
    const int grainy = int(disk_films(kinds[0])), clean = int(disk_films(kinds[1]));
    measured_.disk_first = grainy <= measured_.films;
    measured_.films = std::min(measured_.films, grainy);
    measured_.clean = std::min(measured_.clean, clean);
    promise(measured_);
    ok_ = true;
}

}
