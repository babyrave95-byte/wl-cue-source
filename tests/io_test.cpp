// Test av NDI och DeckLink utan grafik. "io_test decklink" använder det låtsade kortet, "io_test ndi" den riktiga NDI-runtimen
// (hoppas över med kod 77 om den inte finns). "io_test tap" testar ljudets anpassning till en annan klocka.
#include "io/decklink.h"
#include "io/ndi.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; ++failures; } } while (0)
using namespace std::chrono_literals;

static io::SinkFramePtr picture(int w, int h, int n) {
    auto f = std::make_shared<io::SinkFrame>();
    f->width = w; f->height = h; f->alpha = true;
    f->bgra.resize(size_t(w) * size_t(h) * 4);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        uint8_t* p = &f->bgra[(size_t(y) * size_t(w) + size_t(x)) * 4];
        const bool right = x >= w / 2, bottom = y >= h / 2;     // fyra stora ytor
        p[0] = 30; p[1] = bottom ? 40 : 200; p[2] = 180; p[3] = right ? 128 : 255;
    }
    f->bgra[0] = uint8_t(n);
    return f;
}

static void tap_test() {
    // Skrivaren går 0,05 % för fort. Ljudet ska ändå komma utan glapp och med rätt ton.
    audio::AudioTap tap(2000);
    std::vector<float> in(512 * 2), out(960 * 2), all;
    int64_t wrote = 0;
    for (int k = 0; k < 3000; ++k) {
        while (double(wrote) < (k + 1) * 960 * 1.0005 + 512) {
            for (int i = 0; i < 512; ++i) in[size_t(i) * 2] = in[size_t(i) * 2 + 1] = 0.5f * float(std::sin(2 * M_PI * 1000 * double(wrote + i) / 48000));
            tap.push(in.data(), 512);
            wrote += 512;
        }
        tap.pull(out.data(), 960);
        for (int i = 0; i < 960; ++i) all.push_back(out[size_t(i) * 2]);
    }
    double jump = 0, energy = 0;
    const size_t from = 48000;
    for (size_t i = from; i < all.size(); ++i) { jump = std::max(jump, std::fabs(double(all[i]) - all[i - 1])); energy += double(all[i]) * all[i]; }
    const double rms = std::sqrt(energy / double(all.size() - from));
    std::cout << "tap: max step " << jump << ", rms " << rms << "\n";
    CHECK(jump < 0.0668);                // 0,5 * 2 pi * 1000 / 48000 = 0,0654
    CHECK(std::fabs(rms - 0.35355) < 0.002);
}

static void decklink_test() {
    const auto& cards = io::decklink_devices();
    CHECK(cards.size() == 1);
    if (cards.empty()) return;
    CHECK(cards[0].name == "Fake DeckLink" && cards[0].external_key && !cards[0].internal_key);
    CHECK(cards[0].modes.size() == 5 && cards[0].modes[2].id == "Hp50" && cards[0].modes[2].keying && !cards[0].modes[3].keying);
    CHECK(cards[0].modes[1].interlaced);
    {
        auto tap = std::make_shared<audio::AudioTap>(1000);
        io::DeckLinkSinkConfig c{"Fake DeckLink", "Hp50", io::KeyMode::External, tap};
        auto s = io::make_decklink_sink(c);
        for (int i = 0; i < 200 && !s->running(); ++i) std::this_thread::sleep_for(10ms);
        CHECK(s->running() && s->width() == 1920 && s->height() == 1080);
        std::cout << s->status() << "\n";
        CHECK(s->status().find("key + fill") != std::string::npos);
        uint64_t seen = s->frames();
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) { s->submit(picture(1920, 1080, i)); s->wait_tick(seen, 100ms); }
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "100 ticks in " << took << " s\n";
        CHECK(took > 1.8 && took < 2.3);
    } // stoppas mitt under spelning
    // Fel ska ge begripliga besked, inte krascher.
    auto status = [](io::DeckLinkSinkConfig c) {
        auto s = io::make_decklink_sink(c);
        std::this_thread::sleep_for(200ms);
        CHECK(!s->running());
        std::cout << s->status() << "\n";
        return s->status();
    };
    CHECK(status({"Fake DeckLink", "Hp50", io::KeyMode::Internal, nullptr}).find("internal keyer") != std::string::npos);
    CHECK(status({"Fake DeckLink", "Hp59", io::KeyMode::External, nullptr}).find("cannot key") != std::string::npos);
    CHECK(status({"Other", "Hp50", io::KeyMode::Off, nullptr}).find("not connected") != std::string::npos);
    // Kortet ska vara ledigt igen, även för 59,94.
    auto s = io::make_decklink_sink({"Fake DeckLink", "Hp59", io::KeyMode::Off, std::make_shared<audio::AudioTap>(0)});
    std::this_thread::sleep_for(300ms);
    CHECK(s->running());
}

