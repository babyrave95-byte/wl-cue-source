#include "app.h"
#include "render/mapped_memory.h"
#include "computer_settings.h"
#include "crash_log.h"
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
#include "ui/clip_view.h"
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
#include <fstream>
#include <functional>
#include <cstdio>
#include <iostream>
#include <random>
#include <sstream>

namespace fs = std::filesystem;

double App::now() const { return engine ? engine->now() : 0.0; }

void App::set_status(const std::string& s) {
    status = s;
    crashlog::info("Told the user: " + s);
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
        else if (a == "--script" && i + 1 < argc) {
            std::ifstream f(argv[++i]);
            for (std::string line; std::getline(f, line);) {
                std::istringstream in(line);
                Step s;
                if (!(in >> s.at >> s.what)) continue;
                std::getline(in >> std::ws, s.value);
                selftest_script.push_back(s);
            }
        }
        else if (a == "--shot" && i + 1 < argc) selftest_shot = argv[++i];
        else if (a == "--control-port" && i + 1 < argc) control_port = std::atoi(argv[++i]);
        else if (a == "--countdown-port" && i + 1 < argc) countdown_port = std::atoi(argv[++i]);
        else if (a == "--clock-log" && i + 1 < argc) clock_log = argv[++i];
        else if (a == "--computers" && i + 1 < argc) sync_file = argv[++i];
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
    // Prov på en dator där någon arbetar: fönstret finns men syns aldrig.
    const Uint32 unseen = !selftest_workspace.empty() && std::getenv("WLCUE_HIDDEN") ? Uint32(SDL_WINDOW_HIDDEN) : 0;
    window = SDL_CreateWindow("WL Cue", SDL_WINDOWPOS_CENTERED_DISPLAY(0), SDL_WINDOWPOS_CENTERED_DISPLAY(0), w, h,
                              SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | unseen);
    if (!window) {
        // Äldre drivrutiner: försök med OpenGL 3.2.
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
        window = SDL_CreateWindow("WL Cue", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                                  SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | unseen);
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
    crashlog::info("Graphics: " + gl_renderer + ", OpenGL " + gl_version);
    for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
        SDL_DisplayMode m{};
        const char* name = SDL_GetDisplayName(i);
        SDL_GetCurrentDisplayMode(i, &m);
        crashlog::info("Screen " + std::to_string(i + 1) + ": " + (name ? name : "") + " " + std::to_string(m.w) + "x" + std::to_string(m.h) + " " + std::to_string(m.refresh_rate) + " Hz");
    }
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
    engine->forget_lists();
    update_title();
    if (selftest_workspace.empty() || control_port > 0) remote.init(control_port);
    if (selftest_workspace.empty() || countdown_port > 0) countdown.init(countdown_port);
    if (selftest_workspace.empty() || !sync_file.empty()) sync.init(sync_file);
    if (selftest_workspace.empty()) {
        const auto j = load_computer_settings("convert.json");
        if (j.contains("ask") && j["ask"].is_boolean()) ask_convert = j["ask"];
        if (j.contains("quality") && j["quality"].is_number_integer()) converter.set_quality(j["quality"]);
        converter.start(convert::own_program());
        const auto view = load_computer_settings("view.json");
        if (view.contains("list_size") && view["list_size"].is_number_integer()) list_size = std::clamp(view["list_size"].get<int>(), 0, ui::LIST_SIZES - 1);
        add_files(media_files);
    }
    return true;
}

void App::set_list_size(int size) {
    list_size = std::clamp(size, 0, ui::LIST_SIZES - 1);
    if (selftest_workspace.empty()) save_computer_settings("view.json", {{"list_size", list_size}});
}

