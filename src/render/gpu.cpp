#include "render/gpu.h"
#include "render/mapped_memory.h"
#include "show/mapping.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace render {

static GLuint compile(GLenum kind, const char* src) {
    const GLuint sh = glCreateShader(kind);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetShaderInfoLog(sh, sizeof log, nullptr, log);
        std::cerr << "Shader error: " << log << "\n";
    }
    return sh;
}

GLuint compile_program(const char* vs_src, const char* fs_src) {
    const GLuint vs = compile(GL_VERTEX_SHADER, vs_src), fs = compile(GL_FRAGMENT_SHADER, fs_src);
    const GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        std::cerr << "Program error: " << log << "\n";
    }
    return p;
}

namespace {
GLuint g_wlc1 = 0, g_wlc1_vao = 0, g_wlc1_fbo = 0;
}

GLuint wlc1_program() {
    if (!g_wlc1) {
        g_wlc1 = compile_program(
            "#version 150 core\n"
            "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
            wlc1::FRAGMENT_SHADER);
        glGenVertexArrays(1, &g_wlc1_vao);
        glGenFramebuffers(1, &g_wlc1_fbo);
    }
    return g_wlc1;
}

static void texture_storage(GLuint tex, int* spec, int w, int h, GLint internal, GLenum layout, GLenum type, const void* data) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, layout, type, data);
    spec[0] = w; spec[1] = h; spec[2] = internal;
}

// Mappar en buffert för skrivning. Bufferten växer bara, så att drivrutinen inte allokerar om varje bildruta,
// och mappas osynkroniserat: anroparen har redan väntat ut grafikkortet med omgångens fence.
static void* map_for_write(GLuint buf, GLsizeiptr& cap, GLsizeiptr size) {
    glBindBuffer(GL_COPY_WRITE_BUFFER, buf);
    if (cap < size) {
        cap = size + size / 8;
        glBufferData(GL_COPY_WRITE_BUFFER, cap, nullptr, GL_STREAM_DRAW);
    }
    void* dst = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, size,
                                 GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return dst;
}

// Avmappar. false = innehållet gick förlorat (eller mappningen misslyckades), skicka då från processorns minne i stället.
static bool unmap(GLuint buf) {
    glBindBuffer(GL_COPY_WRITE_BUFFER, buf);
    const bool ok = glUnmapBuffer(GL_COPY_WRITE_BUFFER) == GL_TRUE;
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return ok;
}

static GLsizeiptr plane_bytes(const media::PlaneView& p) {
    return GLsizeiptr(p.stride) * (p.height - 1) + GLsizeiptr(p.width) * p.components * p.bytes_per_sample;
}

static GLint plane_internal(const media::PlaneView& p) {
    const bool wide = p.bytes_per_sample == 2;
    return p.components == 4 ? GL_RGBA8 : p.components == 3 ? GL_RGB8 : wide ? GL_R16 : GL_R8;
}

