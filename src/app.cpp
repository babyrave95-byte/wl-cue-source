#include "app.h"
#include "computer_settings.h"
#include "convert/process.h"
#include "media/probe.h"
#include "render/gl_api.h"
#include "ui/dialogs.h"
#include "ui/logo.h"
#include "ui/theme.h"
#if defined(__APPLE__)
#include "platform/mac.h"
#endif
#include "ui/ui.h"
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl3.h"

extern "C" {
#include <libavutil/log.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <iostream>

namespace fs = std::filesystem;

double App::now() const { return engine ? engine->now() : 0.0; }

void App::set_status(const std::string& s) {
    status = s;
    status_time = now();
}

void App::update_title() {
    std::string name = ws.path.empty() ? "Untitled" : media::utf8_filename(ws.path);
    SDL_SetWindowTitle(window, ((ws.dirty ? "• " : "") + name + " - WL Cue").c_str());
}

bool App::init(int argc, char** argv) {
    std::vector<std::string> media_files;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--selftest" && i + 1 < argc) selftest_workspace = argv[++i];
        else if (a == "--seconds" && i + 1 < argc) selftest_seconds = std::atof(argv[++i]);
        else if (a == "--shot" && i + 1 < argc) selftest_shot = argv[++i];
        else if (a == "--control-port" && i + 1 < argc) control_port = std::atoi(argv[++i]);
        else if (a == "--countdown-port" && i + 1 < argc) countdown_port = std::atoi(argv[++i]);
        else if (!a.empty() && a[0] != '-') {
            // Filmer som släpps på programikonen läggs till i en ny visning.
            if (media::guess_kind_from_extension(a) != media::FileKind::Unknown) media_files.push_back(a);
            else ws.path = a;
        }
    }
    av_log_set_level(AV_LOG_ERROR);
#if defined(_WIN32)
    SDL_SetHint("SDL_WINDOWS_DPI_SCALING", "1");
#elif defined(__APPLE__)
    SDL_SetHint(SDL_HINT_MAC_CTRL_CLICK_EMULATE_RIGHT_CLICK, "1");
    mac::stay_awake();
#endif
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0"); // helskärmsutgångar ska inte minimeras när man klickar i kontrollfönstret
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
        std::cerr << "SDL_Init: " << SDL_GetError() << "\n";
        return false;
    }
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);

    SDL_Rect usable{0, 0, 1600, 1000};
    SDL_GetDisplayUsableBounds(0, &usable);
    const int w = std::min(1600, usable.w - 40), h = std::min(1000, usable.h - 60);
    window = SDL_CreateWindow("WL Cue", SDL_WINDOWPOS_CENTERED_DISPLAY(0), SDL_WINDOWPOS_CENTERED_DISPLAY(0), w, h,
                              SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window) {
        // Äldre drivrutiner: försök med OpenGL 3.2.
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
        window = SDL_CreateWindow("WL Cue", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                                  SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    }
    ctx = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!ctx) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
        ctx = window ? SDL_GL_CreateContext(window) : nullptr;
    }
    if (!ctx || SDL_GL_MakeCurrent(window, ctx) != 0 || !load_gl()) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "WL Cue", "OpenGL 3.2 is required. Update the graphics driver and try again.", nullptr);
        return false;
    }
    ui::set_window_icon(window);
    if (const char* r = reinterpret_cast<const char*>(glGetString(GL_RENDERER))) gl_renderer = r;
    if (const char* v = reinterpret_cast<const char*>(glGetString(GL_VERSION))) gl_version = v;
    perf.snap.gpu_name = gl_renderer;
    perf.snap.gl_version = gl_version;
    presenter = std::make_unique<render::WindowPresenter>();

    float ddpi = 96.0f;
    if (SDL_GetDisplayDPI(0, &ddpi, nullptr, nullptr) == 0 && ddpi > 0) ui_scale = std::clamp(ddpi / 96.0f, 1.0f, 3.0f);
    float density = 1.0f;
