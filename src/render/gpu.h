#pragma once
// Grafikkortets del: laddar upp bilder (WLC1 avkodas här), och ritar lager med färgkonvertering, opacitet och placering.
#include "render/gl_api.h"
#include "media/frame.h"
#include "show/cue.h"
#include <vector>

namespace render {

// En kopiering till grafikkortets minne (en mappad buffert). Kan göras i vilken tråd som helst.
struct UploadCopy {
    void* dst = nullptr;
    const void* src = nullptr;
    size_t size = 0;
};

// En bild på grafikkortet. En per spelande bild-cue.
struct Picture {
    GLuint tex[4] = {0, 0, 0, 0};
    int spec[4][3] = {};
    GLuint upload_buf[4][3] = {};
    GLsizeiptr upload_cap[4][3] = {};    // allokerad storlek per buffert (växer bara)
    GLuint wlc1_buf[3] = {}, wlc1_tex[3][2] = {};
    GLsizeiptr wlc1_cap[3] = {};
    GLuint wlc1_own = 0, wlc1_own_tex[2] = {};      // i kortets eget minne, för bilder som redan är mappade
    GLsizeiptr wlc1_own_cap = 0;
    GLsync fence[3] = {};                // grafikkortet är klart med buffertarna i den här omgången
    unsigned turn = 0;
    // Mellan begin_upload och end_upload
    unsigned pending_turn = 0;
    bool pending = false, pending_mapped[4] = {}, pending_fresh[4] = {};
    // Beskrivning av det som ligger i texturerna
    int width = 0, height = 0;
    media::PictureKind kind = media::PictureKind::RGBA;
    int depth = 8;
    bool has_alpha = false, premultiplied = false, full_range = false, chroma_left = false;
    AVColorSpace matrix = AVCOL_SPC_BT709;
    int turn_right = 0;                  // kvarts varv medurs när den ritas
    int shown_width() const { return turn_right & 1 ? height : width; }      // måtten som den syns i
    int shown_height() const { return turn_right & 1 ? width : height; }
    int planes = 0;
    bool valid = false;
    uint64_t upload_bytes = 0;           // totalt uppladdat (för prestandarutan)

    // Uppladdning i två steg, så att flera lager kan kopieras parallellt:
    // begin_upload (OpenGL-tråden) mappar buffertarna och lägger kopieringarna i 'copies',
    // kopieringarna görs (i vilken tråd som helst), sedan end_upload (OpenGL-tråden) som avkodar till texturerna.
    // Bilden 'f' måste leva tills end_upload har körts.
    void begin_upload(const media::VideoFrame& f, std::vector<UploadCopy>& copies);
    void end_upload(const media::VideoFrame& f);
    void upload(const media::VideoFrame& f);   // båda stegen direkt
    // Stillbild med förminskningar, ungefär 'budget' byte åt gången så att utgången inte rycker. true = hela är framme.
    // Samma bild måste ges varje gång tills den är klar.
    bool feed(const media::VideoFrame& f, size_t budget);
    size_t feed_plane = 0, feed_level = 0;
    int feed_row = 0;
    void describe(const media::VideoFrame& f);
    // RGBA-bild från processorn (text).
    void upload_rgba(const uint8_t* rgba, int w, int h);
    void release();
};

struct Quad {
    float x = 0, y = 0, w = 0, h = 0;    // i målets pixlar, origo uppe till vänster
    float opacity = 1.0f;
    float rotation = 0.0f;               // grader
    bool flip_y = false;
    bool soft = false;                   // jämn kant, så att en bild som rör sig långsamt inte hackar i kanterna
};

class Painter {
public:
    struct Target { GLuint fbo = 0, tex = 0; int w = 0, h = 0; };   // ett bildmål (en utgång) som går att rita i och visa i gränssnittet
    bool init();
    void shutdown();
    // Ritar bilden i målet som är bundet just nu (storlek target_w x target_h).
    void draw(const Picture& p, const Quad& q, int target_w, int target_h, bool add = false);
    // Tonar ner det bundna målet, färg och alfa lika mycket. Med draw(add) efteråt blir det en övergång.
    void dim(float amount, int target_w, int target_h);
    // Lägger ett bildmål över det bundna målet, som är lika stort.
    void draw_target(const Target& src, int target_w, int target_h);
    // Ritar ett område av en virtuell utgång på sin plats i det bundna målet, med perspektiv och mjuka kanter.
    void draw_region(const Target& stage, const show::Region& r, int target_w, int target_h);
    // Ritar en fylld rektangel (bakgrund, testbild).
    void fill(float x, float y, float w, float h, const float rgba[4], int target_w, int target_h);
    void ensure_target(Target& t, int w, int h);
    void free_target(Target& t);
    // Ritar 'src' över hela det bundna målet, redo att läsas tillbaka med översta raden först.
    // straight = dela bort alfa ur färgen (utgången är förmultiplicerad).
    void draw_for_readback(const Target& src, int w, int h, bool straight);
    GLuint white() const { return white_; }

private:
    GLuint copy_prog_ = 0, map_prog_ = 0;
    GLint u_map_[3] = {-1, -1, -1}, u_src_ = -1, u_blend_ = -1, u_look_ = -1;
    GLint u_straight_ = -1;
    GLuint prog_ = 0, vao_ = 0, vbo_ = 0, white_ = 0;
    GLint u_mode_ = -1, u_alpha_ = -1, u_scale_ = -1, u_shift_ = -1, u_range_ = -1, u_k_ = -1, u_opacity_ = -1, u_color_ = -1, u_premult_ = -1, u_soft_ = -1;
};

// WLC1-avkodaren på grafikkortet, delad av alla bilder.
GLuint wlc1_program();
GLuint compile_program(const char* vs, const char* fs);

}
