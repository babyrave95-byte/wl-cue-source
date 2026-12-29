#include "ui/logo.h"
#include <map>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

namespace ui {

namespace {

// Avkodad en gång, i filens storlek.
AVFrame* load() {
    std::string path = "wlcue-logo.png";
    if (char* base = SDL_GetBasePath()) { path = base + path; SDL_free(base); }
    AVFormatContext* fmt = nullptr;
    AVFrame* out = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* f = av_frame_alloc();
    if (avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->nb_streams > 0) {
        const AVCodecParameters* par = fmt->streams[0]->codecpar;
        const AVCodec* codec = avcodec_find_decoder(par->codec_id);
        AVCodecContext* dec = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (dec && avcodec_parameters_to_context(dec, par) >= 0 && avcodec_open2(dec, codec, nullptr) >= 0 && av_read_frame(fmt, pkt) >= 0 &&
            avcodec_send_packet(dec, pkt) >= 0 && avcodec_send_packet(dec, nullptr) >= 0 && avcodec_receive_frame(dec, f) >= 0) {
            out = f;
            f = nullptr;
        }
        avcodec_free_context(&dec);
    }
    av_frame_free(&f);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return out;
}

std::map<int, GLuint> g_textures;

}

std::vector<uint8_t> logo_pixels(int size) {
    static AVFrame* const logo = load();
    std::vector<uint8_t> px;
    if (!logo || size <= 0) return px;
    SwsContext* sws = sws_getContext(logo->width, logo->height, AVPixelFormat(logo->format), size, size, AV_PIX_FMT_RGBA, SWS_AREA, nullptr, nullptr, nullptr);
    if (!sws) return px;
    std::vector<uint8_t> buf(size_t(size) * size_t(size) * 4 + 64); // swscale kan skriva lite förbi slutet
    uint8_t* dst[4] = {buf.data(), nullptr, nullptr, nullptr};
    const int stride[4] = {size * 4, 0, 0, 0};
    if (sws_scale(sws, logo->data, logo->linesize, 0, logo->height, dst, stride) == size) {
        px = std::move(buf);
        px.resize(size_t(size) * size_t(size) * 4);
    }
    sws_freeContext(sws);
    return px;
}

void set_window_icon(SDL_Window* w) {
#if defined(_WIN32) || defined(__APPLE__)
    (void)w;                   // ikonen tas ur programmet (resources/windows/wlcue.ico, resources/mac/wlcue.icns)
#else
    static std::vector<uint8_t> px = logo_pixels(256);
    if (!w || px.empty()) return;
    if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px.data(), 256, 256, 32, 256 * 4, SDL_PIXELFORMAT_RGBA32)) {
        SDL_SetWindowIcon(w, s);
        SDL_FreeSurface(s);
    }
#endif
}

GLuint logo_texture(int points) {
    const int size = int(float(points) * logo_density);
    const auto it = g_textures.find(size);
    if (it != g_textures.end()) return it->second;
    GLuint tex = 0;
    const auto px = logo_pixels(size);
    if (!px.empty()) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    return g_textures[size] = tex;
}

void free_logo_textures() {
    for (auto& [size, tex] : g_textures) if (tex) glDeleteTextures(1, &tex);
    g_textures.clear();
}

}