#if defined(__APPLE__)
    // macOS räknar i punkter: storlekarna är desamma på alla skärmar, men text och logga ritas i skärmens riktiga upplösning.
    ui_scale = 1.0f;
    int points = 0, pixels = 0;
    SDL_GetWindowSize(window, &points, nullptr);
    SDL_GL_GetDrawableSize(window, &pixels, nullptr);
    if (points > 0 && pixels > points) density = float(pixels) / float(points);
    ui::logo_density = density;
#endif
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // Ingen tangentbordsnavigering: mellanslag ska bara betyda GO, aldrig "tryck på knappen som har fokus".
    io.IniFilename = nullptr; // fönsterlayouten är fast
    ui::apply_theme(ui_scale);
    ui::load_fonts(ui_scale, density);
    ImGui_ImplSDL2_InitForOpenGL(window, ctx);
    ImGui_ImplOpenGL3_Init("#version 150");

    if (!outputs.init(ctx)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "WL Cue", "The graphics driver could not compile the video shaders.", window);
        return false;
    }
    engine = std::make_unique<show::Engine>(ws, mixer);

    std::string error;
    const std::string start_path = !selftest_workspace.empty() ? selftest_workspace : ws.path;
    ws.path.clear();
    if (!start_path.empty()) {
        if (!ws.load(start_path, error)) {
            std::cerr << error << "\n";
            if (!selftest_workspace.empty()) { selftest_result = 2; return false; }
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "WL Cue", error.c_str(), window);
        }
    }
    if (!mixer.open(ws.settings.audio_device, error)) {
        std::cerr << "Audio: " << error << "\n";
        if (!ws.settings.audio_device.empty() && mixer.open("", error)) set_status("Audio device not found, using the system default");
        else set_status("No audio device: " + error);
    }
    // Utan självtest öppnas utgångarna som fönster först när användaren slår på dem (Visa > Utgångar live).
    outputs.set_live(!selftest_workspace.empty());
    perf_open = !selftest_workspace.empty();
    if (selftest_workspace.empty()) {
        // Säkert läge vid start: helskärmsutgångar visas först när man slår på dem.
        outputs.set_live(false);
    }
    if (!ws.cues.empty()) engine->set_playhead(ws.cues.front()->id);
    update_title();
    if (selftest_workspace.empty() || control_port > 0) remote.init(control_port);
    if (selftest_workspace.empty() || countdown_port > 0) countdown.init(countdown_port);
    if (selftest_workspace.empty()) {
        const auto j = load_computer_settings("convert.json");
        if (j.contains("ask") && j["ask"].is_boolean()) ask_convert = j["ask"];
        if (j.contains("quality") && j["quality"].is_number_integer()) converter.set_quality(j["quality"]);
        converter.start(convert::own_program());
        add_files(media_files);
    }
    return true;
}

void App::shutdown() {
    converter.stop();
    remote.stop();
    countdown.stop();
    engine.reset();
    outputs.shutdown();
    mixer.close();
    ui::free_logo_textures();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    presenter.reset();
    if (ctx) SDL_GL_DeleteContext(ctx);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
}

void App::checkpoint() {
    undo.push_back(ws.to_json());
    if (undo.size() > 200) undo.erase(undo.begin());
    redo.clear();
    ws.dirty = true;
}

void App::begin_edit() {
    if (undo_pending.empty()) undo_pending = ws.to_json();
}

void App::end_edit() {
    if (undo_pending.empty()) return;
    if (undo_pending != ws.to_json()) {
        undo.push_back(undo_pending);
        if (undo.size() > 200) undo.erase(undo.begin());
        redo.clear();
        ws.dirty = true;
    }
    undo_pending.clear();
}

static void restore(App& a, const std::string& json) {
    std::string err;
    const std::string path = a.ws.path;
    const uint32_t playhead = a.engine->playhead;
    a.ws.from_json(json, err);
    a.ws.path = path;
    a.ws.dirty = true;
    a.engine->rebind();
    if (!a.ws.find(a.selected)) a.selected = 0;
    a.engine->set_playhead(a.ws.find(playhead) ? playhead : (a.ws.cues.empty() ? 0 : a.ws.cues.front()->id));
}

