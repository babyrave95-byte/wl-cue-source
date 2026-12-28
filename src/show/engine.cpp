#include "show/engine.h"
#include "media/probe.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>

namespace show {

double Instance::elapsed(double now) const {
    if (state == RunState::PreWait) return 0;
    const double end = state == RunState::Paused ? paused_at : now;
    return std::max(0.0, end - action_start - paused_total);
}

double Instance::action_length() const {
    const Cue& c = *cue;
    switch (c.type) {
        case CueType::Audio:
        case CueType::Video: {
            double lap = 0;
            if (video) lap = video->lap_length();
            else if (audio_src) lap = audio_src->lap_length();
            else if (c.out > c.in) lap = c.out - c.in;
            if (lap <= 0 || c.loops == 0) return -1;
            return lap * c.loops;
        }
        case CueType::Image:
        case CueType::Ndi:
        case CueType::Text: return c.duration > 0 ? c.duration : -1;
        case CueType::Fade: return c.fade_time;
        case CueType::Stop: return c.fade_time;
        case CueType::Wait: return c.wait_time;
        default: return -1;
    }
}

Engine::Engine(Workspace& ws, audio::Mixer& mixer) : ws_(ws), mixer_(mixer) {}

Engine::~Engine() {
    for (auto& i : running_) finish(i, false);
    running_.clear();
    for (auto& [id, p] : prepared_)
        while (!p->done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

double Engine::now() const { return mixer_.now(); }

void Engine::report(const std::string& error) {
    std::cerr << "WL Cue: " << error << "\n";
    last_error = error;
    last_error_time = now();
}

CuePtr Engine::next_in_list(const CuePtr& c) const {
    auto* list = const_cast<Workspace&>(ws_).list_of(c->id);
    if (!list) return nullptr;
    for (size_t i = 0; i + 1 < list->size(); ++i) if ((*list)[i]->id == c->id) return (*list)[i + 1];
    return nullptr;
}

void Engine::set_playhead(uint32_t id) {
    playhead = id;
    prepare_around_playhead();
}

void Engine::move_playhead(int delta) {
    CuePtr c = ws_.find(playhead);
    auto* list = c ? ws_.list_of(c->id) : &ws_.cues;
    if (!list || list->empty()) return;
    int at = c ? ws_.index_in_list(c->id) : (delta > 0 ? -1 : int(list->size()));
    at = std::clamp(at + delta, 0, int(list->size()) - 1);
    set_playhead((*list)[size_t(at)]->id);
}

void Engine::go() {
    const double t = now();
    if (t - last_go_ < min_go_interval) return;
    last_go_ = t;
    // Slutet av listan: GO gör ingenting (börjar aldrig om från början av misstag).
    CuePtr c = ws_.find(playhead);
    if (!c) return;
    if (!second_trigger(c)) trigger(c, nullptr, 0);
    // Spelhuvudet hoppar förbi cuer som startar av sig själva.
    CuePtr last = c;
    while (last->cont != Continue::None) {
        CuePtr n = next_in_list(last);
        if (!n) break;
        last = n;
    }
    CuePtr next = next_in_list(last);
    set_playhead(next ? next->id : 0);
}

void Engine::start(const CuePtr& c) { if (c && !second_trigger(c)) trigger(c, nullptr, 0); }

InstancePtr Engine::by_serial(uint64_t serial) const {
    for (const auto& r : running_) if (r->serial == serial && r->state != RunState::Done) return r;
    return nullptr;
}

bool Engine::second_trigger(const CuePtr& c) {
    if (!c->armed || c->second == SecondTrigger::StartAgain || !is_running(c->id)) return false;
    if (c->second == SecondTrigger::Stop) { stop_cue(c->id); return true; }
    // En cue som redan är på väg ut räknas inte som spelande: då är det en ny start.
    if (std::none_of(running_.begin(), running_.end(), [&](const InstancePtr& r) {
            return r->cue->id == c->id && r->state != RunState::Done && !r->leaving_to && r->stop_fade <= 0; })) return false;
    switch (c->second) {
        case SecondTrigger::StopNow: stop(c, 0); return true;
        case SecondTrigger::Restart: stop(c, 0); return false;
        default: return true;
    }
}

void Engine::release(const CuePtr& c) {
    if (!c->second_on_release || !is_running(c->id)) return;
    if (c->second == SecondTrigger::Stop) {
        // Tonar cuen redan ut ska släppet inte klippa den.
        for (auto& r : running_) if (r->cue->id == c->id) stop_instance(r, ws_.settings.panic_fade);
    } else if (c->second == SecondTrigger::StopNow) stop(c, 0);
}

void Engine::trigger(const CuePtr& c, const Instance* parent, uint64_t together) {
    const uint64_t parent_group = parent ? parent->serial : 0;
    if (!c->armed) {
        // Avstängd: hoppa över handlingen men fortsätt kedjan.
        if (c->cont != Continue::None && parent_group == 0)
            if (CuePtr n = next_in_list(c)) schedule(n, now() + c->post_wait, c->post_wait <= 0 ? together : 0);
        return;
    }
    auto i = std::make_shared<Instance>();
    i->serial = serial_++;
    i->cue = c;
    i->triggered = now();
    i->parent_group = parent_group;
    i->root = parent ? parent->root : i->serial;
    i->together = together && c->pre_wait <= 0 ? together : i->serial;
    i->level_db = c->level_db;
    i->opacity = c->opacity;
    i->seen_level = c->level_db;
    i->seen_opacity = c->opacity;
    running_.push_back(i);
    if (c->pre_wait <= 0) begin_action(i);
}

// Öppnar det cuen behöver. Kan ta tid, så inför GO görs det i en egen tråd.
static void load(const Cue& c, Prepared& p) {
    if (c.type == CueType::Ndi) {
        auto n = std::make_shared<io::NdiSource>();
        if (n->open(c.ndi_source, c.ndi_premultiplied, p.error)) p.ndi = n;
        p.done = true;
        return;
    }
    const media::MediaInfo info = media::probe(c.file);
    if (!info.error.empty()) p.error = info.error;
    if (p.error.empty() && (c.type == CueType::Video || c.type == CueType::Image)) {
        auto v = std::make_shared<media::VideoSource>();
        if (v->open(c.file, p.error)) {
            v->set_range(c.in, c.out, c.type == CueType::Image ? 1 : c.loops);
            v->prepare();
            p.video = v;
        }
    }
    if (p.error.empty() && has_audio(c.type) && info.audio_tracks > 0) {
        auto a = std::make_shared<media::AudioSource>();
        std::string err;
        if (a->open(c.file, c.audio_track, err)) {
            // Videons längd styr loopen, så att bild och ljud varvar samtidigt.
            const double out = c.out > c.in ? c.out : (p.video ? c.in + p.video->lap_length() : 0);
            a->set_range(c.in, out, c.loops);
            a->prepare();
            p.audio = a;
        } else if (c.type == CueType::Audio) {
            p.error = err;
        }
    }
    p.done = true;
}

std::shared_ptr<Prepared> Engine::take_prepared(const Cue& c) {
    auto it = prepared_.find(c.id);
    if (it != prepared_.end()) {
        auto p = it->second;
        prepared_.erase(it);
        while (!p->done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (p->matches(c)) return p;
    }
    // Inte förberedd: öppna nu.
    auto p = std::make_shared<Prepared>(c);
    load(c, *p);
    return p;
}

void Engine::prepare_around_playhead() {
    // Förbered spelhuvudets cue och nästa, inklusive innehållet i grupper.
    std::vector<CuePtr> wanted;
    std::function<void(const CuePtr&)> add = [&](const CuePtr& c) {
        if (c->type == CueType::Group) { for (auto& ch : c->children) add(ch); return; }
        if ((c->type == CueType::Video || c->type == CueType::Audio || c->type == CueType::Image) && !c->file.empty() && c->armed)
            wanted.push_back(c);
        if (c->type == CueType::Ndi && !c->ndi_source.empty() && c->armed) wanted.push_back(c);
    };
    CuePtr c = ws_.find(playhead);
    for (int n = 0; c && n < 2; ++n, c = next_in_list(c)) add(c);
    if (wanted.size() > 6) wanted.resize(6); // minnet: varje förberedd video håller några bilder
    for (auto it = prepared_.begin(); it != prepared_.end();) {
        const bool keep = std::any_of(wanted.begin(), wanted.end(), [&](const CuePtr& w) {
            return w->id == it->first && it->second->matches(*w);
        });
        if (keep || !it->second->done) ++it;
        else it = prepared_.erase(it);
    }
    for (const auto& w : wanted) {
        if (prepared_.count(w->id)) continue;
        auto p = std::make_shared<Prepared>(*w);
        prepared_[w->id] = p;
        std::thread([p, copy = *w] { load(copy, *p); }).detach();
    }
}

void Engine::rebind() {
    for (auto& r : running_)
        if (const CuePtr c = ws_.find(r->cue->id); c && c->type == r->cue->type) r->cue = c;
}

void Engine::forget_prepared() {
    for (auto it = prepared_.begin(); it != prepared_.end();) {
        if (it->second->done) it = prepared_.erase(it);
        else ++it;
    }
    prepare_around_playhead();
}

void Engine::schedule(const CuePtr& c, double at, uint64_t together) { scheduled_.push_back({at, c, together}); }

double Engine::crossfade_x(const Instance& i, double t) const {
    return i.crossfade > 0 ? std::clamp(i.elapsed(t) / i.crossfade, 0.0, 1.0) : 1.0;
}

// Ljudet i en cue som ersätts. Ersätts även den nya, tonar den gamla ut med båda.
double Engine::leave_gain(const Instance& i, double t) const {
    double gain = 1.0;
    uint64_t to = i.leaving_to;
    for (int n = 0; to && n < 32; ++n) {
        const auto next = by_serial(to);
        if (!next) break;
        gain *= std::cos(crossfade_x(*next, t) * 1.5707963267948966);
        to = next->leaving_to;
    }
    return gain;
}

// Bestämmer cuens plats i lagret, och vad som tonar ut för den.
void Engine::replace_others(const InstancePtr& i) {
    const Cue& c = *i->cue;
    i->order = c.join == Join::Below ? --bottom_ : ++top_;
    if (c.join == Join::Above || c.join == Join::Below || (c.join == Join::Default && !ws_.settings.crossfade)) return;
    const bool picture = is_visual(c.type);
    bool any = false;
    for (auto& r : running_) {
        if (r == i || r->leaving_to || r->state == RunState::PreWait || r->state == RunState::Done) continue;
        const Cue& o = *r->cue;
        if (picture ? !is_visual(o.type) || o.output != c.output || o.layer != c.layer : o.type != CueType::Audio) continue;
        if (r->together == i->together) continue;
        const bool same_group = r->root == i->root;
        if (same_group && c.join == Join::Default) continue;      // en grupp är byggd för att spela tillsammans
        any = true;
        r->leaving_to = i->serial;
        r->follow_fired = true;
        if (!same_group)
            for (auto g = by_serial(r->parent_group); g; g = by_serial(g->parent_group)) g->replaced = true;
    }
    // Noll sekunder är ett klipp, men den gamla bilden ligger kvar tills den nya hunnit fram till grafikkortet.
    if (any) i->crossfade = std::max(0.04, c.crossfade_time > 0 ? c.crossfade_time : ws_.settings.crossfade_time);
}

void Engine::stop_others(const InstancePtr& i) {
    const Cue& c = *i->cue;
    if (c.stop_others == Others::None) return;
    const auto* list = ws_.list_of(c.id);
    for (size_t k = 0; k < running_.size(); ++k) {
        const InstancePtr r = running_[k];
        if (r == i || r->leaving_to || r->root == i->root || r->together == i->together) continue;
        if (c.stop_others == Others::List && ws_.list_of(r->cue->id) != list) continue;
        stop_instance(r, c.stop_others_time);
    }
}

void Engine::update_ducking(double t) {
    const double dt = std::clamp(t - last_update_, 0.0, 1.0);
    last_update_ = t;
    for (auto& r : running_) {
        double want = 0;
        for (const auto& d : running_) {
            const Cue& c = *d->cue;
            if (!c.duck || d->root == r->root || d->state != RunState::Running || d->stop_fade > 0 || d->leaving_to) continue;
            if (std::abs(c.duck_db) > std::abs(want)) want = c.duck_db;
            r->duck_rate = std::abs(c.duck_db) / std::max(0.01, c.duck_time);
        }
        const double step = r->duck_rate * dt;
        r->duck_db += std::clamp(want - r->duck_db, -step, step);
    }
}

void Engine::begin_action(const InstancePtr& i) {
    const Cue& c = *i->cue;
    i->state = RunState::Running;
    i->action_start = now();
    switch (c.type) {
        case CueType::Audio:
        case CueType::Video:
        case CueType::Image: {
            if (c.file.empty()) { report("Cue " + c.number + " has no file"); i->state = RunState::Done; return; }
            auto p = take_prepared(c);
            if (!p->error.empty()) { report(media::utf8_filename(c.file) + ": " + p->error); i->state = RunState::Done; return; }
            i->video = p->video;
            i->audio_src = p->audio;
            if (c.type == CueType::Audio && !i->audio_src) { report("Cue " + c.number + ": no audio in the file"); i->state = RunState::Done; return; }
            replace_others(i);
            const int64_t start = mixer_.start_point();
            i->action_start = mixer_.sample_to_sec(start);
            if (i->audio_src) {
                auto v = std::make_shared<audio::Voice>();
                v->source = i->audio_src;
                v->start_sample = start;
                v->pan = float(c.pan);
                v->gain = c.fade_in > 0 || i->crossfade > 0 ? 0.0f : float(db_to_gain(c.level_db));
                i->voice = v;
                mixer_.add(v);
            }
            i->picture_changed = true;
            break;
        }
        case CueType::Ndi: {
            if (c.ndi_source.empty()) { report("Cue " + c.number + " has no NDI source"); i->state = RunState::Done; return; }
            auto p = take_prepared(c);
            if (!p->error.empty()) { report("Cue " + c.number + ": " + p->error); i->state = RunState::Done; return; }
            i->ndi = p->ndi;
            replace_others(i);
            auto v = std::make_shared<audio::Voice>();
            v->source = i->ndi;
            v->start_sample = mixer_.start_point();
            v->pan = float(c.pan);
            v->gain = c.fade_in > 0 || i->crossfade > 0 ? 0.0f : float(db_to_gain(c.level_db));
            i->voice = v;
            mixer_.add(v);
            break;
        }
        case CueType::Text:
            replace_others(i);
            i->picture_changed = true;
            break;
        case CueType::Fade: {
            const CuePtr target = ws_.find(c.target);
            if (!target) { report("Fade cue " + c.number + " has no target"); break; }
            // Alla spelande instanser av målet, och om målet är en grupp även det gruppen startat.
            std::vector<uint64_t> groups;
            for (auto& r : running_) if (r->cue->id == target->id && r->state != RunState::Done) groups.push_back(r->serial);
            for (size_t k = 0; k < groups.size(); ++k)
                for (auto& r : running_) if (r->parent_group == groups[k] && r->state != RunState::Done) groups.push_back(r->serial);
            for (auto& r : running_)
                if (std::find(groups.begin(), groups.end(), r->serial) != groups.end() && r.get() != i.get())
                    i->fades.push_back({r->serial, r->level_db, r->opacity});
            break;
        }
        case CueType::Stop: {
            if (c.stop_mode == StopMode::All) {
                for (auto& r : running_) if (r.get() != i.get()) stop_instance(r, c.fade_time);
            } else if (CuePtr target = ws_.find(c.target)) {
                stop(target, c.fade_time);
            } else {
                report("Stop cue " + c.number + " has no target");
            }
            break;
        }
        case CueType::Group:
            for (const auto& ch : c.children) trigger(ch, i.get(), i->together);
            break;
        case CueType::Wait:
        case CueType::Memo:
            break;
    }
    stop_others(i);
    if (c.cont == Continue::AutoContinue && i->parent_group == 0)
        if (CuePtr n = next_in_list(i->cue)) schedule(n, i->action_start + c.post_wait, c.post_wait <= 0 ? i->together : 0);
}

void Engine::finish(const InstancePtr& i, bool natural) {
    if (i->state == RunState::Done && !i->voice && !i->video && !i->ndi) return;
    const bool was_done = i->state == RunState::Done;
    i->state = RunState::Done;
    if (i->voice) { i->voice->stopped = true; i->voice.reset(); }
    i->video.reset();          // stängs i en egen tråd (media/cleanup.h)
    i->audio_src.reset();
    if (i->ndi) { i->ndi->stop(); i->ndi.reset(); }
    if (natural && !was_done) continue_after(i);
}

void Engine::continue_after(const InstancePtr& i) {
    if (i->follow_fired || i->parent_group != 0) return;
    i->follow_fired = true;
    if (i->cue->cont == Continue::AutoFollow)
        if (CuePtr n = next_in_list(i->cue)) schedule(n, now() + i->cue->post_wait, 0);
}

void Engine::stop_instance(const InstancePtr& i, double fade) {
    if (i->state == RunState::Done) return;
    // Det som en grupp har startat stoppas med den.
    for (auto& r : running_) if (r->parent_group == i->serial) stop_instance(r, fade);
    if (fade > 0 && i->state != RunState::PreWait && (i->voice || is_visual(i->cue->type))) {
        if (i->stop_fade > 0) return; // tonar redan ut
        i->stop_fade = fade;
        i->stop_fade_start = now();
        i->stop_from_db = gain_to_db(i->out_gain);
        i->stop_from_opacity = i->out_opacity;
        if (i->state == RunState::Paused) toggle_pause(i);
        return;
    }
    i->follow_fired = true;
    finish(i, false);
}

void Engine::stop(const CuePtr& c, double fade) {
    for (auto& r : running_) if (r->cue->id == c->id) stop_instance(r, fade);
}

bool Engine::stop_cue(uint32_t id) {
    bool found = false;
    const double fade = ws_.settings.panic_fade;
    for (size_t k = 0; k < running_.size(); ++k) {
        const InstancePtr r = running_[k];
        if (r->cue->id != id || r->state == RunState::Done) continue;
        found = true;
        // En grupp tonar inte själv, så det är innehållet som visar om det är andra gången.
        bool fading = r->stop_fade > 0;
        for (const auto& ch : running_) fading = fading || (ch->root == r->serial && ch->stop_fade > 0);
        stop_instance(r, fading ? 0 : fade);
    }
    return found;
}

void Engine::stop_all(double fade) {
    scheduled_.clear();
    for (auto& r : running_) {
        // Andra trycket på Stoppa allt medan allt tonar ut: stoppa direkt.
        if (r->stop_fade > 0 && fade > 0) { r->follow_fired = true; finish(r, false); }
        else stop_instance(r, fade);
    }
    paused_all_ = false;
}

void Engine::toggle_pause(const InstancePtr& i) {
    const double t = now();
    if (i->state == RunState::Running) {
        i->state = RunState::Paused;
        i->paused_at = t;
        if (i->voice) i->voice->paused = true;
    } else if (i->state == RunState::Paused) {
        i->paused_total += t - i->paused_at;
        i->state = RunState::Running;
        if (i->voice) i->voice->paused = false;
    }
}

void Engine::pause_all() {
    for (auto& r : running_) if (r->state == RunState::Running) toggle_pause(r);
    paused_all_ = true;
}

void Engine::resume_all() {
    for (auto& r : running_) if (r->state == RunState::Paused) toggle_pause(r);
    paused_all_ = false;
}

bool Engine::is_running(uint32_t id) const {
    for (const auto& r : running_) if (r->cue->id == id && r->state != RunState::Done) return true;
    return false;
}

double Engine::progress(uint32_t id) const {
    const double t = now();
    for (auto it = running_.rbegin(); it != running_.rend(); ++it) {
        const auto& r = *it;
        if (r->cue->id != id || r->state == RunState::Done) continue;
        if (r->state == RunState::PreWait) return 0;
        const double len = r->action_length();
        if (len <= 0) return -2; // spelar, okänd längd
        return std::clamp(r->elapsed(t) / len, 0.0, 1.0);
    }
    return -1;
}

void Engine::apply_levels(const InstancePtr& i, double t) {
    const Cue& c = *i->cue;
    if (c.level_db != i->seen_level) i->level_db = i->seen_level = c.level_db;
    if (c.opacity != i->seen_opacity) i->opacity = i->seen_opacity = c.opacity;
    if (i->voice) i->voice->pan = float(c.pan);
    double mult = 1.0;
    if (c.fade_in > 0 && i->state != RunState::PreWait && i->crossfade <= 0) mult = apply_curve(Curve::SCurve, i->elapsed(t) / c.fade_in);
    double db = i->level_db, op = i->opacity;
    if (i->stop_fade > 0) {
        const double x = apply_curve(Curve::SCurve, (t - i->stop_fade_start) / i->stop_fade);
        db = i->stop_from_db + (-60.0 - i->stop_from_db) * x;
        op = i->stop_from_opacity * (1.0 - x);
        mult = 1.0;
    }
    double cross = 1.0;                  // jämn ljudstyrka genom övergången
    if (i->crossfade > 0) {
        const double x = crossfade_x(*i, t);
        i->mix = apply_curve(Curve::SCurve, x);
        if (i->stop_fade <= 0) cross = std::sin(x * 1.5707963267948966);
    }
    if (i->stop_fade <= 0) cross *= leave_gain(*i, t) * std::pow(10.0, i->duck_db / 20.0);
    i->out_gain = db_to_gain(db) * mult * cross;
    i->out_opacity = std::clamp(op * mult, 0.0, 1.0);
    if (i->voice) i->voice->gain = float(i->out_gain);
}

void Engine::update() {
    const double t = now();
    mixer_.master_gain = float(db_to_gain(ws_.settings.master_db));
    // Schemalagda fortsättningar
    for (size_t k = 0; k < scheduled_.size();) {
        if (scheduled_[k].at <= t) {
            CuePtr c = scheduled_[k].cue;
            const uint64_t together = scheduled_[k].together;
            scheduled_.erase(scheduled_.begin() + ptrdiff_t(k));
            if (!second_trigger(c)) trigger(c, nullptr, together);
        } else {
            ++k;
        }
    }
    update_ducking(t);
    for (size_t k = 0; k < running_.size(); ++k) {
        InstancePtr i = running_[k];
        const Cue& c = *i->cue;
        if (i->state == RunState::PreWait) {
            if (t - i->triggered >= c.pre_wait) begin_action(i);
            else continue;
        }
        if (i->state == RunState::Done) continue;
        apply_levels(i, t);
        if (i->stop_fade > 0 && t - i->stop_fade_start >= i->stop_fade) { i->follow_fired = true; finish(i, false); continue; }
        if (i->leaving_to) {
            const auto next = by_serial(i->leaving_to);
            if (!next || crossfade_x(*next, t) >= 1) { finish(i, false); continue; }
        }
        if (i->state == RunState::Paused) continue;
        const bool stay = i->leaving_to != 0;  // tar filmen slut mitt i övergången står sista bilden kvar tills den är över
        const double e = i->elapsed(t);
        switch (c.type) {
            case CueType::Fade: {
                const double x = c.fade_time > 0 ? apply_curve(c.curve, e / c.fade_time) : 1.0;
                for (const auto& f : i->fades) {
                    for (auto& r : running_) {
                        if (r->serial != f.serial || r->state == RunState::Done) continue;
                        if (c.fade_level) r->level_db = f.from_db + (c.target_level_db - f.from_db) * x;
                        if (c.fade_opacity) r->opacity = f.from_opacity + (c.target_opacity - f.from_opacity) * x;
                    }
                }
                if (e >= c.fade_time) {
                    if (c.stop_when_done)
                        for (const auto& f : i->fades)
                            for (auto& r : running_) if (r->serial == f.serial) stop_instance(r, 0);
                    finish(i, true);
                }
                break;
            }
            case CueType::Stop:
            case CueType::Memo:
                if (e >= c.fade_time || c.type == CueType::Memo) finish(i, true);
                break;
            case CueType::Wait:
                if (e >= c.wait_time) finish(i, true);
                break;
            case CueType::Audio:
                if (!stay && (!i->voice || i->voice->done)) finish(i, true);
                break;
            case CueType::Video: {
                if (i->video) {
                    if (auto f = i->video->frame_at(e)) i->pending_frame = std::move(f);
                    const bool audio_done = !i->voice || i->voice->done;
                    if (!i->media_ended && i->video->finished(e) && audio_done && !stay) {
                        i->media_ended = true;
                        if (c.hold_last_frame) continue_after(i); // bilden står kvar, men kedjan går vidare
                        else finish(i, true);
                    }
                } else {
                    finish(i, true);
                }
                break;
            }
            case CueType::Image:
                if (i->video) if (auto f = i->video->frame_at(e)) i->pending_frame = std::move(f);
                if (!stay && c.duration > 0 && e >= c.duration) finish(i, true);
                break;
            case CueType::Ndi:
                if (i->ndi) if (auto f = i->ndi->frame()) i->pending_frame = std::move(f);
                if (!stay && c.duration > 0 && e >= c.duration) finish(i, true);
                break;
            case CueType::Text:
                if (!stay && c.duration > 0 && e >= c.duration) finish(i, true);
                break;
            case CueType::Group: {
                bool any = false;
                for (auto& r : running_) if (r->parent_group == i->serial && r->state != RunState::Done) any = true;
                if (!any && e > 0) finish(i, !i->replaced);
                break;
            }
        }
    }
    // Rensa färdiga instanser. Bilden släpps av renderaren när instansen försvinner.
    running_.erase(std::remove_if(running_.begin(), running_.end(), [](const InstancePtr& i) { return i->state == RunState::Done; }), running_.end());
    mixer_.remove_finished();
}

}