void Picture::begin_upload(const media::VideoFrame& f, std::vector<UploadCopy>& copies) {
    if (pending) end_upload(f); // ska inte hända, men lämna aldrig något mappat
    const unsigned t = turn % 3;
    // Buffertarna i den här omgången användes för tre bilder sedan. Vänta tills grafikkortet är klart med dem
    // (det brukar det vara), i stället för att låta drivrutinen synkronisera vid varje uppladdning.
    if (fence[t]) {
        glClientWaitSync(fence[t], GL_SYNC_FLUSH_COMMANDS_BIT, GLuint64(2000000000));
        glDeleteSync(fence[t]);
        fence[t] = nullptr;
    }
    pending = true;
    pending_turn = t;
    for (int i = 0; i < 4; ++i) pending_mapped[i] = pending_fresh[i] = false;
    if (f.mapped) return;                // inget att kopiera här
    if (f.is_wlc1_buffer) {
        if (!wlc1_buf[0]) {
            glGenBuffers(3, wlc1_buf);
            glGenTextures(6, &wlc1_tex[0][0]);
        }
        const GLsizeiptr size = GLsizeiptr(f.bytes.size());
        if (void* dst = map_for_write(wlc1_buf[t], wlc1_cap[t], size)) {
            copies.push_back({dst, f.bytes.data(), size_t(size)});
            pending_mapped[0] = true;
        }
        return;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (size_t i = 0; i < f.planes.size() && i < 4; ++i) {
        const media::PlaneView& p = f.planes[i];
        const GLint internal = plane_internal(p);
        if (!tex[i]) glGenTextures(1, &tex[i]);
        if (spec[i][0] != p.width || spec[i][1] != p.height || spec[i][2] != internal) {
            // Ny storlek: skapa texturen med bilden direkt.
            const GLenum layout = p.components == 4 ? GL_RGBA : p.components == 3 ? GL_RGB : GL_RED;
            glPixelStorei(GL_UNPACK_ROW_LENGTH, p.stride / (p.components * p.bytes_per_sample));
            texture_storage(tex[i], spec[i], p.width, p.height, internal, layout,
                            p.bytes_per_sample == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, p.data);
            pending_fresh[i] = true;
            continue;
        }
        GLuint& buf = upload_buf[i][t];
        if (!buf) glGenBuffers(1, &buf);
        if (void* dst = map_for_write(buf, upload_cap[i][t], plane_bytes(p))) {
            copies.push_back({dst, p.data, size_t(plane_bytes(p))});
            pending_mapped[i] = true;
        }
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

void Picture::describe(const media::VideoFrame& f) {
    width = f.width;
    height = f.height;
    kind = f.kind;
    depth = f.depth;
    has_alpha = f.has_alpha;
    premultiplied = f.premultiplied;
    full_range = f.full_range;
    chroma_left = f.chroma_left;
    matrix = f.matrix;
    turn_right = f.turn;
    planes = f.is_wlc1_buffer ? f.wlc1.planes : int(f.planes.size());
    valid = true;
}

bool Picture::feed(const media::VideoFrame& f, size_t budget) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    size_t sent = 0;
    while (feed_plane < f.planes.size() && feed_plane < 4 && sent < budget) {
        const size_t i = feed_plane;
        const size_t levels = i < f.smaller.size() ? f.smaller[i].size() : 0;
        const media::PlaneView& p = feed_level ? f.smaller[i][feed_level - 1] : f.planes[i];
        const GLenum layout = p.components == 4 ? GL_RGBA : p.components == 3 ? GL_RGB : GL_RED;
        const GLenum type = p.bytes_per_sample == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (feed_row == 0 && feed_level == 0) {
            // Alla steg reserveras på en gång: läggs de till efterhand bygger drivrutinen om hela texturen (över 20 ms på Mac).
            if (!tex[i]) glGenTextures(1, &tex[i]);
            texture_storage(tex[i], spec[i], p.width, p.height, plane_internal(p), layout, type, nullptr);
            spec[i][0] = 0;              // en film i samma Picture måste börja om med en egen textur, utan förminskningar
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, GLint(levels));
            if (levels) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, -0.5f);      // behåll skärpan
            for (size_t n = 0; n < levels; ++n)
                glTexImage2D(GL_TEXTURE_2D, GLint(n + 1), plane_internal(p), f.smaller[i][n].width, f.smaller[i][n].height, 0, layout, type, nullptr);
        }
        const size_t row = size_t(p.width) * size_t(p.components) * size_t(p.bytes_per_sample);
        const int rows = int(std::min<size_t>(size_t(p.height - feed_row), (budget - sent) / row + 1));
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, p.stride / (p.components * p.bytes_per_sample));
        glTexSubImage2D(GL_TEXTURE_2D, GLint(feed_level), 0, feed_row, p.width, rows, layout, type, p.data + ptrdiff_t(p.stride) * feed_row);
        sent += row * size_t(rows);
        feed_row += rows;
        if (feed_row < p.height) continue;
        feed_row = 0;
        if (feed_level++ < levels) continue;
        feed_level = 0;
        ++feed_plane;
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    upload_bytes += sent;
    if (feed_plane < f.planes.size() && feed_plane < 4) return false;
    feed_plane = 0;
    describe(f);
    return true;
}