void App::do_undo() {
    if (undo.empty()) return;
    redo.push_back(ws.to_json());
    const std::string s = undo.back();
    undo.pop_back();
    restore(*this, s);
    set_status("Undo");
}

void App::do_redo() {
    if (redo.empty()) return;
    undo.push_back(ws.to_json());
    const std::string s = redo.back();
    redo.pop_back();
    restore(*this, s);
    set_status("Redo");
}

void App::new_workspace() {
    engine->stop_all(0);
    learn = Learn::None;
    ws = show::Workspace{};
    ++show_serial;
    converter.decline();
    undo.clear();
    redo.clear();
    selected = 0;
    engine->set_playhead(0);
    update_title();
}

void App::open_workspace(const std::string& path) {
    show::Workspace next;
    std::string error;
    if (!next.load(path, error)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "WL Cue", error.c_str(), window);
        return;
    }
    engine->stop_all(0);
    learn = Learn::None;
    ws = std::move(next);
    ++show_serial;
    converter.decline();
    undo.clear();
    redo.clear();
    selected = 0;
    engine->set_playhead(ws.cues.empty() ? 0 : ws.cues.front()->id);
    // Ljudenheten följer arbetsfilen.
    if (!ws.settings.audio_device.empty() && ws.settings.audio_device != mixer.device_name()) {
        if (!mixer.open(ws.settings.audio_device, error)) { mixer.open("", error); set_status("Audio device not found, using the system default"); }
    }
    // Saknade filer: säg till direkt, inte först vid GO.
    int missing = 0;
    ws.for_each([&](const show::CuePtr& c, int) {
        std::error_code ec;
        if (!c->file.empty() && !fs::exists(fs::u8path(c->file), ec)) ++missing;
    });
    set_status(missing ? std::to_string(missing) + " cue(s) point to missing files" : "Opened " + media::utf8_filename(path));
    update_title();
}

bool App::save_workspace(bool save_as) {
    std::string path = ws.path;
    if (save_as || path.empty()) {
        path = ui::save_file("Save workspace", ws.path.empty() ? "Show.wlcue" : media::utf8_filename(ws.path));
        if (path.empty()) return false;
    }
    std::string error;
    if (!ws.save(path, error)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "WL Cue", error.c_str(), window);
        return false;
    }
    set_status("Saved " + media::utf8_filename(path));
    update_title();
    return true;
}

// Ny cue efter den valda (i samma lista), annars sist.
static void insert_after_selection(App& a, const show::CuePtr& c) {
    show::CuePtr sel = a.ws.find(a.selected);
    std::vector<show::CuePtr>* list = &a.ws.cues;
    size_t at = list->size();
    if (sel) {
        if (sel->type == show::CueType::Group && sel->expanded && c->type != show::CueType::Group) {
            list = &sel->children;
            at = list->size();
        } else if (auto* l = a.ws.list_of(sel->id)) {
            list = l;
            at = size_t(a.ws.index_in_list(sel->id) + 1);
        }
    }
    list->insert(list->begin() + ptrdiff_t(at), c);
    a.selected = c->id;
    if (a.engine->playhead == 0) a.engine->set_playhead(c->id);
}

void App::add_cue(show::CueType type) {
    checkpoint();
    show::CuePtr c = ws.make(type);
    show::CuePtr sel = ws.find(selected);
    // Fade- och stopp-cuer riktas mot den valda cuen.
    if (sel && show::has_target(type) && sel->type != show::CueType::Fade && sel->type != show::CueType::Stop) {
        c->target = sel->id;
        c->name = std::string(type == show::CueType::Fade ? "Fade " : "Stop ") + sel->name;
    }
    if (type == show::CueType::Text) c->name = "Text";
    if (type == show::CueType::Ndi) io::ndi_sources(); // börja leta källor direkt
    insert_after_selection(*this, c);
    engine->prepare_around_playhead();
}

