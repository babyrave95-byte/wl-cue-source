#include "render/mapped_memory.h"
#include <cstdlib>
#include <iostream>

namespace render {

#ifndef GL_MAP_PERSISTENT_BIT
#define GL_MAP_PERSISTENT_BIT 0x0040
#define GL_MAP_COHERENT_BIT 0x0080
#endif
#ifndef GL_CLIENT_STORAGE_BIT
#define GL_CLIENT_STORAGE_BIT 0x0200
#endif

namespace {
#if defined(__APPLE__)
using Storage = void (*)(GLenum, GLsizeiptr, const void*, GLbitfield);
#else
using Storage = void (APIENTRY*)(GLenum, GLsizeiptr, const void*, GLbitfield);
#endif
Storage g_storage = nullptr;
constexpr size_t MB = size_t(1) << 20;
}

MappedMemory& mapped_memory() { static MappedMemory m; return m; }

void MappedMemory::init() {
    if (std::getenv("WLCUE_NO_MAP")) return;                 // jämför med det gamla sättet
    fake_ = std::getenv("WLCUE_FAKE_MAP") != nullptr;
#if !defined(__APPLE__)
    if (!fake_ && SDL_GL_ExtensionSupported("GL_ARB_buffer_storage")) g_storage = reinterpret_cast<Storage>(SDL_GL_GetProcAddress("glBufferStorage"));
#endif
    if (!fake_ && !g_storage) return;
    // Köerna för åtta filmer i 4K ryms i 1,5 GB. Lämna det mesta åt resten av datorn.
    most_ = std::min<size_t>(1536, size_t(std::max(0, SDL_GetSystemRAM())) / 8) * MB;
    on_ = true;
    media::frame_memory().turn_on();
}

void MappedMemory::tick(double now, bool playing) {
    if (!on_) return;
    for (size_t i = 0; i < used_.size();) {
        const GLenum r = glClientWaitSync(used_[i].fence, 0, 0);
        if (r == GL_TIMEOUT_EXPIRED) { ++i; continue; }
        glDeleteSync(used_[i].fence);
        used_[i] = std::move(used_.back());
        used_.pop_back();
    }
    auto& memory = media::frame_memory();
    media::FrameMemory::Slab old;
    if (memory.take_unused(now, 10, old)) free(old);
    // Att skapa en bit tar någon millisekund, så en i taget medan något spelar.
    for (int n = playing ? 1 : 4; n > 0; --n) {
        size_t size = memory.wanted();
        if (!size) break;
        size = (size + size / 8 + MB) / MB * MB;             // bilderna i en film är olika stora
        while (bytes_ + size > most_ && memory.take_unused(now, 1, old)) free(old);
        if (bytes_ + size > most_) break;
        media::FrameMemory::Slab b;
        b.size = size;
        if (fake_) b.data = static_cast<uint8_t*>(std::malloc(size));
        else {
            while (glGetError() != GL_NO_ERROR) {}
            glGenBuffers(1, &b.buffer);
            glBindBuffer(GL_COPY_WRITE_BUFFER, b.buffer);
            const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            g_storage(GL_COPY_WRITE_BUFFER, GLsizeiptr(size), nullptr, flags | GL_CLIENT_STORAGE_BIT);
            if (glGetError() == GL_NO_ERROR) b.data = static_cast<uint8_t*>(glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, GLsizeiptr(size), flags));
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        }
        if (!b.data) {
            if (b.buffer) glDeleteBuffers(1, &b.buffer);
            std::cerr << "Mapped memory: no more than " << bytes_ / MB << " MB\n";
            most_ = bytes_;              // resten går det vanliga sättet
            break;
        }
        bytes_ += size;
        memory.add(b);
    }
}

void MappedMemory::copy(const media::FrameMemory::Ref& from, GLuint to, GLsizeiptr size) {
    ++frames_;
    glBindBuffer(GL_COPY_WRITE_BUFFER, to);
    if (from->buffer) {
        glBindBuffer(GL_COPY_READ_BUFFER, from->buffer);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, size);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        used_.push_back({from, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)});
    } else glBufferSubData(GL_COPY_WRITE_BUFFER, 0, size, from->data);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

void MappedMemory::free(const media::FrameMemory::Slab& b) {
    bytes_ -= b.size;
    if (b.buffer) glDeleteBuffers(1, &b.buffer);             // avmappas av sig själv
    else std::free(b.data);
}

void MappedMemory::shutdown() {
    if (!on_) return;
    on_ = false;
    media::frame_memory().turn_off();
    glFinish();
    for (auto& u : used_) glDeleteSync(u.fence);
    used_.clear();
    for (const auto& b : media::frame_memory().everything()) free(b);
}

}