void App::shutdown() {
    ui::clip_shutdown();
    converter.stop();
    capacity.stop();
    remote.stop();
    sync.keep_draft(*this);
    sync.stop();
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
    ++edits;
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
        ++edits;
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
    ++a.edits;
    a.engine->rebind();
    for (auto it = a.picked.begin(); it != a.picked.end();) it = a.ws.find(*it) ? std::next(it) : a.picked.erase(it);
    if (!a.ws.find(a.selected)) a.selected = a.picked.empty() ? 0 : *a.picked.begin();
    a.engine->set_playhead(playhead == 0 || a.ws.find(playhead) ? playhead : (a.ws.cues().empty() ? 0 : a.ws.cues().front()->id));
}

void App::replace_show(const std::string& json) {
    end_edit();
    checkpoint();
    restore(*this, json);
}

void App::set_live(bool on) {
    if (sync.controls()) sync.order_live(on);
    else outputs.set_live(on);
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
    select(0);
    engine->forget_lists();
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
    select(0);
    engine->forget_lists();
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
    if (sync.config().role == netsync::Role::Follower) {         // visningen är huvuddatorns
        if (sync.controls()) sync.order_save();
        set_status(sync.controls() ? "The main computer saves the show" : sync.preparing() ? "What you prepare is kept on this computer. Send it from Window > Computers." : "The show is saved on the main computer");
        return false;
    }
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

// ---------- markeringen ----------

void App::select(uint32_t id) {
    selected = id;
    picked.clear();
    if (id) picked.insert(id);
}

void App::select_more(uint32_t id, bool range) {
    if (range && selected) {
        const auto a = std::find(rows.begin(), rows.end(), selected), b = std::find(rows.begin(), rows.end(), id);
        if (a != rows.end() && b != rows.end()) { picked = std::set<uint32_t>(std::min(a, b), std::max(a, b) + 1); return; }
    }
    if (selected) picked.insert(selected);
    if (!picked.count(id)) { picked.insert(id); selected = id; return; }
    picked.erase(id);
    if (selected == id) selected = picked.empty() ? 0 : *picked.begin();
}

void App::select_all() {
    if (rows.empty()) return;
    picked = std::set<uint32_t>(rows.begin(), rows.end());
    if (!picked.count(selected)) selected = rows.front();
}

std::vector<show::CuePtr> App::selection() const {
    std::vector<show::CuePtr> out;
    std::function<void(const std::vector<show::CuePtr>&)> walk = [&](const std::vector<show::CuePtr>& list) {
        for (const auto& c : list) if (is_picked(c->id)) out.push_back(c); else walk(c->children);
    };
    for (const auto& l : ws.lists) walk(l->children);
    return out;
}

// ---------- cuelistorna ----------

void App::show_list(uint32_t id) {
    if (id == ws.list()->id) return;
    engine->show_list(id);
    select(engine->playhead);
}

void App::add_list() {
    checkpoint();
    std::string name;
    for (int n = int(ws.lists.size()) + 1; name.empty(); ++n) {
        name = "List " + std::to_string(n);
        for (const auto& l : ws.lists) if (l->name == name) { name.clear(); break; }
    }
    show_list(ws.add_list(name)->id);
}

void App::delete_list(uint32_t id) {
    const auto it = std::find_if(ws.lists.begin(), ws.lists.end(), [&](const show::CuePtr& l) { return l->id == id; });
    if (it == ws.lists.end() || ws.lists.size() < 2) return;
    checkpoint();
    engine->stop(*it, 0);
    const size_t at = size_t(it - ws.lists.begin());
    if (ws.list()->id == id) show_list(ws.lists[at ? at - 1 : 1]->id);
    ws.lists.erase(ws.lists.begin() + ptrdiff_t(at));
}

// Ny cue efter den valda (i samma lista), annars sist.
static void insert_after_selection(App& a, const show::CuePtr& c) {
    show::CuePtr sel = a.ws.find(a.selected);
    std::vector<show::CuePtr>* list = &a.ws.cues();
    size_t at = list->size();
    if (sel && a.ws.home_of(sel->id) == a.ws.list()) {
        // En fade eller stopp av gruppen ska inte ligga i den.
        if (sel->type == show::CueType::Group && sel->expanded && c->type != show::CueType::Group && !show::has_target(c->type)) {
            list = &sel->children;
            at = list->size();
        } else if (auto* l = a.ws.list_of(sel->id)) {
            list = l;
            at = size_t(a.ws.index_in_list(sel->id) + 1);
        }
    }
    list->insert(list->begin() + ptrdiff_t(at), c);
    a.select(c->id);
    if (a.engine->playhead == 0) a.engine->set_playhead(c->id);
}

void App::add_cue(show::CueType type, const Spot* spot) {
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
    const show::CuePtr in = spot ? ws.find(spot->in) : nullptr;
    if (in) {
        in->children.insert(in->children.begin() + std::clamp(spot->at, 0, int(in->children.size())), c);
        in->expanded = true;
        if (ws.home_of(in->id) == ws.list()) {
            select(c->id);
            if (engine->playhead == 0) engine->set_playhead(c->id);
        }
    } else insert_after_selection(*this, c);
    engine->prepare_around_playhead();
}

void App::place(const std::vector<uint32_t>& ids, Spot spot) {
    const show::CuePtr in = ws.find(spot.in);
    if (!in || ids.empty()) return;
    std::vector<show::CuePtr> cues;
    for (uint32_t id : ids) {
        if (ws.inside(in->id, id)) return;       // en grupp kan inte läggas i sig själv
        if (const auto c = ws.find(id)) cues.push_back(c);
    }
    auto moving = [&](const show::CuePtr& c) { return std::find(cues.begin(), cues.end(), c) != cues.end(); };
    // Cuen som det flyttade ska hamna före, eftersom platserna ändras när cuerna tas bort.
    size_t at = size_t(std::clamp(spot.at, 0, int(in->children.size())));
    while (at < in->children.size() && moving(in->children[at])) ++at;
    const show::CuePtr before = at < in->children.size() ? in->children[at] : nullptr;
    checkpoint();
    for (const auto& c : cues) ws.remove(c->id);
    auto to = std::find(in->children.begin(), in->children.end(), before);
    in->children.insert(to, cues.begin(), cues.end());
    in->expanded = true;
    // Står standby på en cue som hamnade i en annan lista stannar vi i den här.
    if (const auto home = ws.home_of(engine->playhead); home && home != ws.list()) engine->set_playhead(ws.cues().empty() ? 0 : ws.cues().front()->id);
    engine->prepare_around_playhead();
}

static std::string name_from_file(const std::string& f) {
    const std::string name = media::utf8_filename(f);
    const size_t dot = name.rfind('.');
    return dot != std::string::npos && dot > 0 ? name.substr(0, dot) : name;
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
        c->name = name_from_file(f);
        insert_after_selection(*this, c);
        offer_convert(c, info);
    }
    engine->prepare_around_playhead();
}