void App::add_files(const std::vector<std::string>& files) {
    if (files.empty()) return;
    checkpoint();
    for (const auto& f : files) {
        media::FileKind kind = media::guess_kind_from_extension(f);
        const media::MediaInfo info = media::probe(f);
        if (info.kind != media::FileKind::Unknown) kind = info.kind;
        if (kind == media::FileKind::Unknown) { set_status("Unsupported file: " + media::utf8_filename(f)); continue; }
        const show::CueType type = kind == media::FileKind::Audio ? show::CueType::Audio
                                 : kind == media::FileKind::Image ? show::CueType::Image : show::CueType::Video;
        show::CuePtr c = ws.make(type);
        c->file = f;
        std::string name = media::utf8_filename(f);
        const size_t dot = name.rfind('.');
        c->name = dot != std::string::npos && dot > 0 ? name.substr(0, dot) : name;
        insert_after_selection(*this, c);
        // WLC1 och HAP avkodas redan på grafikkortet. Allt annat går lättare som WLC1.
        if (ask_convert && type == show::CueType::Video && info.error.empty() && info.codec != "WLC1" && info.codec != "HAP") {
            convert::Item item;
            item.input = f;
            item.codec = info.codec;
            item.width = info.width;
            item.height = info.height;
            item.fps = info.fps;
            item.duration = info.duration;
            item.cues = {c->id};
            item.show = show_serial;
            if (!convert_window) converter.clear_finished();
            converter.ask(item);
            convert_window = true;
        }
    }
    engine->prepare_around_playhead();
}

void App::open_paths(const std::vector<std::string>& paths) {
    std::vector<std::string> media_files;
    for (const auto& f : paths) {
        if (f.size() > 6 && f.substr(f.size() - 6) == ".wlcue") { open_workspace(f); return; }
        media_files.push_back(f);
    }
    add_files(media_files);
}

void App::take_converted() {
    for (const auto& item : converter.collect()) {
        const std::string name = media::utf8_filename(item.output);
        // Har cuen fått en annan fil under tiden, eller är en annan visning öppen, rörs ingenting.
        std::vector<show::CuePtr> cues;
        if (item.show == show_serial)
            ws.for_each([&](const show::CuePtr& c, int) {
                if (c->file == item.input && std::find(item.cues.begin(), item.cues.end(), c->id) != item.cues.end()) cues.push_back(c);
            });
        if (cues.empty()) { set_status("Converted " + name + ". No cue was changed"); continue; }
        checkpoint();
        for (auto& c : cues) c->file = item.output;       // det som spelar just nu fortsätter med originalet
        engine->prepare_around_playhead();
        set_status("Converted. The cue now plays " + name);
    }
}

void App::save_convert_settings() {
    save_computer_settings("convert.json", {{"ask", ask_convert}, {"quality", converter.quality()}});
}

void App::delete_selected() {
    show::CuePtr c = ws.find(selected);
    if (!c) return;
    checkpoint();
    engine->stop(c, 0);
    std::vector<show::CuePtr>* list = ws.list_of(c->id);
    int at = ws.index_in_list(c->id);
    const bool was_playhead = engine->playhead == c->id;
    ws.remove(c->id);
    selected = 0;
    if (list && !list->empty()) selected = (*list)[size_t(std::min(at, int(list->size()) - 1))]->id;
    if (was_playhead) engine->set_playhead(selected);
}

void App::duplicate_selected() {
    if (!ws.find(selected)) return;
    checkpoint();
    if (auto c = ws.duplicate(selected)) selected = c->id;
}

void App::group_selected() {
    show::CuePtr c = ws.find(selected);
    if (!c) return;
    checkpoint();
    auto* list = ws.list_of(c->id);
    const int at = ws.index_in_list(c->id);
    show::CuePtr g = ws.make(show::CueType::Group);
    g->name = "Group";
    g->children.push_back(c);
    (*list)[size_t(at)] = g;
    if (engine->playhead == c->id) engine->set_playhead(g->id);
    selected = g->id;
}

void App::move_selected(int delta) {
    show::CuePtr c = ws.find(selected);
    if (!c) return;
    auto* list = ws.list_of(c->id);
    const int at = ws.index_in_list(c->id), to = at + delta;
    if (!list || to < 0 || to >= int(list->size())) return;
    checkpoint();
    std::swap((*list)[size_t(at)], (*list)[size_t(to)]);
}

