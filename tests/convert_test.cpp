// Test av konverteringskön med det riktiga programmet som konverterare.
//   wlcue-convert-test "<WL Cue>" <film> <tom mapp>
#include "convert/converter.h"
#include "media/probe.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>

namespace fs = std::filesystem;
using convert::Item;
using convert::State;

static int failed = 0;
static void check(bool ok, const std::string& what) {
    std::cout << (ok ? "ok    " : "FAIL  ") << what << std::endl;
    if (!ok) ++failed;
}

static bool until(const std::function<bool()>& done, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc != 4) return 2;
#if defined(_WIN32)
    const fs::path dir = fs::u8path(argv[3]) / fs::u8path("Åska och regn");
#else
    const fs::path dir = fs::u8path(argv[3]) / fs::u8path("Åska \"och\" regn");   // citattecken är förbjudna på Windows
#endif
    fs::create_directories(dir);
    const std::string film = (dir / fs::u8path("Film på ön.mp4")).u8string();
    const std::string broken = (dir / "trasig.mp4").u8string();
    fs::copy_file(fs::u8path(argv[2]), fs::u8path(film), fs::copy_options::overwrite_existing);
    const auto original = fs::file_size(fs::u8path(film));
    auto partials = [&] {
        int n = 0;
        for (const auto& e : fs::directory_iterator(dir)) if (e.path().extension() == ".partial") ++n;
        return n;
    };
    auto item = [&](const std::string& file, uint32_t cue) {
        const media::MediaInfo info = media::probe(film);
        Item i;
        i.input = file;
        i.codec = info.codec;
        i.width = info.width;
        i.height = info.height;
        i.fps = info.fps;
        i.duration = info.duration;
        i.cues = {cue};
        return i;
    };

    convert::Converter c;
    c.start(argv[1]);
    c.ask(item(film, 1));
    c.ask(item(film, 2));
    check(c.items().size() == 1 && c.items()[0].cues.size() == 2, "same file in two cues is converted once");
    check(until([&] { return c.items()[0].seconds >= 0; }, 40), "time is measured");
    const double guess = c.items()[0].seconds, guess_bytes = c.items()[0].bytes;
    check(!c.busy() && c.items()[0].state == State::Asking, "nothing is converted without a yes");
    check(!fs::exists(dir / fs::u8path("Film på ön_wlc1.mov")), "measuring leaves nothing next to the film");

    const auto t0 = std::chrono::steady_clock::now();
    c.accept();
    check(until([&] { return !c.busy(); }, 300), "conversion ends");
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    auto done = c.collect();
    check(done.size() == 1 && done[0].state == State::Done, "conversion succeeds " + c.items()[0].message);
    check(c.collect().empty(), "a finished file is handed over once");
    if (done.size() == 1) {
        const media::MediaInfo a = media::probe(film), b = media::probe(done[0].output);
        check(b.codec == "WLC1" && b.width == a.width && b.height == a.height && std::abs(b.duration - a.duration) < 0.1 &&
              std::abs(b.fps - a.fps) < 0.01 && b.audio_tracks == a.audio_tracks, "new file has the same picture size, length, rate and audio");
        std::cout << "guessed " << guess << " s and " << guess_bytes / 1e6 << " MB, took " << took << " s and " << done[0].bytes / 1e6 << " MB\n";
        check(guess_bytes > done[0].bytes * 0.4 && guess_bytes < done[0].bytes * 2.5, "size was guessed about right");
    }

    c.ask(item(film, 3));
    c.accept();
    check(until([&] { return c.items().back().state == State::Running && partials() == 1; }, 40), "second conversion starts");
    c.cancel_all();
    check(until([&] { return partials() == 0; }, 10), "canceled conversion leaves no half file");
    c.ask(item(film, 3));
    c.accept();
    until([&] { return !c.busy(); }, 300);
    done = c.collect();
    check(done.size() == 1 && done[0].output.find("_wlc1 2.mov") != std::string::npos, "an existing file is never overwritten");

    { FILE* f = std::fopen(broken.c_str(), "wb"); if (f) { std::fputs("ingen film", f); std::fclose(f); } }
    c.ask(item(broken, 4));
    c.accept();
    until([&] { return !c.busy(); }, 60);
    check(c.items().back().state == State::Failed && !c.items().back().message.empty(), "broken file fails: " + c.items().back().message);

    c.ask(item(film, 5));
    c.accept();
    until([&] { return partials() == 1; }, 40);
    c.stop();
    check(partials() == 0, "quitting leaves no half file");
    check(fs::file_size(fs::u8path(film)) == original, "the original is untouched");
    return failed ? 1 : 0;
}
