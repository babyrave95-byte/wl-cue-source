#include "perf/perf_monitor.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi1_4.h>
#include <map>
#include <string>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <libproc.h>
#include <mach/mach.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace perf {

using Clock = std::chrono::steady_clock;

struct Monitor::Impl {
    Clock::time_point last = Clock::now();
    int frames = 0;
    double max_ms = 0, sum_ms = 0;
    uint64_t media_bytes = 0, media_last = 0, upload_bytes = 0, upload_last = 0;
    double proc_cpu_last = -1, sys_busy_last = -1, sys_total_last = -1;
    uint64_t io_last = 0;
    bool io_init = false;
#if defined(_WIN32)
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER gpu = nullptr;
    IDXGIAdapter3* adapter = nullptr;
    std::string pid_tag;
#endif

    Impl() {
#if defined(_WIN32)
        pid_tag = "pid_" + std::to_string(GetCurrentProcessId()) + "_";
        if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
            if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &gpu) != ERROR_SUCCESS) gpu = nullptr;
            PdhCollectQueryData(query);
        }
        IDXGIFactory1* factory = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
            // Grafikkortet med mest eget minne (inte det inbyggda i en bärbar dator med två kort).
            SIZE_T best = 0;
            IDXGIAdapter1* a = nullptr;
            for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 desc{};
                a->GetDesc1(&desc);
                IDXGIAdapter3* a3 = nullptr;
                if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.DedicatedVideoMemory >= best &&
                    SUCCEEDED(a->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&a3)))) {
                    if (adapter) adapter->Release();
                    adapter = a3;
                    best = desc.DedicatedVideoMemory;
                }
                a->Release();
            }
            factory->Release();
        }
#endif
    }
    ~Impl() {
#if defined(_WIN32)
        if (query) PdhCloseQuery(query);
        if (adapter) adapter->Release();
#endif
    }

#if defined(__APPLE__)
    // Grafikens belastning, för hela datorn: samma siffror som Aktivitetskontroll. macOS säger inte hur mycket som är WL Cues.
    static void gpu(Snapshot& s, double ram_mb) {
        io_iterator_t it = 0;
        if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &it) != KERN_SUCCESS) return;
        double top = -1, used = -1;
        for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
            CFTypeRef d = IORegistryEntryCreateCFProperty(o, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
            if (!d) continue;
            auto number = [&](CFStringRef key) {
                double v = -1;
                CFTypeRef x = CFGetTypeID(d) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(CFDictionaryRef(d), key) : nullptr;
                if (x && CFGetTypeID(x) == CFNumberGetTypeID()) CFNumberGetValue(CFNumberRef(x), kCFNumberDoubleType, &v);
                return v;
            };
            top = std::max(top, number(CFSTR("Device Utilization %")));
            used = std::max(used, number(CFSTR("In use system memory")));
            CFRelease(d);
        }
        IOObjectRelease(it);
        s.gpu_util = std::min(100.0, top);
        if (used >= 0) { s.vram_used_mb = used / 1048576.0; s.vram_budget_mb = ram_mb; }   // grafiken delar datorns minne
    }