void App::panic() {
    // Första trycket tonar ut allt, ett andra tryck inom fadetiden stoppar direkt.
    const double t = now();
    const bool second = t - last_panic < std::max(0.5, ws.settings.panic_fade);
    engine->stop_all(second ? 0.0 : ws.settings.panic_fade);
    last_panic = t;
    set_status(second ? "Stopped everything" : "Fading out everything");
}

void App::run() {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    auto last = Clock::now();
    bool selftest_go_done = false;
    double next_selftest_go = 0.5;
    while (running) {
        const auto frame_start = Clock::now();
        SDL_Event e;
        std::vector<std::string> dropped_files;             // flera filer på en gång blir en ändring och en fråga
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_WINDOWEVENT && outputs.owns_window(e.window.windowID)) {
                if (e.window.event == SDL_WINDOWEVENT_CLOSE) outputs.on_window_closed(e.window.windowID);
                continue; // utgångsfönstren tar inte emot gränssnittet
            }
            if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && outputs.owns_window(e.key.windowID)) {
                // Tangenter i ett utgångsfönster: GO, Stoppa allt och cuernas egna tangenter fungerar ändå.
                if (cue_key(e.key)) continue;
                if (e.type == SDL_KEYDOWN && !e.key.repeat) {
                    if (e.key.keysym.sym == SDLK_SPACE) engine->go();
                    else if (e.key.keysym.sym == SDLK_ESCAPE) panic();
                }
                continue;
            }
            if ((e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEWHEEL) &&
                outputs.owns_window(e.type == SDL_MOUSEMOTION ? e.motion.windowID : e.type == SDL_MOUSEWHEEL ? e.wheel.windowID : e.button.windowID)) {
                // En knapp som trycktes i kontrollfönstret kan släppas över en utgång. Utan släppet tror gränssnittet att knappen
                // är nere och håller kvar musen i utgångens fönster, så att klick i kontrollfönstret inte når fram.
                if (e.type != SDL_MOUSEBUTTONUP) continue;
                e.button.windowID = SDL_GetWindowID(window);
            }
            if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && cue_key(e.key)) continue;
            ImGui_ImplSDL2_ProcessEvent(&e);
            if (e.type == SDL_QUIT || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE && e.window.windowID == SDL_GetWindowID(window))) {
                quit_requested = true;
            } else if (e.type == SDL_DROPFILE && e.drop.file) {
                dropped_files.push_back(e.drop.file);
                SDL_free(e.drop.file);
            }
        }
        if (!dropped_files.empty()) open_paths(dropped_files);
        take_converted();
        if (quit_requested) {
            quit_requested = false;
            if (ws.dirty && selftest_workspace.empty()) { confirm_discard = true; after_discard = AfterDiscard::Quit; }
            else if (converter.busy()) confirm_convert_quit = true;
            else running = false;
        }

        remote.update(*this);
        update_midi();
        update_clock();
        engine->update();
        countdown.update(*this);

        // Självtest: GO direkt, sedan alla cuer i tur och ordning varannan sekund.
        if (!selftest_workspace.empty()) {
            const double t = std::chrono::duration<double>(Clock::now() - started).count();
            if (t > next_selftest_go && engine->playhead) { engine->go(); next_selftest_go = t + 3.0; selftest_go_done = true; }
            if (t > selftest_seconds) running = false;
        }

        outputs.render(ws, *engine);
        outputs.send(ws, mixer);
        outputs.present(ws, ws.settings.vsync);
        SDL_GL_MakeCurrent(window, ctx);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        ui::draw(*this);
        ImGui::Render();
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(window, &dw, &dh);
        glBindFramebuffer(GL_FRAMEBUFFER, presenter->begin(window, dw, dh));
        glViewport(0, 0, dw, dh);
        glClearColor(0.075f, 0.082f, 0.094f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        // Kontrollfönstret väntar på skärmen bara när ingen utgång gör det.
        const bool paced = outputs.paced();
        const bool wait = !(paced || (outputs.open_windows() > 0 && ws.settings.vsync));
        if (!running && !selftest_shot.empty()) {
            // Självtestet: spara även kontrollfönstret, för att granska gränssnittet.
            std::vector<uint8_t> px(size_t(dw) * dh * 3);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, dw, dh, GL_RGB, GL_UNSIGNED_BYTE, px.data());
            if (FILE* f = std::fopen((selftest_shot + ".ui.ppm").c_str(), "wb")) {
                std::fprintf(f, "P6\n%d %d\n255\n", dw, dh);
                for (int y = dh - 1; y >= 0; --y) std::fwrite(px.data() + size_t(y) * dw * 3, 1, size_t(dw) * 3, f);
                std::fclose(f);
            }
        }
        presenter->end(window, wait);
        if (paced) outputs.pace();

        // Prestanda
        uint64_t media = 0, presented = 0, dropped = 0;
        int qmin = -1, qcap = 0, active = 0;
        for (const auto& i : engine->instances()) {
            if (i->state == show::RunState::Done) continue;
            ++active;
            if (i->video) {
                const auto s = i->video->stats();
                media += s.bytes_read;
                presented += s.presented;
                dropped += s.dropped;
                if (!i->video->is_still()) { qmin = qmin < 0 ? s.queued : std::min(qmin, s.queued); qcap = s.queue_capacity; }
            }
            if (i->audio_src) media += i->audio_src->bytes_read();
        }
        const auto now_t = Clock::now();
        perf.frame(std::chrono::duration<double, std::milli>(now_t - last).count());
        last = now_t;
        perf.set_counters(media, outputs.uploaded_bytes());
        if (outputs.layers_drawn() > 0) ++selftest_frames; // bildrutor där något syntes på en utgång
        if (perf.tick()) {
            auto& s = perf.snap;
            s.gpu_ms = outputs.gpu_ms();
            s.audio_latency_ms = mixer.latency_ms();
            s.audio_load = mixer.callback_load() * 100.0;
            s.audio_underruns = mixer.underruns();
            s.voices = mixer.voices();
            s.video_presented = presented;
            s.video_dropped = dropped;
            s.decode_queue_min = qmin;
            s.decode_queue_cap = qcap;
            s.active_cues = active;
            s.output_fps.clear();
            for (size_t o = 0; o < ws.outputs.size(); ++o) s.output_fps.push_back(outputs.output_fps(o));
            if (!selftest_workspace.empty()) {
                std::cout << "selftest fps=" << s.ui_fps << " frame_ms=" << s.frame_ms << " gpu_ms=" << s.gpu_ms
                          << " cpu=" << s.cpu_process << "% media_mb_s=" << s.media_read_mb << " upload_mb_s=" << s.upload_mb
                          << " active=" << active << " presented=" << presented << " dropped=" << dropped
                          << " queue_min=" << qmin << "/" << qcap
                          << " voices=" << s.voices << " underruns=" << s.audio_underruns << std::endl;
            }
        }
        (void)frame_start;
    }
    if (!selftest_shot.empty()) ui::save_output_shot(*this, 0, selftest_shot);
    if (!selftest_workspace.empty()) {
        // Självtestet misslyckas om en cue gav fel eller om ingen bild visades fast det fanns bild-cuer.
        bool visual = false;
        ws.for_each([&](const show::CuePtr& c, int) { visual = visual || show::is_visual(c->type); });
        if (!engine->last_error.empty()) { std::cout << "selftest error: " << engine->last_error << std::endl; selftest_result = 3; }
        else if (visual && selftest_frames == 0) { std::cout << "selftest error: no frames were shown" << std::endl; selftest_result = 4; }
        else if (const std::string icon = ui::missing_icon(); !icon.empty()) { std::cout << "selftest error: no icon for " << icon << std::endl; selftest_result = 5; }
        std::cout << "selftest done, frames shown " << selftest_frames << ", result " << selftest_result << std::endl;
    }
}
