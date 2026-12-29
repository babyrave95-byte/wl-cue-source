#if defined(_WIN32)
#include <windows.h>   // före SDL, som annars ber om en äldre version av Windows utan QueryDisplayConfig
#endif
#include "render/window_present.h"

#if defined(__APPLE__)
#include <SDL_syswm.h>
#include "platform/mac.h"
#endif

#if defined(_WIN32)
#include <SDL_syswm.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <iostream>
#include <string>
#include <vector>
#endif

namespace render {

#if defined(_WIN32)

namespace {

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

bool same(const LUID& a, const LUID& b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

// Grafikkortet som skärmen sitter på. DXGI duger inte att fråga: när ett program har bett om det snabba grafikkortet
// kan DXGI säga att alla skärmar sitter på det.
bool adapter_of_monitor(HMONITOR monitor, LUID& out) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return false;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return false;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        name.header.size = sizeof(name);
        name.header.adapterId = paths[i].sourceInfo.adapterId;
        name.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS && wcscmp(name.viewGdiDeviceName, mi.szDevice) == 0) {
            out = paths[i].sourceInfo.adapterId;
            return true;
        }
    }
    return false;
}

// En Direct3D-enhet på samma grafikkort som OpenGL, gemensam för alla fönster. Skapas första gången den behövs
// och ligger kvar tills programmet avslutas.
struct Bridge {
    HANDLE(WINAPI* open_device)(void*) = nullptr;
    HANDLE(WINAPI* add)(HANDLE, void*, GLuint, GLenum, GLenum) = nullptr;
    BOOL(WINAPI* remove)(HANDLE, HANDLE) = nullptr;
    BOOL(WINAPI* lock)(HANDLE, GLint, HANDLE*) = nullptr;
    BOOL(WINAPI* unlock)(HANDLE, GLint, HANDLE*) = nullptr;
    IDXGIFactory2* factory = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    HANDLE interop = nullptr;
    LUID gl_adapter{};
    bool know_adapter = false, ok = false;

    Bridge() {
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        if (!renderer || FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory)))) return;
        // OpenGL säger bara kortets namn, t.ex. "NVIDIA GeForce RTX 3070 Laptop GPU/PCIe/SSE2".
        IDXGIAdapter1* found = nullptr;
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; !found && factory->EnumAdapters1(i, &a) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            a->GetDesc1(&desc);
            std::string name;
            for (const wchar_t* p = desc.Description; *p; ++p) name += *p < 128 ? char(*p) : '?';
            if (!name.empty() && std::string(renderer).find(name) != std::string::npos) { found = a; gl_adapter = desc.AdapterLuid; }
            else a->Release();
        }
        if (!found) return;
        know_adapter = true;
        get(open_device, "wglDXOpenDeviceNV"); get(add, "wglDXRegisterObjectNV"); get(remove, "wglDXUnregisterObjectNV");
        get(lock, "wglDXLockObjectsNV"); get(unlock, "wglDXUnlockObjectsNV");
        if (open_device && add && remove && lock && unlock &&
            SUCCEEDED(D3D11CreateDevice(found, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) {
            IDXGIDevice1* dx = nullptr;
            if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(&dx)))) { dx->SetMaximumFrameLatency(2); dx->Release(); }
            interop = open_device(device);
            ok = interop != nullptr;
        }
        found->Release();
    }

    template <class F> static void get(F& f, const char* name) { f = reinterpret_cast<F>(SDL_GL_GetProcAddress(name)); }
};

Bridge& bridge() {
    static Bridge b;
    return b;
}

}

struct WindowPresenter::Impl {
    HMONITOR monitor = nullptr;
    // Ett fönster som en gång har visats genom Direct3D kan inte gå tillbaka till SwapBuffers.
    bool direct = false, failed = false;
    int w = 0, h = 0;
    IDXGISwapChain1* chain = nullptr;
    ID3D11Texture2D* shared = nullptr;
    GLuint shared_tex = 0, shared_fbo = 0;
    HANDLE object = nullptr;
    GLuint tex = 0, fbo = 0;             // här ritar programmet

    ~Impl() { free_images(); release(chain); }

    void free_images() {
        Bridge& b = bridge();
        if (shared_fbo) glDeleteFramebuffers(1, &shared_fbo);
        if (object) b.remove(b.interop, object);
        if (shared_tex) glDeleteTextures(1, &shared_tex);
        if (fbo) glDeleteFramebuffers(1, &fbo);
        if (tex) glDeleteTextures(1, &tex);
        shared_fbo = shared_tex = fbo = tex = 0;
        object = nullptr;
        release(shared);
        w = h = 0;
    }

