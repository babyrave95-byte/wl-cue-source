#pragma once
// En avkodad bild, beskriven som plan som laddas upp orörda till grafikkortet.
// Samma modell som i WLC Player: YUV/GBR-plan konverteras till RGB i shadern, WLC1 avkodas helt på grafikkortet.
#include "wlc1.h"
#include <memory>
#include <vector>
#include <cstdint>

extern "C" {
#include <libavutil/pixfmt.h>
}
struct AVFrame;

namespace media {

struct PlaneView {
    const uint8_t* data = nullptr;
    int width = 0, height = 0, stride = 0;
    int components = 1;      // 1, 3 eller 4 per pixel
    int bytes_per_sample = 1;
};

enum class PictureKind { RGBA, YUV, GBR };

struct VideoFrame {
    int width = 0, height = 0;
    PictureKind kind = PictureKind::RGBA;
    int depth = 8;
    bool has_alpha = false;
    bool premultiplied = false;          // färgen är redan multiplicerad med alfa (bara RGBA)
    bool full_range = false;
    bool chroma_left = false;            // horisontellt halverad kroma, vänsterplacerad
    AVColorSpace matrix = AVCOL_SPC_BT709;
    std::vector<PlaneView> planes;
    std::vector<uint8_t> bytes;          // äger pixlarna (eller WLC1-bufferten) ...
    std::shared_ptr<AVFrame> av;         // ... eller så gör FFmpeg det ...
    std::shared_ptr<void> owner;         // ... eller någon annan (NDI)
    wlc1::Header wlc1;
    bool is_wlc1_buffer = false;         // bytes avkodas av grafikkortet
    double pts = 0, duration = 0;        // sekunder från filens nollpunkt
    double at = 0;                       // när bilden ska visas, sekunder från cuens start (med varv)
};

using FramePtr = std::shared_ptr<VideoFrame>;

}