#endif

    void sample(Snapshot& s, double dt) {
        s.cpu_cores = int(std::max(1u, std::thread::hardware_concurrency()));
#if defined(_WIN32)
        FILETIME made, ended, kernel, user, idle, skernel, suser;
        auto sec = [](const FILETIME& t) { return double(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) * 1e-7; };
        if (GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user)) {
            const double cpu = sec(kernel) + sec(user);
            if (proc_cpu_last >= 0) s.cpu_process = 100.0 * (cpu - proc_cpu_last) / (dt * s.cpu_cores);
            proc_cpu_last = cpu;
        }
        if (GetSystemTimes(&idle, &skernel, &suser)) {
            const double total = sec(skernel) + sec(suser), busy = total - sec(idle); // kernel innehåller idle
            if (sys_total_last >= 0 && total > sys_total_last) s.cpu_system = 100.0 * (busy - sys_busy_last) / (total - sys_total_last);
            sys_busy_last = busy;
            sys_total_last = total;
        }
        IO_COUNTERS io{};
        if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
            if (io_init) s.disk_read_mb = double(io.ReadTransferCount - io_last) / dt / 1e6;
            io_last = io.ReadTransferCount;
            io_init = true;
        }
        PROCESS_MEMORY_COUNTERS pmc{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) s.ram_mb = double(pmc.WorkingSetSize) / 1048576.0;
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof ms;
        if (GlobalMemoryStatusEx(&ms)) s.ram_system_pct = ms.dwMemoryLoad;
        if (query && gpu && PdhCollectQueryData(query) == ERROR_SUCCESS) {
            DWORD size = 0, count = 0;
            if (PdhGetFormattedCounterArrayW(gpu, PDH_FMT_DOUBLE, &size, &count, nullptr) == PDH_MORE_DATA && size) {
                std::vector<unsigned char> buf(size);
                auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
                if (PdhGetFormattedCounterArrayW(gpu, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS) {
                    // Summera per grafikkort (luid), ta det mest belastade.
                    std::map<std::string, double> per_adapter;
                    double self = 0;
                    for (DWORD i = 0; i < count; ++i) {
                        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
                        char name[512] = {};
                        WideCharToMultiByte(CP_UTF8, 0, items[i].szName, -1, name, sizeof name - 1, nullptr, nullptr);
                        const std::string n = name;
                        const size_t l = n.find("luid_"), p = n.find("_phys");
                        const std::string luid = l != std::string::npos && p != std::string::npos ? n.substr(l, p - l) : "gpu";
                        per_adapter[luid] += items[i].FmtValue.doubleValue;
                        if (n.find(pid_tag) != std::string::npos) self += items[i].FmtValue.doubleValue;
                    }
                    double top = 0;
                    for (auto& [k, v] : per_adapter) top = std::max(top, v);
                    s.gpu_util = std::min(100.0, top);
                    s.gpu_util_self = std::min(100.0, self);
                }
            }
        }
        if (adapter) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                s.vram_used_mb = double(info.CurrentUsage) / 1048576.0;
                s.vram_budget_mb = double(info.Budget) / 1048576.0;
            }
        }
#elif defined(__APPLE__)
        rusage ru{};
        getrusage(RUSAGE_SELF, &ru);
        const double cpu = double(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) + double(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
        if (proc_cpu_last >= 0) s.cpu_process = 100.0 * (cpu - proc_cpu_last) / (dt * s.cpu_cores);
        proc_cpu_last = cpu;
        mach_task_basic_info info{};
        mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
        if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &n) == KERN_SUCCESS)
            s.ram_mb = double(info.resident_size) / 1048576.0;
        const mach_port_t host = mach_host_self();
        host_cpu_load_info load{};
        n = HOST_CPU_LOAD_INFO_COUNT;
        if (host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&load), &n) == KERN_SUCCESS) {
            double total = 0;
            for (natural_t t : load.cpu_ticks) total += t;
            const double busy = total - load.cpu_ticks[CPU_STATE_IDLE];
            if (sys_total_last >= 0 && total > sys_total_last) s.cpu_system = 100.0 * (busy - sys_busy_last) / (total - sys_total_last);
            sys_busy_last = busy;
            sys_total_last = total;
        }
        uint64_t ram = 0;
        size_t size = sizeof ram;
        sysctlbyname("hw.memsize", &ram, &size, nullptr, 0);
        vm_statistics64 vm{};
        n = HOST_VM_INFO64_COUNT;
        if (ram && host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &n) == KERN_SUCCESS) {
            // Som "Använt minne" i Aktivitetskontroll: program, låst och komprimerat, inte filcachen.
            const double pages = double(vm.internal_page_count) - vm.purgeable_count + vm.wire_count + vm.compressor_page_count;
            s.ram_system_pct = 100.0 * pages * double(vm_kernel_page_size) / double(ram);
        }
        mach_port_deallocate(mach_task_self(), host);
        rusage_info_v2 io{};
        if (proc_pid_rusage(getpid(), RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&io)) == 0) {
            if (io_init) s.disk_read_mb = double(io.ri_diskio_bytesread - io_last) / dt / 1e6;
            io_last = io.ri_diskio_bytesread;
            io_init = true;
        }
        gpu(s, double(ram) / 1048576.0);