    bool resize(HWND hwnd, int nw, int nh) {
        if (w == nw && h == nh) return true;
        Bridge& b = bridge();
        free_images();
        if (!chain) {
            DXGI_SWAP_CHAIN_DESC1 c{};
            c.Width = UINT(nw); c.Height = UINT(nh);
            c.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            c.SampleDesc.Count = 1;
            c.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            c.BufferCount = 3;
            c.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            if (FAILED(b.factory->CreateSwapChainForHwnd(b.device, hwnd, &c, nullptr, nullptr, &chain))) return false;
            b.factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
        } else if (FAILED(chain->ResizeBuffers(0, UINT(nw), UINT(nh), DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        D3D11_TEXTURE2D_DESC t{};
        t.Width = UINT(nw); t.Height = UINT(nh);
        t.MipLevels = t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count = 1;
        t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(b.device->CreateTexture2D(&t, nullptr, &shared))) return false;
        glGenTextures(1, &shared_tex);
        object = b.add(b.interop, shared, shared_tex, GL_TEXTURE_2D, 0x0001 /* WGL_ACCESS_READ_WRITE_NV */);
        if (!object || !b.lock(b.interop, 1, &object)) return false;
        const bool shared_ok = attach(shared_fbo, shared_tex);
        b.unlock(b.interop, 1, &object);
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, nw, nh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);
        if (!attach(fbo, tex) || !shared_ok) return false;
        w = nw; h = nh;
        return true;
    }

    static bool attach(GLuint& f, GLuint texture) {
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        const bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ok;
    }
};

void keep_inactive(SDL_Window* window) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!window || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return;
    const HWND hwnd = info.info.win.window;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE);
}

WindowPresenter::WindowPresenter() : d_(new Impl) {}
WindowPresenter::~WindowPresenter() = default;

GLuint WindowPresenter::begin(SDL_Window* window, int w, int h) {
    Impl& d = *d_;
    if (d.failed || w <= 0 || h <= 0) return 0;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return 0;
    const HWND hwnd = info.info.win.window;
    if (!d.direct) {
        const HMONITOR m = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (m == d.monitor) return 0;    // samma skärm som förra bilden: OpenGL visar
        d.monitor = m;
        Bridge& b = bridge();
        LUID screen{};
        if (!b.know_adapter || !b.ok || !adapter_of_monitor(m, screen) || same(screen, b.gl_adapter)) return 0;
        d.direct = true;
        std::cout << "window on another graphics card, shown through Direct3D" << std::endl;
    }
    if (!d.resize(hwnd, w, h)) {
        std::cerr << "Direct3D could not show the window, using OpenGL" << std::endl;
        d.free_images();
        release(d.chain);
        d.failed = true;
        return 0;
    }
    return d.fbo;
}

void WindowPresenter::end(SDL_Window* window, bool wait) {
    Impl& d = *d_;
    if (!d.direct || d.failed || !d.fbo) {
        SDL_GL_SetSwapInterval(wait ? 1 : 0);
        SDL_GL_SwapWindow(window);
        return;
    }
    Bridge& b = bridge();
    if (b.lock(b.interop, 1, &d.object)) {
        // Direct3D har överkanten först, OpenGL nederkanten.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, d.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, d.shared_fbo);
        glBlitFramebuffer(0, 0, d.w, d.h, 0, d.h, d.w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        b.unlock(b.interop, 1, &d.object);
        ID3D11Texture2D* back = nullptr;
        if (SUCCEEDED(d.chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)))) {
            b.context->CopyResource(back, d.shared);
            back->Release();
        }
    }
    const HRESULT r = d.chain->Present(wait ? 1 : 0, 0);
    if (r == DXGI_ERROR_DEVICE_REMOVED || r == DXGI_ERROR_DEVICE_RESET) {
        std::cerr << "Direct3D lost the graphics card, using OpenGL" << std::endl;
        d.free_images();
        release(d.chain);
        d.failed = true;
    }
}

#else

#if defined(__APPLE__)
void keep_inactive(SDL_Window* window) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (window && SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_COCOA) mac::make_output_window((void*)info.info.cocoa.window);
}
#else
void keep_inactive(SDL_Window*) {}
#endif
struct WindowPresenter::Impl {};
WindowPresenter::WindowPresenter() = default;
WindowPresenter::~WindowPresenter() = default;
GLuint WindowPresenter::begin(SDL_Window*, int, int) { return 0; }
void WindowPresenter::end(SDL_Window* window, bool wait) {
    SDL_GL_SetSwapInterval(wait ? 1 : 0);
    SDL_GL_SwapWindow(window);
}

#endif

}