void Picture::upload(const media::VideoFrame& f) {
    if (f.still && !f.is_wlc1_buffer) { while (!feed(f, SIZE_MAX / 2)) {} return; }
    std::vector<UploadCopy> copies;
    begin_upload(f, copies);
    for (const UploadCopy& c : copies) std::memcpy(c.dst, c.src, c.size);
    end_upload(f);
}

void Picture::end_upload(const media::VideoFrame& f) {
    if (!pending) return;
    pending = false;
    const unsigned t = pending_turn;
    ++turn;
    GLint prev_fbo = 0, vp[4] = {};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    if (f.is_wlc1_buffer) {
        // Skickar WLC1-bufferten orörd till grafikkortet, som avkodar varje plan till en egen textur.
        const GLuint prog = wlc1_program();
        const GLsizeiptr size = GLsizeiptr(f.wlc1_size());
        if (f.mapped) {
            if (!wlc1_own) { glGenBuffers(1, &wlc1_own); glGenTextures(2, wlc1_own_tex); }
            if (wlc1_own_cap < size) {
                wlc1_own_cap = size + size / 8;
                glBindBuffer(GL_COPY_WRITE_BUFFER, wlc1_own);
                glBufferData(GL_COPY_WRITE_BUFFER, wlc1_own_cap, nullptr, GL_STATIC_COPY);
            }
            mapped_memory().copy(f.mapped, wlc1_own, size);
        }
        const bool ok = f.mapped || (pending_mapped[0] && unmap(wlc1_buf[t]));
        if (!ok) {
            // Mappningen gick inte: skicka direkt (långsammare, men rätt bild).
            glBindBuffer(GL_COPY_WRITE_BUFFER, wlc1_buf[t]);
            if (wlc1_cap[t] < size) { wlc1_cap[t] = size; glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_STREAM_DRAW); }
            glBufferSubData(GL_COPY_WRITE_BUFFER, 0, size, f.bytes.data());
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        }
        upload_bytes += uint64_t(size);
        wlc1::Plane pl[4];
        if (!wlc1::layout(f.wlc1, pl)) {
            fence[t] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            return;
        }
        const GLuint buf = f.mapped ? wlc1_own : wlc1_buf[t];
        const GLuint* views = f.mapped ? wlc1_own_tex : wlc1_tex[t];
        glBindBuffer(GL_TEXTURE_BUFFER, buf);
        glUseProgram(prog);
        const GLenum formats[2] = {GL_RGBA32UI, GL_R32UI};
        const char* names[2] = {"uGroups", "uWords"};
        auto uniform = [&](const char* n) { return glGetUniformLocation(prog, n); };
        for (int i = 0; i < 2; ++i) {
            glActiveTexture(GL_TEXTURE0 + GLenum(i));
            glBindTexture(GL_TEXTURE_BUFFER, views[i]);
            glTexBuffer(GL_TEXTURE_BUFFER, formats[i], buf);
            glUniform1i(uniform(names[i]), i);
        }
        glActiveTexture(GL_TEXTURE0);
        const bool wide = f.wlc1.depth > 8;
        glUniform1i(uniform("uSlopeScale"), f.wlc1.depth == 12 ? 4 : 1);
        glUniform1i(uniform("uTop"), (1 << f.wlc1.depth) - 1);
        glUniform1i(uniform("uWordCount"), GLint(size / 4));
        glUniform1f(uniform("uDivisor"), wide ? 65535.0f : 255.0f);
        glBindVertexArray(g_wlc1_vao);
        glBindFramebuffer(GL_FRAMEBUFFER, g_wlc1_fbo);
        glDisable(GL_BLEND);
        for (int i = 0; i < f.wlc1.planes; ++i) {
            const int w = int(pl[i].width), h = int(pl[i].height);
            const GLint internal = wide ? GL_R16 : GL_R8;
            if (!tex[i]) glGenTextures(1, &tex[i]);
            if (spec[i][0] != w || spec[i][1] != h || spec[i][2] != internal)
                texture_storage(tex[i], spec[i], w, h, internal, GL_RED, wide ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, nullptr);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[i], 0);
            glViewport(0, 0, w, h);
            glUniform1i(uniform("uFirstGroup"), GLint(pl[i].first_group));
            glUniform1i(uniform("uGroupsX"), GLint(pl[i].groups_x));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glBindBuffer(GL_TEXTURE_BUFFER, 0);
        glBindVertexArray(0);
    } else {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (size_t i = 0; i < f.planes.size() && i < 4; ++i) {
            const media::PlaneView& p = f.planes[i];
            upload_bytes += uint64_t(plane_bytes(p));
            if (pending_fresh[i]) continue; // skapades med bilden i begin_upload
            const bool wide = p.bytes_per_sample == 2;
            const GLenum layout = p.components == 4 ? GL_RGBA : p.components == 3 ? GL_RGB : GL_RED;
            const GLenum type = wide ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, p.stride / (p.components * p.bytes_per_sample));
            // Grafikkortet hämtar bilden ur bufferten i bakgrunden.
            const bool mapped = pending_mapped[i] && unmap(upload_buf[i][t]);
            if (mapped) glBindBuffer(GL_PIXEL_UNPACK_BUFFER, upload_buf[i][t]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p.width, p.height, layout, type, mapped ? nullptr : p.data);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    fence[t] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev_fbo));
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    describe(f);
}

