#include "render/cards.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#endif

namespace render {

#if defined(_WIN32)
namespace {
std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.resize(size_t(n) - 1);
    return s;
}

// Samma ställe som Inställningar > Bildskärm > Grafik i Windows. Finns kortet inte längre väljer Windows ett annat.
const wchar_t* const KEY = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";

std::wstring own_path() {
    std::wstring p(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, p.data(), DWORD(p.size()));
    p.resize(n < p.size() ? n : 0);
    return p;
}

std::wstring preference() {
    wchar_t v[512] = L"";
    DWORD size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, KEY, own_path().c_str(), RRF_RT_REG_SZ, nullptr, v, &size) != ERROR_SUCCESS) return {};
    return v;
}
}

std::vector<std::string> cards() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> out;
        const HMODULE dll = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return out;
        using Create = HRESULT(WINAPI*)(REFIID, void**);
        const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(dll, "CreateDXGIFactory1")));
        IDXGIFactory1* factory = nullptr;
        if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
            IDXGIAdapter1* a = nullptr;
            for (UINT i = 0; factory->EnumAdapters1(i, &a) == S_OK; ++i) {
                DXGI_ADAPTER_DESC1 d{};
                if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) out.push_back(utf8(d.Description));
                a->Release();
            }
            factory->Release();
        }
        return out;
    }();
    return list;
}

std::string card_of_screen(int x, int y, int w, int h) {
    const HMONITOR m = MonitorFromPoint(POINT{x + w / 2, y + h / 2}, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    if (!m || !GetMonitorInfoW(m, &info)) return {};
    for (DWORD i = 0;; ++i) {
        DISPLAY_DEVICEW d{};
        d.cb = sizeof d;
        if (!EnumDisplayDevicesW(nullptr, i, &d, 0)) return {};
        if (lstrcmpiW(d.DeviceName, info.szDevice) == 0) return utf8(d.DeviceString);
    }
}

CardChoice card_choice() { return preference().find(L"GpuPreference=1;") != std::wstring::npos ? CardChoice::PowerSaving : CardChoice::Fastest; }

bool choose_card(CardChoice c) {
    const std::wstring path = own_path();
    if (path.empty()) return false;
    // Behåll det andra som Windows kan ha sparat i samma värde.
    std::wstring rest = preference();
    const size_t at = rest.find(L"GpuPreference=");
    if (at != std::wstring::npos) { const size_t end = rest.find(L';', at); rest.erase(at, end == std::wstring::npos ? std::wstring::npos : end - at + 1); }
    const std::wstring v = (c == CardChoice::PowerSaving ? L"GpuPreference=1;" : L"GpuPreference=2;") + rest;
    return RegSetKeyValueW(HKEY_CURRENT_USER, KEY, path.c_str(), REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
#else
std::vector<std::string> cards() { return {}; }
std::string card_of_screen(int, int, int, int) { return {}; }
CardChoice card_choice() { return CardChoice::Fastest; }
bool choose_card(CardChoice) { return false; }
#endif

}
