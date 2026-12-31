#pragma once
// Bitar av minne som alltid är mappade (OpenGL 4.4, inte Mac), så att filmer packas upp direkt där grafikkortet läser.
#include "media/frame_memory.h"
#include "render/gl_api.h"
#include <vector>

namespace render {

class MappedMemory {
public:
    void init();                         // slår bara på om drivrutinen klarar det
    void tick(double now, bool playing); // en gång per varv: skapar det som saknas och tar bort det som inte används
    void shutdown();
    // Kortet kopierar bilden till sin egen buffert, och biten blir ledig när kopian är klar.
    void copy(const media::FrameMemory::Ref& from, GLuint to, GLsizeiptr size);
    size_t bytes() const { return bytes_; }
    uint64_t frames() const { return frames_; }              // bilder som har gått den här vägen
private:
    struct Used { media::FrameMemory::Ref slab; GLsync fence; };
    void free(const media::FrameMemory::Slab& b);
    std::vector<Used> used_;
    uint64_t frames_ = 0;
    size_t bytes_ = 0, most_ = 0;
    bool on_ = false, fake_ = false;     // fake: vanligt minne, för prov på en dator utan OpenGL 4.4
};

MappedMemory& mapped_memory();

}
