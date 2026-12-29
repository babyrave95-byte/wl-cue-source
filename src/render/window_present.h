#pragma once
// Visar en färdigritad bild i ett fönster.
// Normalt byter OpenGL bild själv (SwapBuffers). Sitter fönstrets skärm på ett annat grafikkort än det som ritar,
// som den inbyggda skärmen på många bärbara datorer, är det mycket långsamt på Windows. Då lämnas bilden i stället
// till Windows genom Direct3D 11 (WGL_NV_DX_interop), utan att gå via processorn.
#include "render/gl_api.h"
#include <memory>

namespace render {

// Fönstret tar inte över tangentbord och mus när man klickar på det (Windows och Mac). På Mac ligger det också över menyraden.
void keep_inactive(SDL_Window* window);

class WindowPresenter {
public:
    WindowPresenter();
    ~WindowPresenter();                  // OpenGL-kontexten ska vara aktiv, och fönstret finnas kvar
    WindowPresenter(const WindowPresenter&) = delete;
    WindowPresenter& operator=(const WindowPresenter&) = delete;

    // Kontexten ska vara aktiv för fönstret. Ger bildmålet att rita i (w x h, nederkanten först som vanligt i OpenGL).
    GLuint begin(SDL_Window* window, int w, int h);
    // Visar bilden. wait = vänta på skärmens uppdatering.
    void end(SDL_Window* window, bool wait);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}