static int ndi_test() {
    std::string error;
    if (!io::ndi_available(error)) { std::cout << "skipped: " << error << "\n"; return 77; }
    std::cout << io::ndi_version() << "\n";
    auto tap = std::make_shared<audio::AudioTap>(0);
    auto s = io::make_ndi_sink({"WL Cue test", 50, 1, tap});
    std::atomic<bool> quit{false};
    std::thread feed([&] {
        uint64_t seen = 0;
        int64_t n = 0;
        std::vector<float> a(960 * 2);
        for (int i = 0; !quit; ++i) {
            for (int k = 0; k < 960; ++k, ++n) { a[size_t(k) * 2] = 0.5f * float(std::sin(2 * M_PI * 1000 * double(n) / 48000)); a[size_t(k) * 2 + 1] = 0; }
            tap->push(a.data(), 960);
            s->submit(picture(1280, 720, i & 255));
            s->wait_tick(seen, 100ms);
        }
    });
    std::string name;
    for (int i = 0; i < 100 && name.empty(); ++i) {
        for (const auto& x : io::ndi_sources()) if (x.find("(WL Cue test)") != std::string::npos) name = x;
        std::this_thread::sleep_for(100ms);
    }
    std::cout << "found: " << name << "\n";
    CHECK(!name.empty());
    if (!name.empty()) {
        io::NdiSource r;
        CHECK(r.open(name, false, error));
        int frames = 0;
        float peak_l = 0, peak_r = 0;
        media::FramePtr last;
        std::vector<float> a(480 * 2);
        const auto t0 = std::chrono::steady_clock::now();
        auto first = t0;
        for (auto next = t0; next < t0 + 8s && frames < 150; next += 10ms) { // 100 Hz, som en snabb skärm
            std::this_thread::sleep_until(next);
            if (auto f = r.frame()) { if (!frames++) first = std::chrono::steady_clock::now(); last = f; }
            r.read(a.data(), 480);
            if (frames > 50) for (int i = 0; i < 480; ++i) { peak_l = std::max(peak_l, std::fabs(a[size_t(i) * 2])); peak_r = std::max(peak_r, std::fabs(a[size_t(i) * 2 + 1])); }
        }
        const auto end = std::chrono::steady_clock::now();
        std::cout << frames << " new frames, " << frames / std::chrono::duration<double>(end - first).count() << " fps, first after "
                  << std::chrono::duration<double>(first - t0).count() << " s, audio peak " << peak_l << " / " << peak_r << ", " << s->status() << "\n";
        CHECK(frames >= 150);
        CHECK(r.connected());
        CHECK(std::fabs(peak_l - 0.5f) < 0.03f && peak_r < 0.02f);
        if (last) {
            CHECK(last->width == 1280 && last->height == 720 && last->has_alpha);
            auto at = [&](int x, int y, int r0, int g0, int b0, int a0) {
                const uint8_t* p = last->planes[0].data + y * last->planes[0].stride + x * 4;
                std::cout << "  " << int(p[0]) << " " << int(p[1]) << " " << int(p[2]) << " " << int(p[3]) << "\n";
                CHECK(std::abs(p[0] - r0) < 6 && std::abs(p[1] - g0) < 6 && std::abs(p[2] - b0) < 6 && std::abs(p[3] - a0) < 6);
            };
            at(300, 200, 180, 200, 30, 255);     // uppe till vänster
            at(900, 200, 180, 200, 30, 128);
            at(300, 500, 180, 40, 30, 255);
        }
        const auto c0 = std::chrono::steady_clock::now();
        r.stop();
        CHECK(r.finished());
        CHECK(!last || last->planes[0].data[3] == 255); // bilden lever kvar efter att källan stoppats
        last.reset();
        std::cout << "disconnect took " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count() << " ms\n";
    }
    quit = true;
    feed.join();
    return 0;
}

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    int skip = 0;
    if (what == "tap") tap_test();
    else if (what == "decklink") decklink_test();
    else if (what == "ndi") skip = ndi_test();
    else { std::cerr << "io_test tap|decklink|ndi\n"; return 2; }
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    if (!skip) std::cout << what << " ok\n";
    return skip;
}
