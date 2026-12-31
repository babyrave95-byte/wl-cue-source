// Test av det som binder ihop flera datorer: klockan, filnamnen, vem som får ansluta och filer som avbryts på vägen.
#include "sync/group.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>

using namespace netsync;
namespace fs = std::filesystem;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::cerr << "line " << __LINE__ << ": " #x "\n"; ++failed; } } while (0)

static bool wait_for(const std::function<bool()>& f, double s) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(s);
    while (std::chrono::steady_clock::now() < end) { if (f()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    return f();
}
static std::string contents(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }

int main() {
    // Klockan: ojämnt nät där svaret ofta tar längre väg än frågan, och kristaller som går 80 miljondelar olika.
    for (const double jitter : {0.0005, 0.004, 0.02}) {
        std::mt19937 dice(1);
        std::exponential_distribution<double> late(1 / jitter);
        FollowClock c;
        double worst = 0, step = 0, before = 0;
        for (int k = 0; k < 6000; ++k) {
            const double t = 100 + k * 0.1, there = 0.0002 + late(dice), back = 0.0002 + late(dice) * 1.5;
            auto theirs = [](double x) { return 5000 + x * 1.00008; };
            c.sample(t, t + there + back, theirs(t + there));
            const double at = t + 0.099, e = c.now(at) - theirs(at);
            if (k > 300) { worst = std::max(worst, std::abs(e)); step = std::max(step, std::abs(e - before)); }
            before = e;
        }
        std::printf("clock with %.1f ms jitter: worst %.2f ms, largest step %.2f ms\n", jitter * 1000, worst * 1000, step * 1000);
        CHECK(worst < std::max(0.001, jitter * 0.6));
    }
    {   // Huvuddatorn startar om: klockan ska byta direkt
        FollowClock c;
        for (int k = 0; k < 50; ++k) c.sample(k * 0.1, k * 0.1 + 0.001, 1000 + k * 0.1 + 0.0005);
        for (int k = 50; k < 90; ++k) c.sample(k * 0.1, k * 0.1 + 0.001, 3 + k * 0.1 + 0.0005);
        CHECK(std::abs(c.now(9) - 12) < 0.001);
    }
    {   // Ljudkortets klocka flyttar sig 10 ms när det har kommit igång: ikapp inom ett par sekunder, utan att svänga över
        FollowClock c;
        double over = 0;
        for (int k = 0; k < 200; ++k) {
            const double t = k * 0.1, shift = k < 10 ? 0 : -0.010;
            c.sample(t, t + 0.0004, 50 + t + 0.0002 + shift);
            const double e = c.now(t) - (50 + t + shift);
            if (k > 10) over = std::min(over, e);
            if (k > 80) CHECK(std::abs(e) < 0.0003);
        }
        CHECK(over > -0.0005);
    }
    CHECK(safe_name("film åäö.mov") && safe_name("a (2).mp4"));
    for (const char* n : {"", ".", "..", "../a", "a/b", "a\\b", "C:x", ".dold", "a.", "a\n"}) CHECK(!safe_name(n));
    std::map<std::string, std::string> names;
    auto f = name_files({"/a/Film.mov", "/b/film.mov", "/a/Film.mov"}, names);
    CHECK(f.size() == 2 && f[0].name == "Film.mov" && f[1].name == "film (2).mov");
    f = name_files({"/0/film.mov", "/b/film.mov", "/a/Film.mov"}, names);
    CHECK(f[1].name == "film (2).mov" && f[2].name == "Film.mov" && f[0].name == "film (3).mov");    // de gamla byter inte namn

    const fs::path dir = fs::temp_directory_path() / ("wlcue-group-" + random_id(4));
    fs::create_directories(dir / "src");
    {
        std::mt19937_64 dice(7);
        std::ofstream big(dir / "src" / "big.bin", std::ios::binary);
        for (int k = 0; k < 40 * 131072; ++k) { const uint64_t v = dice(); big.write(reinterpret_cast<const char*>(&v), 8); }
        std::ofstream(dir / "src" / "empty.bin");
    }
    uint64_t size = 0;
    const std::string mark = mark_of((dir / "src" / "big.bin").u8string(), size);
    CHECK(size == 40 * 1048576u && !mark.empty() && mark != mark_of((dir / "src" / "empty.bin").u8string(), size));

    Config m;
    m.role = Role::Main; m.id = "m"; m.name = "Main"; m.token = "mt"; m.port = 4897; m.folder = (dir / "main").u8string();
    Group main;
    main.set_clock([] { return 1.0; });
    main.start(m);
    names.clear();
    main.set_show("{\"a\":1}", name_files({(dir / "src" / "big.bin").u8string(), (dir / "src" / "empty.bin").u8string()}, names));
    main.set_busy(true);                                     // långsamt, så att det går att avbryta mitt i
    Config c;
    c.role = Role::Follower; c.id = "f"; c.name = "Follower"; c.token = "ft"; c.port = 4897; c.host = "127.0.0.1"; c.folder = (dir / "got").u8string();
    Group follower;
    follower.start(c);
    CHECK(wait_for([&] { return main.peers().size() == 1; }, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::string show;
    CHECK(follower.status().waiting && !follower.take_show(show) && !fs::exists(dir / "got"));       // inget före ett ja
    main.allow("f");
    CHECK(wait_for([&] { return follower.take_show(show); }, 5) && show == "{\"a\":1}");
    const fs::path part = dir / "got" / (".big.bin." + mark + ".part");
    CHECK(wait_for([&] { std::error_code ec; return fs::exists(part, ec) && fs::file_size(part, ec) > 8 * 1048576u; }, 10));
    follower.stop();                                         // sladden åker ur
    const uint64_t had = fs::exists(part) ? fs::file_size(part) : 0;
    CHECK(had > 8 * 1048576u && had < 40 * 1048576u && !fs::exists(dir / "got" / "big.bin"));
    CHECK(main.config_changed() && main.config().allowed.size() == 1);
    main.set_busy(false);
    Config thief = c;                                        // samma namn men fel hemlighet
    thief.token = "x"; thief.folder = (dir / "thief").u8string();
    { Group t; t.start(thief); std::this_thread::sleep_for(std::chrono::milliseconds(800)); CHECK(!t.status().connected && !t.take_show(show) && !fs::exists(dir / "thief")); }
    follower.start(c);
    CHECK(wait_for([&] { return follower.status().files == 2; }, 10));
    std::printf("resumed at %.1f of 40 MB\n", double(had) / 1048576);
    CHECK(contents(dir / "got" / "big.bin") == contents(dir / "src" / "big.bin") && fs::exists(dir / "got" / "empty.bin") && !fs::exists(part));
    // Filen byts ut på huvuddatorn, med samma storlek
    { std::fstream b(dir / "src" / "big.bin", std::ios::binary | std::ios::in | std::ios::out); b.write("nytt innehall", 13); }
    fs::last_write_time(dir / "src" / "big.bin", fs::file_time_type::clock::now() + std::chrono::seconds(2));
    main.set_show("{\"a\":2}", name_files({(dir / "src" / "big.bin").u8string()}, names));
    CHECK(wait_for([&] { return follower.take_show(show) && show == "{\"a\":2}"; }, 5));
    // Läser bara början, och inte hela tiden: på Windows går en öppen fil inte att ersätta.
    auto first = [](const fs::path& p) { std::string s(13, ' '); std::ifstream f(p, std::ios::binary); f.read(s.data(), 13); return s; };
    auto replaced = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); return first(dir / "got" / "big.bin") == "nytt innehall"; };
#if defined(_WIN32)
    {
        std::ifstream open(dir / "got" / "big.bin", std::ios::binary);         // som en film som visas
        CHECK(wait_for([&] { return !follower.take_in_use().empty(); }, 10));
        CHECK(follower.status().error.find("in use") != std::string::npos);
    }
#endif
    CHECK(wait_for(replaced, 10));
    // En extra dator ändrar visningen. Utan huvuddatorns ja händer inget.
    Group::Sent sent;
    Group::Edit edit;
    std::string pressed;
    fs::create_directories(dir / "new");
    std::ofstream(dir / "new" / "big.bin", std::ios::binary) << "en annan film med samma namn";
    std::vector<File> push{{"big.bin", (dir / "new" / "big.bin").u8string()}};
    const std::string change = "{\"add\":[{\"id\":9,\"fields\":{\"file\":\"big.bin\"}}]}";
    const auto asked = std::chrono::steady_clock::now();
    follower.send_edit(change, push);
    CHECK(wait_for([&] { return follower.take_sent(sent); }, 8) && std::chrono::steady_clock::now() - asked < std::chrono::seconds(3) && !sent.ok && !main.take_edit(edit));
    follower.order("{\"type\":\"order\",\"what\":\"go\"}");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!main.take_order(pressed));
    main.set_edit("f", true);
    CHECK(wait_for([&] { return follower.may_edit(); }, 5));
    follower.order("{\"type\":\"order\",\"what\":\"go\"}");
    CHECK(wait_for([&] { return main.take_order(pressed); }, 5) && pressed.find("go") != std::string::npos);
    follower.send_edit(change, push);
    CHECK(wait_for([&] { return main.take_edit(edit); }, 8));
    CHECK(edit.files.count("big (2).bin") && contents(fs::u8path(edit.files["big (2).bin"])) == "en annan film med samma namn" && edit.changes.find("big (2).bin") != std::string::npos);
    CHECK(first(dir / "src" / "big.bin") == "nytt innehall");
    main.set_show("{\"a\":3}", {}, edit.id);
    main.edit_done(edit.id, "");
    CHECK(wait_for([&] { return follower.take_sent(sent); }, 5) && sent.ok && sent.edit == edit.id && sent.renamed["big.bin"] == "big (2).bin");
    uint64_t with = 0;
    CHECK(wait_for([&] { return follower.take_show(show, &with) && with == edit.id; }, 5) && show == "{\"a\":3}");
    // Samma film skickas två gånger samtidigt, som när den extra datorn startas om mitt i. Båda ska komma fram.
    {
        std::ofstream(dir / "new" / "twice.bin", std::ios::binary) << std::string(30 << 20, 'x');
        const std::vector<File> film{{"twice.bin", (dir / "new" / "twice.bin").u8string()}};
        Group again;
        again.start(c);
        main.set_busy(true);
        follower.send_edit(change, film);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        again.send_edit(change, film);
        Group::Sent one, two;
        bool a = false, b = false;
        CHECK(wait_for([&] {
            if (main.take_edit(edit)) main.edit_done(edit.id, "");
            a = a || follower.take_sent(one);
            b = b || again.take_sent(two);
            return a && b;
        }, 20));
        CHECK(one.ok && two.ok);
        if (!one.ok || !two.ok) std::cerr << one.error << " / " << two.error << "\n";
        main.set_busy(false);
        size_t left = 0;
        for (const auto& f : fs::directory_iterator(fs::u8path(main.config().folder))) if (f.path().extension() == ".in") ++left;
        CHECK(left == 0);
        again.stop();
    }
    main.set_edit("f", false);
    CHECK(wait_for([&] { return !follower.may_edit(); }, 5));
    // Huvuddatorn tar bort följaren
    main.forget("f");
    CHECK(wait_for([&] { const auto s = follower.status(); return !s.connected || s.waiting; }, 5));
    CHECK(wait_for([&] { const auto p = main.peers(); return p.size() == 1 && !p[0].allowed; }, 5));
    follower.stop();
    main.stop();
    fs::remove_all(dir);
    std::cout << (failed ? "group test failed\n" : "group test ok\n");
    return failed != 0;
}
