#include "convert/process.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace convert {

static void split(std::string& rest, const std::function<void(const std::string&)>& line) {
    size_t from = 0;
    for (size_t end; (end = rest.find('\n', from)) != std::string::npos; from = end + 1) {
        std::string s = rest.substr(from, end - from);
        if (!s.empty() && s.back() == '\r') s.pop_back();
        line(s);
    }
    rest.erase(0, from);
}

#if defined(_WIN32)

static std::wstring wide(const std::string& s) {
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], int(w.size()));
    return w;
}

// Citerar enligt reglerna i CommandLineToArgvW.
static std::wstring quote(const std::wstring& s) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

std::string own_program() {
    std::wstring w(32768, L'\0');
    w.resize(GetModuleFileNameW(nullptr, &w[0], DWORD(w.size())));
    std::string s(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], int(s.size()), nullptr, nullptr);
    return s;
}

int run_process(const std::vector<std::string>& args, const std::function<void(const std::string&)>& line,
                const std::function<bool()>& keep_going) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    // Bara röret ärvs. Annars följer nätverksportar och öppna filer med till det andra programmet.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> space(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = wr;
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(space.data());
    PROCESS_INFORMATION pi{};
    std::wstring command;
    for (const auto& a : args) command += (command.empty() ? L"" : L" ") + quote(wide(a));
    BOOL started = FALSE;
    if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
        if (UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &wr, sizeof wr, nullptr, nullptr))
            started = CreateProcessW(wide(args[0]).c_str(), &command[0], nullptr, nullptr, TRUE,
                                     EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS | CREATE_NO_WINDOW,
                                     nullptr, nullptr, &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    CloseHandle(wr);
    if (!started) { CloseHandle(rd); return -1; }
    std::string rest;
    bool killed = false;
    for (;;) {
        DWORD waiting = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &waiting, nullptr)) break;   // programmet är klart
        if (waiting) {
            char buf[4096];
            DWORD n = 0;
            if (!ReadFile(rd, buf, sizeof buf, &n, nullptr) || !n) break;
            rest.append(buf, n);
            split(rest, line);
        } else Sleep(20);
        if (!keep_going()) { TerminateProcess(pi.hProcess, 1); killed = true; break; }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    return killed ? -1 : int(code);
}

#else

std::string own_program() {
    char buf[PATH_MAX + 1] = "";
#if defined(__APPLE__)
    uint32_t size = sizeof buf;
    return _NSGetExecutablePath(buf, &size) == 0 ? buf : "";
#else
    const ssize_t n = readlink("/proc/self/exe", buf, PATH_MAX);
    return n > 0 ? std::string(buf, size_t(n)) : "";
#endif
}

int run_process(const std::vector<std::string>& args, const std::function<void(const std::string&)>& line,
                const std::function<bool()>& keep_going) {
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    int fd[2];
    if (pipe(fd) != 0) return -1;
    const int top = int(sysconf(_SC_OPEN_MAX));
    const pid_t pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return -1; }
    if (pid == 0) {
        dup2(fd[1], 1);
        for (int k = 3; k < (top > 0 && top < 65536 ? top : 65536); ++k) close(k);   // annars följer portar och filer med
        execv(argv[0], argv.data());
        _exit(127);
    }
    close(fd[1]);
    std::string rest;
    bool killed = false;
    for (;;) {
        pollfd p{fd[0], POLLIN, 0};
        const int r = poll(&p, 1, 40);
        if (r < 0 && errno != EINTR) break;
        if (r > 0) {
            char buf[4096];
            const ssize_t n = read(fd[0], buf, sizeof buf);
            if (n <= 0) break;
            rest.append(buf, size_t(n));
            split(rest, line);
        }
        if (!keep_going()) { kill(pid, SIGKILL); killed = true; break; }
    }
    close(fd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return killed || !WIFEXITED(status) ? -1 : WEXITSTATUS(status);
}

#endif

}