#else
        {
            std::ifstream f("/proc/self/stat");
            std::string line;
            std::getline(f, line);
            const size_t close = line.rfind(')');
            if (close != std::string::npos) {
                std::istringstream ss(line.substr(close + 2));
                std::string field;
                double utime = 0, stime = 0;
                for (int i = 3; ss >> field; ++i) {
                    if (i == 14) utime = std::stod(field);
                    if (i == 15) { stime = std::stod(field); break; }
                }
                const double cpu = (utime + stime) / double(sysconf(_SC_CLK_TCK));
                if (proc_cpu_last >= 0) s.cpu_process = 100.0 * (cpu - proc_cpu_last) / (dt * s.cpu_cores);
                proc_cpu_last = cpu;
            }
        }
        {
            std::ifstream f("/proc/stat");
            std::string cpu;
            double v[8] = {};
            f >> cpu;
            for (double& x : v) f >> x;
            const double idle = v[3] + v[4], total = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
            if (sys_total_last >= 0 && total > sys_total_last) s.cpu_system = 100.0 * ((total - idle) - sys_busy_last) / (total - sys_total_last);
            sys_busy_last = total - idle;
            sys_total_last = total;
        }
        {
            std::ifstream f("/proc/self/io");
            std::string key;
            uint64_t value = 0;
            while (f >> key >> value) {
                if (key == "rchar:") {
                    if (io_init) s.disk_read_mb = double(value - io_last) / dt / 1e6;
                    io_last = value;
                    io_init = true;
                }
            }
        }
        {
            std::ifstream f("/proc/self/status");
            std::string line;
            while (std::getline(f, line))
                if (line.rfind("VmRSS:", 0) == 0) s.ram_mb = std::stod(line.substr(6)) / 1024.0;
        }
        {
            std::ifstream f("/proc/meminfo");
            std::string key;
            double total = 0, avail = 0, v = 0;
            std::string unit;
            while (f >> key >> v >> unit) {
                if (key == "MemTotal:") total = v;
                if (key == "MemAvailable:") avail = v;
            }
            if (total > 0) s.ram_system_pct = 100.0 * (1.0 - avail / total);
        }
#endif
        s.cpu_process = std::clamp(s.cpu_process, 0.0, 100.0);
        s.cpu_system = std::clamp(s.cpu_system, 0.0, 100.0);
    }
};

Monitor::Monitor() : d_(new Impl) {}
Monitor::~Monitor() { delete d_; }

void Monitor::frame(double ms) {
    ++d_->frames;
    d_->sum_ms += ms;
    d_->max_ms = std::max(d_->max_ms, ms);
    frame_history.push_back(float(ms));
    if (frame_history.size() > 240) frame_history.erase(frame_history.begin(), frame_history.end() - 240);
}

void Monitor::set_counters(uint64_t media, uint64_t upload) {
    d_->media_bytes = media;
    d_->upload_bytes = upload;
}

bool Monitor::tick() {
    const auto now = Clock::now();
    const double dt = std::chrono::duration<double>(now - d_->last).count();
    if (dt < 1.0) return false;
    snap.ui_fps = d_->frames / dt;
    snap.frame_ms = d_->frames ? d_->sum_ms / d_->frames : 0;
    snap.frame_ms_max = d_->max_ms;
    // Räknarna börjar om när cuer slutar; en minskning räknas som noll.
    snap.media_read_mb = d_->media_bytes >= d_->media_last ? double(d_->media_bytes - d_->media_last) / dt / 1e6 : 0;
    snap.upload_mb = d_->upload_bytes >= d_->upload_last ? double(d_->upload_bytes - d_->upload_last) / dt / 1e6 : 0;
    d_->media_last = d_->media_bytes;
    d_->upload_last = d_->upload_bytes;
    d_->sample(snap, dt);
    d_->frames = 0;
    d_->sum_ms = d_->max_ms = 0;
    d_->last = now;
    return true;
}

}
