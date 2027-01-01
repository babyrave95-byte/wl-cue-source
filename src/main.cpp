// WL Cue: cue-baserad uppspelning av video, ljud, bild och text för föreställningar och evenemang.
#include "app.h"
#include "crash_log_ffmpeg.h"
#include "convert/worker.h"
#include "render/gl_api.h"

#if defined(_WIN32)
// Bärbara datorer med två grafikkort ska använda det snabba.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#include <windows.h>
#include <mmsystem.h>
#endif

int main(int argc, char** argv) {
    int worker_code = 0;
    if (convert::run_as_worker(argc, argv, worker_code)) return worker_code;
    crashlog::start("WL Cue", WLCUE_VERSION);
    crashlog::listen_to_ffmpeg();
#if defined(_WIN32)
    // Ljud och bild ska få processortid före allt annat i bakgrunden.
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    timeBeginPeriod(1);
#endif
    App app;
    if (!app.init(argc, argv)) {
        app.shutdown();
        crashlog::stop();
        return app.selftest_result ? app.selftest_result : 1;
    }
    app.run();
    app.shutdown();
    crashlog::stop();
#if defined(_WIN32)
    timeEndPeriod(1);
#endif
    return app.selftest_result;
}