void Picture::upload_rgba(const uint8_t* rgba, int w, int h) {
    if (!tex[0]) glGenTextures(1, &tex[0]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    texture_storage(tex[0], spec[0], w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    width = w;
    height = h;
    kind = media::PictureKind::RGBA;
    depth = 8;
    has_alpha = true;
    planes = 1;
    valid = true;
}

void Picture::release() {
    for (int t = 0; t < 3; ++t) {
        if (pending && pending_turn == unsigned(t)) {
            if (pending_mapped[0] && wlc1_buf[t]) unmap(wlc1_buf[t]);
            for (int i = 0; i < 4; ++i) if (pending_mapped[i] && upload_buf[i][t]) unmap(upload_buf[i][t]);
        }
        if (fence[t]) glDeleteSync(fence[t]);
    }
    glDeleteTextures(4, tex);
    for (auto& b : upload_buf) glDeleteBuffers(3, b);
    if (wlc1_buf[0]) {
        glDeleteBuffers(3, wlc1_buf);
        glDeleteTextures(6, &wlc1_tex[0][0]);
    }
    if (wlc1_own) { glDeleteBuffers(1, &wlc1_own); glDeleteTextures(2, wlc1_own_tex); }
    *this = Picture{};
}

// Ritar en liten bild med WLC1-programmet till båda texturformaten. Drivrutinen gör klart programmet
// först när det används, och det ska ske när WL Cue startar, inte när den första filmen får GO.
static void warm_wlc1() {
    const GLuint prog = wlc1_program();
    if (!prog) return;
    GLint prev_fbo = 0, vp[4] = {};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    const uint32_t zeros[64] = {};
    GLuint buf = 0, views[2] = {}, target[2] = {};
    glGenBuffers(1, &buf);
    glGenTextures(2, views);
    glGenTextures(2, target);
    glBindBuffer(GL_TEXTURE_BUFFER, buf);
    glBufferData(GL_TEXTURE_BUFFER, sizeof zeros, zeros, GL_STATIC_DRAW);
    glUseProgram(prog);
    const GLenum formats[2] = {GL_RGBA32UI, GL_R32UI};
    const char* names[2] = {"uGroups", "uWords"};
    for (int i = 0; i < 2; ++i) {
        glActiveTexture(GL_TEXTURE0 + GLenum(i));
        glBindTexture(GL_TEXTURE_BUFFER, views[i]);
        glTexBuffer(GL_TEXTURE_BUFFER, formats[i], buf);
        glUniform1i(glGetUniformLocation(prog, names[i]), i);
    }
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(prog, "uWordCount"), 64);
    glUniform1i(glGetUniformLocation(prog, "uGroupsX"), 1);
    glUniform1f(glGetUniformLocation(prog, "uDivisor"), 255.0f);
    glBindVertexArray(g_wlc1_vao);
    glBindFramebuffer(GL_FRAMEBUFFER, g_wlc1_fbo);
    glDisable(GL_BLEND);
    glViewport(0, 0, 4, 4);
    for (int i = 0; i < 2; ++i) {
        int spec[3];
        texture_storage(target[i], spec, 4, 4, i ? GL_R16 : GL_R8, GL_RED, i ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, nullptr);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target[i], 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glFinish();
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindVertexArray(0);
    glBindBuffer(GL_TEXTURE_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev_fbo));
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glDeleteTextures(2, target);
    glDeleteTextures(2, views);
    glDeleteBuffers(1, &buf);
}

bool Painter::init() {
    warm_wlc1();
    prog_ = compile_program(
        "#version 150 core\n"
        "in vec2 aPos;\n"
        "in vec2 aTex;\n"
        "out vec2 vTex;\n"
        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vTex = aTex; }\n",
        // Samma färgkonvertering som WLC Player: YUV med filens matris och omfång, GBR och RGBA.
        "#version 150 core\n"
        "in vec2 vTex;\n"
        "out vec4 FragColor;\n"
        "uniform sampler2D uTex, uTex1, uTex2, uTex3;\n"
        "uniform int uMode;\n"          // 0 = RGBA, 1 = YUV, 2 = GBR, 3 = fyllnadsfärg
        "uniform bool uAlpha, uPremult;\n"
        "uniform float uScale;\n"
        "uniform float uChromaShift;\n"
        "uniform vec4 uRange;\n"
        "uniform vec2 uK;\n"
        "uniform float uOpacity;\n"
        "uniform bool uSoft;\n"
        "uniform vec4 uColor;\n"
        "void main() {\n"
        "  vec4 c;\n"
        "  if (uMode == 3) c = uColor;\n"
        "  else {\n"
        "    c = texture(uTex, vTex);\n"
        "    if (uMode != 0) {\n"
        "      vec2 ct = vTex + vec2(uChromaShift, 0.0);\n"
        "      vec3 p = vec3(c.r, texture(uTex1, ct).r, texture(uTex2, ct).r) * uScale;\n"
        "      c.a = uAlpha ? texture(uTex3, vTex).r * uScale : 1.0;\n"
        "      if (uMode == 2) c.rgb = p.zxy;\n"
        "      else {\n"
        "        float y = (p.x - uRange.x) * uRange.y;\n"
        "        vec2 uv = (p.yz - uRange.z) * uRange.w;\n"
        "        float r = y + 2.0 * (1.0 - uK.x) * uv.y;\n"
        "        float b = y + 2.0 * (1.0 - uK.y) * uv.x;\n"
        "        c.rgb = vec3(r, (y - uK.x * r - uK.y * b) / (1.0 - uK.x - uK.y), b);\n"
        "      }\n"
        "    } else if (!uAlpha) c.a = 1.0;\n"
        "  }\n"
        "  c = clamp(c, 0.0, 1.0);\n"
        "  float k = uOpacity;\n"
        "  if (uSoft) { vec2 e = clamp(min(vTex, 1.0 - vTex) / max(fwidth(vTex), vec2(1e-7)) + 0.5, 0.0, 1.0); k *= e.x * e.y; }\n"
        "  if (uPremult) { FragColor = c * k; return; }\n"
        "  c.a *= k;\n"
        "  FragColor = vec4(c.rgb * c.a, c.a);\n" // förmultiplicerad alfa: lager blandas rätt i utgången
        "}\n");
    copy_prog_ = compile_program(
        "#version 150 core\n"
        "out vec2 vTex;\n"
        "void main() {\n"
        "  vec2 p = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0);\n"
        "  vTex = vec2(p.x, 1.0 - p.y);\n" // upp och ner: glReadPixels börjar med nedersta raden
        "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
        "}\n",
        "#version 150 core\n"
        "in vec2 vTex;\n"
        "out vec4 FragColor;\n"
        "uniform sampler2D uTex;\n"
        "uniform bool uStraight;\n"
        "void main() {\n"
        "  vec4 c = texture(uTex, vTex);\n"
        "  if (uStraight && c.a > 0.0) c.rgb = min(c.rgb / c.a, 1.0);\n"
        "  FragColor = c;\n"
        "}\n");
    map_prog_ = compile_program(
        "#version 150 core\n"
        "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
        "#version 150 core\n"
        "out vec4 FragColor;\n"
        "uniform sampler2D uTex;\n"
        "uniform vec4 uMap0, uMap1, uMap2;\n"   // från skärmens bildpunkt till området, 0..1
        "uniform vec4 uSrc;\n"                  // området i den virtuella utgången: x, y, bredd, höjd, 0..1
        "uniform vec4 uBlend;\n"                // mjuka kanter: vänster, över, höger, under, som del av området
        "uniform vec4 uLook;\n"                 // 1/gamma, ljusstyrka, målets höjd
        "float edge(float d, float width) {\n"
        "  if (width <= 0.0) return 1.0;\n"
        "  float t = clamp(d / width, 0.0, 1.0);\n"
        // S-kurva i ljus: två överlappande kanter blir tillsammans 1. Gamma gör om det till signal.
        "  return pow(t * t * (3.0 - 2.0 * t), uLook.x);\n"
        "}\n"
        "void main() {\n"
        "  vec3 p = vec3(gl_FragCoord.x, uLook.z - gl_FragCoord.y, 1.0);\n"
        "  float z = dot(uMap2.xyz, p);\n"
        "  vec2 uv = vec2(dot(uMap0.xyz, p), dot(uMap1.xyz, p)) / z;\n"
        "  vec2 px = max(fwidth(uv), vec2(1e-7));\n"
        "  vec2 s = uSrc.xy + uv * uSrc.zw;\n"
        "  vec4 c = texture(uTex, vec2(s.x, 1.0 - s.y));\n"
        "  if (z <= 0.0) discard;\n"
        "  vec2 a = clamp(min(uv, 1.0 - uv) / px + 0.5, 0.0, 1.0);\n"     // jämn kant även när området är vridet
        "  if (a.x * a.y <= 0.0 || s.x < 0.0 || s.y < 0.0 || s.x > 1.0 || s.y > 1.0) discard;\n"
        "  FragColor = c * (a.x * a.y * uLook.y * edge(uv.x, uBlend.x) * edge(uv.y, uBlend.y) * edge(1.0 - uv.x, uBlend.z) * edge(1.0 - uv.y, uBlend.w));\n"
        "}\n");
    if (!prog_ || !copy_prog_ || !map_prog_) return false;
    const char* rows[] = {"uMap0", "uMap1", "uMap2"};
    for (int i = 0; i < 3; ++i) u_map_[i] = glGetUniformLocation(map_prog_, rows[i]);
    u_src_ = glGetUniformLocation(map_prog_, "uSrc");
    u_blend_ = glGetUniformLocation(map_prog_, "uBlend");
    u_look_ = glGetUniformLocation(map_prog_, "uLook");
    u_straight_ = glGetUniformLocation(copy_prog_, "uStraight");
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const GLint pos = glGetAttribLocation(prog_, "aPos"), tex = glGetAttribLocation(prog_, "aTex");
    glEnableVertexAttribArray(GLuint(pos));
    glVertexAttribPointer(GLuint(pos), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(GLuint(tex));
    glVertexAttribPointer(GLuint(tex), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glBindVertexArray(0);
    const uint8_t px[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    u_mode_ = glGetUniformLocation(prog_, "uMode");
    u_alpha_ = glGetUniformLocation(prog_, "uAlpha");
    u_scale_ = glGetUniformLocation(prog_, "uScale");
    u_shift_ = glGetUniformLocation(prog_, "uChromaShift");
    u_range_ = glGetUniformLocation(prog_, "uRange");
    u_k_ = glGetUniformLocation(prog_, "uK");
    u_opacity_ = glGetUniformLocation(prog_, "uOpacity");
    u_color_ = glGetUniformLocation(prog_, "uColor");
    u_premult_ = glGetUniformLocation(prog_, "uPremult");
    u_soft_ = glGetUniformLocation(prog_, "uSoft");
    glUseProgram(prog_);
    glUniform1i(glGetUniformLocation(prog_, "uTex"), 0);
    glUniform1i(glGetUniformLocation(prog_, "uTex1"), 1);
    glUniform1i(glGetUniformLocation(prog_, "uTex2"), 2);
    glUniform1i(glGetUniformLocation(prog_, "uTex3"), 3);
    glUseProgram(0);
    return true;
}

void Painter::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (copy_prog_) glDeleteProgram(copy_prog_);
    if (map_prog_) glDeleteProgram(map_prog_);
    copy_prog_ = map_prog_ = 0;
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (white_) glDeleteTextures(1, &white_);
    prog_ = vao_ = vbo_ = white_ = 0;
}

static void quad_vertices(const Quad& q, int turn, int tw, int th, float out[24]) {
    const float cx = q.x + q.w * 0.5f, cy = q.y + q.h * 0.5f;
    const float a = q.rotation * 3.14159265f / 180.0f, ca = std::cos(a), sa = std::sin(a);
    const float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const int order[6] = {0, 1, 2, 0, 2, 3};
    // Mjuk kant: ytan är en bildpunkt större åt varje håll, och shadern tonar ut det som ligger utanför bilden.
    const float ex = q.soft && q.w > 0 ? 1 / q.w : 0, ey = q.soft && q.h > 0 ? 1 / q.h : 0;
    for (int i = 0; i < 6; ++i) {
        const int c = order[i];
        const float lx = corners[c][0] * (1 + 2 * ex) * q.w, ly = corners[c][1] * (1 + 2 * ey) * q.h;
        const float px = cx + lx * ca - ly * sa, py = cy + lx * sa + ly * ca;
        out[i * 4 + 0] = px / float(tw) * 2.0f - 1.0f;
        out[i * 4 + 1] = 1.0f - py / float(th) * 2.0f;
        float u = uv[c][0] + (uv[c][0] * 2 - 1) * ex, w = uv[c][1] + (uv[c][1] * 2 - 1) * ey;
        for (int k = 0; k < turn; ++k) { const float was = u; u = w; w = 1 - was; }
        out[i * 4 + 2] = u;
        out[i * 4 + 3] = q.flip_y ? 1.0f - w : w;
    }
}

void Painter::draw_target(const Target& src, int tw, int th) {
    Picture p;                           // lånar texturen, så release() ska inte köras
    p.tex[0] = src.tex;
    p.width = src.w;
    p.height = src.h;
    p.has_alpha = p.premultiplied = p.valid = true;
    p.planes = 1;
    Quad q;
    q.w = float(tw);
    q.h = float(th);
    q.flip_y = true;
    draw(p, q, tw, th);
}

void Painter::draw(const Picture& p, const Quad& q, int tw, int th, bool add) {
    if (!p.valid || tw <= 0 || th <= 0) return;
    float v[24];
    quad_vertices(q, p.turn_right, tw, th, v);
    glUseProgram(prog_);
    glUniform1i(u_soft_, q.soft);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, add ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    const float max_code = float((1 << p.depth) - 1), step = float(1 << std::max(0, p.depth - 8));
    glUniform1i(u_mode_, p.kind == media::PictureKind::YUV ? 1 : p.kind == media::PictureKind::GBR ? 2 : 0);
    glUniform1i(u_alpha_, p.has_alpha);
    glUniform1i(u_premult_, p.has_alpha && p.premultiplied);
    glUniform1f(u_scale_, p.depth > 8 ? 65535.0f / max_code : 1.0f);
    glUniform1f(u_shift_, p.chroma_left ? 0.5f / float(p.width) : 0.0f);
    if (p.full_range) glUniform4f(u_range_, 0.0f, 1.0f, 128.0f * step / max_code, 1.0f);
    else glUniform4f(u_range_, 16.0f * step / max_code, max_code / (219.0f * step), 128.0f * step / max_code, max_code / (224.0f * step));
    float kr = 0.2126f, kb = 0.0722f;
    switch (p.matrix) {
        case AVCOL_SPC_SMPTE170M:
        case AVCOL_SPC_BT470BG: kr = 0.299f; kb = 0.114f; break;
        case AVCOL_SPC_FCC: kr = 0.30f; kb = 0.11f; break;
        case AVCOL_SPC_SMPTE240M: kr = 0.212f; kb = 0.087f; break;
        case AVCOL_SPC_BT2020_NCL: kr = 0.2627f; kb = 0.0593f; break;
        default: break;
    }
    glUniform2f(u_k_, kr, kb);
    glUniform1f(u_opacity_, std::clamp(q.opacity, 0.0f, 1.0f));
    for (int i = 3; i >= 0; --i) {
        glActiveTexture(GL_TEXTURE0 + GLenum(i));
        glBindTexture(GL_TEXTURE_2D, i < p.planes && p.tex[i] ? p.tex[i] : white_);
    }
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void Painter::dim(float amount, int tw, int th) {
    Quad q;
    q.w = float(tw);
    q.h = float(th);
    float v[24];
    quad_vertices(q, 0, tw, th, v);
    glUseProgram(prog_);
    glUniform1i(u_soft_, 0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_SRC_ALPHA);
    glUniform1i(u_mode_, 3);
    glUniform1i(u_premult_, 0);
    glUniform4f(u_color_, 0, 0, 0, amount);
    glUniform1f(u_opacity_, 1.0f);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void Painter::fill(float x, float y, float w, float h, const float rgba[4], int tw, int th) {
    Quad q;
    q.x = x; q.y = y; q.w = w; q.h = h;
    float v[24];
    quad_vertices(q, 0, tw, th, v);
    glUseProgram(prog_);
    glUniform1i(u_soft_, 0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUniform1i(u_mode_, 3);
    glUniform1i(u_premult_, 0);
    glUniform4f(u_color_, rgba[0], rgba[1], rgba[2], rgba[3]);
    glUniform1f(u_opacity_, 1.0f);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void Painter::draw_region(const Target& stage, const show::Region& r, int tw, int th) {
    show::Homography h;
    if (!r.enabled || !stage.tex || !show::region_to_uv(r, tw, th, h)) return;
    glUseProgram(map_prog_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    for (int i = 0; i < 3; ++i) glUniform4f(u_map_[i], float(h.m[i][0]), float(h.m[i][1]), float(h.m[i][2]), 0);
    const float w = float(stage.w), t = float(stage.h);
    glUniform4f(u_src_, float(r.x) / w, float(r.y) / t, float(r.w) / w, float(r.h) / t);
    glUniform4f(u_blend_, float(r.blend[0]) / float(r.w), float(r.blend[1]) / float(r.h), float(r.blend[2]) / float(r.w), float(r.blend[3]) / float(r.h));
    glUniform4f(u_look_, float(1.0 / r.gamma), float(r.brightness), float(th), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, stage.tex);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void Painter::draw_for_readback(const Target& src, int w, int h, bool straight) {
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glUseProgram(copy_prog_);
    glUniform1i(u_straight_, straight);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src.tex);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void Painter::ensure_target(Target& t, int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (t.fbo && t.w == w && t.h == h) return;
    free_target(t);
    glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &t.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    t.w = w;
    t.h = h;
}

void Painter::free_target(Target& t) {
    if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
    if (t.tex) glDeleteTextures(1, &t.tex);
    t = Target{};
}

}
