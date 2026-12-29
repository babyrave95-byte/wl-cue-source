#include "ui/dialogs.h"
#include <cstdio>
#include <sstream>

#if defined(_WIN32)
#include <windows.h>
#include <shobjidl.h>
#elif defined(__APPLE__)
#include "platform/mac.h"
#include <SDL.h>
#endif

namespace ui {

#if defined(_WIN32)
static std::string narrow(const wchar_t* w) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string s(size_t(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), size, nullptr, nullptr);
    return s;
}
static std::wstring widen(const std::string& s) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (size <= 1) return {};
    std::wstring w(size_t(size - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), size);
    return w;
}

static void set_filter(IFileDialog* d, FileFilter f) {
    COMDLG_FILTERSPEC media[] = {
        {L"Media", L"*.mov;*.mp4;*.m4v;*.mkv;*.avi;*.mxf;*.wlc;*.wlc2;*.webm;*.wav;*.aif;*.aiff;*.mp3;*.flac;*.ogg;*.m4a;*.png;*.jpg;*.jpeg;*.tif;*.tiff;*.bmp;*.tga;*.exr;*.webp"},
        {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC audio[] = {{L"Audio", L"*.wav;*.aif;*.aiff;*.mp3;*.flac;*.ogg;*.m4a;*.aac;*.mov;*.mp4;*.wlc"}, {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC video[] = {{L"Video", L"*.mov;*.mp4;*.m4v;*.mkv;*.avi;*.mxf;*.wlc;*.wlc2;*.webm;*.ts"}, {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC image[] = {{L"Images", L"*.png;*.jpg;*.jpeg;*.tif;*.tiff;*.bmp;*.tga;*.exr;*.webp;*.gif"}, {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC font[] = {{L"Fonts", L"*.ttf;*.otf;*.ttc"}, {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC ws[] = {{L"WL Cue workspace", L"*.wlcue"}, {L"All files", L"*.*"}};
    switch (f) {
        case FileFilter::Media: d->SetFileTypes(2, media); break;
        case FileFilter::Audio: d->SetFileTypes(2, audio); break;
        case FileFilter::Video: d->SetFileTypes(2, video); break;
        case FileFilter::Image: d->SetFileTypes(2, image); break;
        case FileFilter::Font: d->SetFileTypes(2, font); break;
        case FileFilter::Workspace: d->SetFileTypes(2, ws); d->SetDefaultExtension(L"wlcue"); break;
    }
}
#elif defined(__APPLE__)
static std::vector<std::string> extensions(FileFilter f) {
    switch (f) {
        case FileFilter::Media: return {"mov", "mp4", "m4v", "mkv", "avi", "mxf", "wlc", "wlc2", "webm", "ts", "wav", "aif", "aiff", "mp3", "flac", "ogg", "m4a", "aac",
                                        "png", "jpg", "jpeg", "tif", "tiff", "bmp", "tga", "exr", "webp", "gif"};
        case FileFilter::Audio: return {"wav", "aif", "aiff", "mp3", "flac", "ogg", "m4a", "aac", "mov", "mp4", "wlc"};
        case FileFilter::Video: return {"mov", "mp4", "m4v", "mkv", "avi", "mxf", "wlc", "wlc2", "webm", "ts"};
        case FileFilter::Image: return {"png", "jpg", "jpeg", "tif", "tiff", "bmp", "tga", "exr", "webp", "gif"};
        case FileFilter::Font: return {"ttf", "otf", "ttc"};
        case FileFilter::Workspace: return {"wlcue"};
    }
    return {};
}
// Det som skrevs i rutan har SDL också sett. Utan det här skulle ett mellanslag i ett filnamn bli ett GO.
static void forget_keys() {
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_KEYDOWN, SDL_TEXTINPUT);
    SDL_ResetKeyboard();
}
#else
static std::vector<std::string> run_lines(const std::string& cmd) {
    std::vector<std::string> out;
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return out;
    char buf[4096];
    std::string all;
    while (fgets(buf, sizeof buf, pipe)) all += buf;
    pclose(pipe);
    std::istringstream ss(all);
    std::string line;
    while (std::getline(ss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (!line.empty()) out.push_back(line);
    }
    return out;
}
#endif

std::vector<std::string> open_files(const char* title, FileFilter filter, bool multiple) {
    std::vector<std::string> result;
#if defined(_WIN32)
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileOpenDialog* d = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
        DWORD options = 0;
        d->GetOptions(&options);
        d->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (multiple ? FOS_ALLOWMULTISELECT : 0));
        d->SetTitle(widen(title).c_str());
        set_filter(d, filter);
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(d->Show(GetActiveWindow())) && SUCCEEDED(d->GetResults(&items))) {
            DWORD n = 0;
            items->GetCount(&n);
            for (DWORD i = 0; i < n; ++i) {
                IShellItem* item = nullptr;
                PWSTR path = nullptr;
                if (SUCCEEDED(items->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    result.push_back(narrow(path));
                    CoTaskMemFree(path);
                }
                if (item) item->Release();
            }
            items->Release();
        }
        d->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
#elif defined(__APPLE__)
    result = mac::open_files(title, extensions(filter), multiple);
    forget_keys();
#else
    (void)filter;
    result = run_lines(std::string("zenity --file-selection ") + (multiple ? "--multiple --separator='\n' " : "") + "--title=\"" + title + "\" 2>/dev/null");
#endif
    return result;
}

std::string save_file(const char* title, const std::string& suggested) {
    std::string result;
#if defined(_WIN32)
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileSaveDialog* d = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
        d->SetTitle(widen(title).c_str());
        set_filter(d, FileFilter::Workspace);
        d->SetFileName(widen(suggested).c_str());
        IShellItem* item = nullptr;
        if (SUCCEEDED(d->Show(GetActiveWindow())) && SUCCEEDED(d->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) { result = narrow(path); CoTaskMemFree(path); }
            item->Release();
        }
        d->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
#elif defined(__APPLE__)
    result = mac::save_file(title, suggested);
    forget_keys();
#else
    auto lines = run_lines(std::string("zenity --file-selection --save --confirm-overwrite --filename=\"") + suggested + "\" --title=\"" + title + "\" 2>/dev/null");
    if (!lines.empty()) result = lines[0];
#endif
    if (!result.empty() && result.size() > 0 && result.find(".wlcue") == std::string::npos) result += ".wlcue";
    return result;
}

}
