#include "convert/worker.h"
#include "wlc_transcode.h"

extern "C" {
#include <libavutil/log.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <csignal>
#include <sys/resource.h>
#endif

namespace convert {

// En rad till huvudprogrammet. false = ingen lyssnar längre.
static bool say(std::string line) {
    std::replace(line.begin(), line.end(), '\n', ' ');
    line += "\n";
    return std::fwrite(line.data(), 1, line.size(), stdout) == line.size() && std::fflush(stdout) == 0;
}

bool run_as_worker(int argc, char** argv, int& exit_code) {
    if (argc != 5 || std::strcmp(argv[1], "--convert") != 0) return false;
#if defined(_WIN32)
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   // ingen felruta mitt i en föreställning
#else
    setpriority(PRIO_PROCESS, 0, 10);
    std::signal(SIGPIPE, SIG_IGN);
#endif
    av_log_set_level(AV_LOG_QUIET);
    std::atomic<bool> cancel{false};
    TranscodeOptions o;
    o.wlc1_quality = std::clamp(std::atoi(argv[2]), 1, 4);
    o.input = argv[3];
    o.output = argv[4];
    o.target = TargetCodec::WLC1;
    o.cancel = &cancel;
    auto last = std::chrono::steady_clock::time_point{};
    o.progress = [&](float, const std::string& text) {
        unsigned long long frame = 0, total = 0;
        if (std::sscanf(text.c_str(), "Encoding frame %llu / %llu", &frame, &total) < 1) return;
        const auto t = std::chrono::steady_clock::now();
        if (t - last < std::chrono::milliseconds(100)) return;
        last = t;
        // Har huvudprogrammet försvunnit ska konverteringen inte fortsätta i det dolda.
        if (!say("P " + std::to_string(frame) + " " + std::to_string(total))) cancel = true;
    };
    const TranscodeResult r = transcode_file(o);
    say((r.ok ? "OK " : "ERR ") + r.message);
    exit_code = r.ok ? 0 : 1;
    return true;
}

}