void App::offer_convert(const show::CuePtr& c, const media::MediaInfo& info) {
    // WLC1 och HAP avkodas redan på grafikkortet. Allt annat går lättare som WLC1.
    if (!ask_convert || c->type != show::CueType::Video || !info.error.empty() || info.codec == "WLC1" || info.codec == "HAP" || info.turn) return;   // konverteringen tappar filens vridning
    convert::Item item;
    item.input = c->file;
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

// Byter fil och behåller allt annat på cuen. Det som spelar just nu fortsätter med den gamla filen.
void App::replace_file(const show::CuePtr& c, const std::string& file) {
    media::FileKind kind = media::guess_kind_from_extension(file);
    const media::MediaInfo info = media::probe(file);
    if (info.kind != media::FileKind::Unknown) kind = info.kind;
    if (kind == media::FileKind::Unknown) { set_status("Unsupported file: " + media::utf8_filename(file)); return; }
    const show::CueType type = kind == media::FileKind::Audio ? show::CueType::Audio
                             : kind == media::FileKind::Image ? show::CueType::Image : show::CueType::Video;
    if (type != c->type && engine->is_running(c->id)) { set_status("Stop the cue first: the new file is another kind of media"); return; }
    checkpoint();
    // Har cuen kvar namnet från filen följer namnet med.
    if (c->file.empty() ? c->name == show::type_name(c->type) : c->name == name_from_file(c->file)) c->name = name_from_file(file);
    c->type = type;
    c->file = file;
    // Start- och slutpunkter som ligger utanför den nya filen gäller inte längre.
    if (info.duration > 0 && c->in >= info.duration) c->in = 0;
    if (info.duration > 0 && c->out > info.duration) c->out = 0;
    offer_convert(c, info);
    engine->prepare_around_playhead();
    set_status("The cue now plays " + media::utf8_filename(file));
}

void App::open_paths(const std::vector<std::string>& paths) {
    if (locked()) { set_status("This computer follows another one. Change the show on the main computer."); return; }
    std::vector<std::string> media_files;
    for (const auto& f : paths) {
        if (f.size() > 6 && f.substr(f.size() - 6) == ".wlcue") { if (sync.config().role == netsync::Role::Follower) set_status("Shows are opened on the main computer"); else open_workspace(f); return; }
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
    const auto cues = selection();
    if (cues.empty()) return;
    checkpoint();
    // Raden efter det som försvinner blir vald, annars raden före.
    uint32_t next = 0;
    bool passed = false;
    for (uint32_t id : rows) {
        const bool gone = std::any_of(cues.begin(), cues.end(), [&](const show::CuePtr& c) { return ws.inside(id, c->id); });
        if (gone) passed = true;
        else { next = id; if (passed) break; }
    }
    for (const auto& c : cues) {
        engine->stop(c, 0);
        ws.remove(c->id);
    }
    select(next);
    if (!ws.find(engine->playhead)) engine->set_playhead(selected);
}

void App::duplicate_selected() {
    const auto cues = selection();
    if (cues.empty()) return;
    checkpoint();
    std::set<uint32_t> made;
    // Kopiorna hamnar tillsammans, efter den sista av de markerade.
    show::CuePtr after = cues.back();
    for (const auto& c : cues) {
        const auto d = ws.duplicate(c->id);
        if (!d) continue;
        ws.remove(d->id);
        auto* list = ws.list_of(after->id);
        list->insert(list->begin() + ws.index_in_list(after->id) + 1, d);
        after = d;
        made.insert(d->id);
    }
    select(after->id);
    picked = made;
}

std::string App::show_mark() const {
    static const std::string program = std::to_string(std::random_device{}()) + "-" + std::to_string(std::random_device{}());
    return program + "-" + std::to_string(show_serial);
}

void App::copy_selected() {
    const auto cues = selection();
    if (cues.empty()) return;
    if (SDL_SetClipboardText(ws.copy(cues, show_mark()).c_str()) != 0) { set_status("Could not copy: " + std::string(SDL_GetError())); return; }
    set_status(cues.size() == 1 ? "Copied " + cues[0]->name : "Copied " + std::to_string(cues.size()) + " cues");
}

// Kopiorna hamnar efter den sista markerade cuen, även när det är en öppen grupp, annars sist i listan.
void App::paste() {
    char* text = SDL_GetClipboardText();
    const auto made = ws.paste(text ? text : "", show_mark());
    SDL_free(text);
    if (made.empty()) { set_status("There are no copied cues to paste"); return; }
    checkpoint();
    const auto cues = selection();
    std::vector<show::CuePtr>* list = &ws.cues();
    size_t at = list->size();
    if (!cues.empty() && ws.home_of(cues.back()->id) == ws.list()) {
        list = ws.list_of(cues.back()->id);
        at = size_t(ws.index_in_list(cues.back()->id) + 1);
    }
    list->insert(list->begin() + ptrdiff_t(at), made.begin(), made.end());
    ws.dirty = true;
    std::set<uint32_t> ids;
    for (const auto& c : made) ids.insert(c->id);
    select(made.back()->id);
    picked = ids;
    if (engine->playhead == 0) engine->set_playhead(made.front()->id);
    engine->prepare_around_playhead();
    set_status(made.size() == 1 ? "Pasted " + made[0]->name : "Pasted " + std::to_string(made.size()) + " cues");
}

void App::group_selected() {
    const auto cues = selection();
    if (cues.empty()) return;
    checkpoint();
    show::CuePtr g = ws.make(show::CueType::Group);
    auto* list = ws.list_of(cues.front()->id);
    list->insert(list->begin() + ws.index_in_list(cues.front()->id), g);
    const uint32_t standby = engine->playhead;
    bool had = false;
    for (const auto& c : cues) {
        had = had || c->id == standby;
        ws.remove(c->id);
        g->children.push_back(c);
    }
    if (had) engine->set_playhead(g->id);
    select(g->id);
}

void App::move_selected(int delta) {
    auto cues = selection();
    if (cues.empty()) return;
    if (delta > 0) std::reverse(cues.begin(), cues.end());
    bool saved = false;
    for (const auto& c : cues) {
        auto* list = ws.list_of(c->id);
        const int at = ws.index_in_list(c->id), to = at + delta;
        if (to < 0 || to >= int(list->size()) || std::find(cues.begin(), cues.end(), (*list)[size_t(to)]) != cues.end()) continue;
        if (!saved) checkpoint();
        saved = true;
        std::swap((*list)[size_t(at)], (*list)[size_t(to)]);
    }
}

void App::panic() {
    if (locked()) { set_status("This computer follows another one. Stop on the main computer."); return; }
    // Första trycket tonar ut allt, ett andra tryck inom fadetiden stoppar direkt.
    const double t = now();
    const bool second = t - last_panic < std::max(0.5, ws.settings.panic_fade);
    engine->stop_all(second ? 0.0 : ws.settings.panic_fade);
    last_panic = t;
    set_status(second ? "Stopped everything" : "Fading out everything");
}

static ImVec2 script_mouse(-1, -1);

void App::run_script(double t) {
    ImGuiIO& io = ImGui::GetIO();
    auto key = [&](const std::string& name, bool down) {
        const std::pair<const char*, ImGuiKey> mods[] = {{"Shift", ImGuiMod_Shift}, {"Ctrl", ImGuiMod_Ctrl}, {"Cmd", ImGuiMod_Super}, {"Alt", ImGuiMod_Alt}};
        for (const auto& m : mods) if (name == m.first) { io.AddKeyEvent(m.second, down); return; }
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
            if (name == ImGui::GetKeyName(ImGuiKey(k))) io.AddKeyEvent(ImGuiKey(k), down);
    };
    if (!selftest_listen.empty()) {
        std::ifstream f(std::filesystem::u8path(selftest_listen), std::ios::binary);
        f.seekg(std::streamoff(selftest_heard));
        for (std::string line; std::getline(f, line) && !f.eof();) {     // en rad utan radslut är inte färdigskriven
            selftest_heard += line.size() + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t space = line.find(' ');
            if (!line.empty()) selftest_script.push_back({t, line.substr(0, space), space == std::string::npos ? "" : line.substr(space + 1)});
        }
    }
    for (; selftest_step < selftest_script.size() && selftest_script[selftest_step].at <= t; ++selftest_step) {
        const Step s = selftest_script[selftest_step];
        if (s.what == "move") { float x = 0, y = 0; std::istringstream(s.value) >> x >> y; io.AddMousePosEvent(x, y); script_mouse = ImVec2(x, y); }
        else if (s.what == "down" || s.what == "up") io.AddMouseButtonEvent(0, s.what == "down");
        else if (s.what == "rdown" || s.what == "rup") io.AddMouseButtonEvent(1, s.what == "rdown");
        else if (s.what == "key") { key(s.value, true); key(s.value, false); }
        else if (s.what == "hold" || s.what == "release") key(s.value, s.what == "hold");
        else if (s.what == "text") io.AddInputCharactersUTF8(s.value.c_str());
        else if (s.what == "wheel") { float y = 0; std::istringstream(s.value) >> y; io.AddMouseWheelEvent(0, y); }
        else if (s.what == "pause") { if (s.value == "0") engine->resume_all(); else engine->pause_all(); }
        else if (s.what == "seek") { if (!engine->instances().empty()) engine->seek(engine->instances().back(), std::atof(s.value.c_str())); }
        else if (s.what == "computers") sync_window = s.value != "0";
        else if (s.what == "takeover") sync.take_over(*this);
        else if (s.what == "allow") { for (const auto& p : sync.group().peers()) if (!p.allowed && p.name == s.value) sync.group().allow(p.id); }
        else if (s.what == "peers") { for (const auto& p : sync.group().peers()) std::cout << "peer " << p.id << " | " << p.name << " | allowed " << p.allowed << " | connected " << p.connected << " | backup " << p.backup << " | clock " << p.clock_ms << " ms | rtt " << p.rtt_ms << " ms" << std::endl; }
        else if (s.what == "edit") { const size_t bar = s.value.find('|'); sync.group().set_edit(s.value.substr(0, bar), true); }
        else if (s.what == "prepare") sync.set_prepare(*this, s.value != "0", s.value == "discard");
        else if (s.what == "send") sync.send(*this);
        else if (s.what == "catchup") sync.catch_up(*this);
        else if (s.what == "select") select(uint32_t(std::atoi(s.value.c_str())));
        else if (s.what == "name") { if (const auto c = ws.find(selected)) { checkpoint(); c->name = s.value; } }
        else if (s.what == "opacity") { if (const auto c = ws.find(selected)) { checkpoint(); c->opacity = std::atof(s.value.c_str()); } }
        else if (s.what == "file") add_files({s.value});
        else if (s.what == "delete") delete_selected();
        else if (s.what == "undo") do_undo();
        else if (s.what == "dump") { std::ofstream f(std::filesystem::u8path(s.value), std::ios::binary); f << ws.to_json(); }
        else if (s.what == "status") std::cout << "status " << sync.unsent() << " unsent | " << (sync.controls() ? "controls" : sync.preparing() ? "prepares" : sync.following() ? "follows" : "own") << " | " << sync.group().status().error << " | " << sync.group().sending() << " | " << status << std::endl;
        else if (s.what == "listen") selftest_listen = s.value;
        else if (s.what == "go") engine->go();
        else if (s.what == "backup") sync.group().set_backup(s.value, true);
        else if (s.what == "live") outputs.set_live(s.value != "0");
        else if (s.what == "shot") ui_shot = s.value;
        else if (s.what == "replace") { if (const auto c = ws.find(selected)) replace_file(c, s.value); }
        else if (s.what == "save" && s.value.empty()) save_workspace(false);
        else if (s.what == "save") { std::string error; if (!ws.save(s.value, error)) std::cout << "selftest error: " << error << std::endl; }
    }
}

void App::update_capacity() {
    if (!selftest_workspace.empty() && selftest_script.empty()) return;
    const bool idle = engine->instances().empty() && !converter.busy();
    capacity.update(now(), idle, show_serial, gl_renderer, [&] {
        std::vector<std::string> files;
        ws.for_each([&](const show::CuePtr& c, int) { if (c->type == show::CueType::Video && !c->file.empty()) files.push_back(c->file); });
        return files;
    }, [&](const media::FramePtr& f, int n) { return outputs.speed_test(f, n); });
    if (capacity.take_news()) {
        const int n = capacity.result.count_clean();
        set_status(n > 0 ? "This computer can play about " + capacity.result.text() + (n == 1 ? " WLC1 video" : " WLC1 videos") + " in 4K50 at once" + (capacity.result.remote.empty() ? "" : " while " + capacity.result.remote + " is connected")
                         : "This computer is too slow for WLC1 videos in 4K50");
    }
}

void App::run() {
    if (!selftest_script.empty()) converter.start(convert::own_program());     // styrda prov kan titta på frågan om WLC1
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    auto last = Clock::now(), drawn = Clock::time_point{};
    bool selftest_go_done = false;
    double next_selftest_go = 0.5;
    while (running) {
        const auto frame_start = Clock::now();
        crashlog::alive();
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
            if (selftest_script.empty()) ImGui_ImplSDL2_ProcessEvent(&e); // annars stör den riktiga musen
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

        crashlog::state("Show", ws.path.empty() ? "not saved in a file" : ws.path);
        crashlog::state("Outputs on screens", outputs.live() ? "on" : "off");
        remote.update(*this);
        update_midi();
        update_clock();
        sync.update(*this);
        engine->update();
        sync.publish(*this);
        countdown.update(*this);
        update_capacity();

        // Självtest: GO direkt, sedan alla cuer i tur och ordning varannan sekund.
        if (!selftest_workspace.empty()) {
            const double t = std::chrono::duration<double>(Clock::now() - started).count();
            run_script(t);
            if (selftest_script.empty() && !locked() && t > next_selftest_go && engine->playhead) { engine->go(); next_selftest_go = t + 3.0; selftest_go_done = true; }
            if (t > selftest_seconds) running = false;
        }

        if (!clock_log.empty()) {
            static std::ofstream log(clock_log);
            const double t = engine->now();
            log << std::fixed << std::chrono::duration<double>(Clock::now().time_since_epoch()).count() << " " << t;
            for (const auto& i : engine->instances())
                if (i->state != show::RunState::PreWait && i->state != show::RunState::Done)
                    log << " " << i->cue->number << ":" << i->elapsed(t) << ":" << (i->pending_frame ? i->pending_frame->pts : -1.0) << ":" << i->out_opacity * i->mix;
            log << "\n";
        }
        outputs.render(ws, *engine);
        outputs.send(ws, mixer);
        outputs.present(ws, ws.settings.vsync);
        SDL_GL_MakeCurrent(window, ctx);

        // Kontrollfönstret väntar på skärmen bara när ingen utgång gör det.
        const bool paced = outputs.paced();
        const bool wait = !(paced || (outputs.open_windows() > 0 && ws.settings.vsync));
        // Medan tunga filmer spelar ritas det 30 gånger i sekunden, så att tiden räcker till utgångarna.
        const bool heavy = !wait && perf.snap.upload_mb > 1000 && running && ui_shot.empty();
        if (heavy && std::chrono::duration<double>(frame_start - drawn).count() < 1 / 33.0) {
            if (paced) outputs.pace();
        } else {
        drawn = frame_start;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        if (!selftest_script.empty()) ImGui::GetIO().AddMousePosEvent(script_mouse.x, script_mouse.y); // i stället för den riktiga musen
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
        if (!running && !selftest_shot.empty()) ui_shot = selftest_shot + ".ui.ppm";
        if (!ui_shot.empty()) {
            // Självtestet: spara även kontrollfönstret, för att granska gränssnittet.
            std::vector<uint8_t> px(size_t(dw) * dh * 3);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, dw, dh, GL_RGB, GL_UNSIGNED_BYTE, px.data());
            if (FILE* f = std::fopen(ui_shot.c_str(), "wb")) {
                std::fprintf(f, "P6\n%d %d\n255\n", dw, dh);
                for (int y = dh - 1; y >= 0; --y) std::fwrite(px.data() + size_t(y) * dw * 3, 1, size_t(dw) * 3, f);
                std::fclose(f);
            }
            ui_shot.clear();
        }
        presenter->end(window, wait);
        if (paced) outputs.pace();
        }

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
                          << " mapped_mb=" << (render::mapped_memory().bytes() >> 20) << " mapped_frames=" << render::mapped_memory().frames() << " voices=" << s.voices << " underruns=" << s.audio_underruns << std::endl;
            }
        }
        (void)frame_start;
    }
    if (!selftest_shot.empty()) ui::save_output_shot(*this, 0, selftest_shot);
    if (!selftest_shot.empty()) for (size_t o = 1; o < ws.outputs.size(); ++o) ui::save_output_shot(*this, o, selftest_shot + "." + std::to_string(o) + ".ppm");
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
