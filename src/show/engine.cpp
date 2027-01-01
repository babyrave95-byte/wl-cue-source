#include "show/engine.h"
#include "media/probe.h"
#include "show/slideshow.h"
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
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
        case CueType::Text: return c.duration > 0 ? c.duration : still > 0 ? still : -1;
        case CueType::Fade: return c.fade_time;
        case CueType::Stop: return c.fade_time;
        case CueType::Wait: return c.wait_for_target ? -1 : c.wait_time;
        default: return -1;
    }
}

static CuePtr first_armed(const Cue& group) {
    for (const auto& c : group.children) if (c->armed) return c;
    return nullptr;
}

static bool enters(const Cue& c) { return c.type == CueType::Group && c.group_mode == GroupMode::FirstEnter; }
static bool is_media(const Cue& c) { return is_visual(c.type) || has_audio(c.type); }

Engine::Engine(Workspace& ws, audio::Mixer& mixer) : ws_(ws), mixer_(mixer) {}

Engine::~Engine() {
    for (auto& i : running_) finish(i, false);
    running_.clear();
    for (auto& j : jumps_)
        while (!j.media->done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    for (auto& [id, p] : prepared_)
        while (!p->done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

double Engine::now() const { return clock_ ? clock_() : mixer_.now(); }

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

CuePtr Engine::past(const CuePtr& c) const {
    for (CuePtr at = c; at && at->type != CueType::List; at = ws_.parent_of(at->id)) if (CuePtr n = next_in_list(at)) return n;
    return nullptr;
}

CuePtr Engine::after(const CuePtr& c) const {
    // Spelhuvudet hoppar förbi cuer som startar av sig själva.
    CuePtr last = c;
    for (;;) {
        if (last->armed && enters(*last)) if (const CuePtr first = first_armed(*last)) { last = first; if (enters(*last)) continue; }
        if (last->cont == Continue::None) break;
        const CuePtr n = next_in_list(last);
        if (!n) break;
        last = n;
    }
    return past(last);
}

void Engine::show_list(uint32_t id) {
    if (id == ws_.list()->id) return;
    if (following()) { if (remote) remote({"list", {id}}); return; }
    playheads_[ws_.list()->id] = playhead;
    const uint32_t to = standby_of(id);
    ws_.current = id;
    playhead = to;
    prepare_around_playhead();
}

uint32_t Engine::standby_of(uint32_t id) const {
    if (id == ws_.list()->id) return playhead;
    const CuePtr l = ws_.find(id);
    if (!l || l->type != CueType::List || l->children.empty()) return 0;
    const auto it = playheads_.find(id);
    if (it != playheads_.end() && (it->second == 0 || ws_.home_of(it->second) == l)) return it->second;
    return l->children.front()->id;
}

void Engine::go(uint32_t id) {
    if (following()) { if (id == ws_.list()->id) go(); else if (remote) remote({"goList", {id}}); return; }
    if (id == ws_.list()->id) { go(); return; }
    const CuePtr c = ws_.find(standby_of(id));
    const double t = now();
    if (!c || t - last_go_ < min_go_interval) return;
    last_go_ = t;
    if (!second_trigger(c)) trigger(c, host_of(c).get(), {});
    const CuePtr next = after(c);
    playheads_[id] = next ? next->id : 0;
    prepare_around_playhead();
}

void Engine::forget_lists() {
    playheads_.clear();
    drawn_.clear();
    set_playhead(ws_.cues().empty() ? 0 : ws_.cues().front()->id);
}

bool Engine::list_playing(uint32_t id) const {
    const CuePtr l = ws_.find(id);
    return l && !playing(l, nullptr).empty();
}

void Engine::set_playhead(uint32_t id) {
    if (following()) { if (remote && id != playhead) remote({"standby", id ? std::vector<uint32_t>{id} : std::vector<uint32_t>{}}); return; }
    // En cue i en annan lista: visa den listan.
    if (id) if (const CuePtr home = ws_.home_of(id); home && home != ws_.list()) { playheads_[ws_.list()->id] = playhead; ws_.current = home->id; }
    playhead = id;
    prepare_around_playhead();
}

void Engine::move_playhead(int delta) {
    // Öppna grupper som stegas med GO räknas cue för cue. Andra grupper är ett steg.
    std::vector<uint32_t> steps;
    std::function<void(const std::vector<CuePtr>&)> walk = [&](const std::vector<CuePtr>& list) {
        for (const auto& c : list) {
            steps.push_back(c->id);
            if (enters(*c) && c->expanded) walk(c->children);
        }
    };
    walk(ws_.cues());
    if (steps.empty()) return;
    int at = delta > 0 ? -1 : int(steps.size());
    if (const CuePtr c = ws_.find(playhead)) {
        const auto it = std::find(steps.begin(), steps.end(), c->id);
        if (it == steps.end()) {
            // Inne i en annan grupp: stega där, och ut ur den vid kanten.
            const auto& list = *ws_.list_of(c->id);
            const int to = ws_.index_in_list(c->id) + delta;
            const CuePtr group = ws_.parent_of(c->id);
            CuePtr n = to >= 0 && to < int(list.size()) ? list[size_t(to)] : to < 0 ? group : past(group);
            if (n) set_playhead(n->id);
            return;
        }
        at = int(it - steps.begin());
    }
    set_playhead(steps[size_t(std::clamp(at + delta, 0, int(steps.size()) - 1))]);
}

void Engine::obey(const Order& o) {
    const CuePtr c = o.cues.empty() ? nullptr : ws_.find(o.cues[0]);
    const InstancePtr i = o.serial ? by_serial(o.serial) : nullptr;
    const double v = std::isfinite(o.value) ? std::clamp(o.value, -1e6, 1e6) : 0;
    if (o.what == "go") { last_go_ = -100; go(); }
    else if (o.what == "goList" && c) go(c->id);
    else if (o.what == "start") {
        std::vector<CuePtr> list;
        for (const uint32_t id : o.cues) if (const CuePtr q = ws_.find(id)) list.push_back(q);
        if (list.size() == 1) start(list[0]); else if (!list.empty()) start(list);
    }
    else if (o.what == "release" && c) release(c);
    else if (o.what == "stop" && c) stop(c, std::max(0.0, v));
    else if (o.what == "stopCue" && c) stop_cue(c->id);
    else if (o.what == "stopAll") stop_all(std::max(0.0, v));
    else if (o.what == "stopOne" && i) stop_instance(i, std::max(0.0, v));
    else if (o.what == "pauseAll") pause_all();
    else if (o.what == "resumeAll") resume_all();
    else if (o.what == "pause" && i) toggle_pause(i);
    else if (o.what == "seek" && i) seek(i, v);
    else if (o.what == "startFrom" && c) start_from(c, v);
    else if (o.what == "standby") set_playhead(c ? c->id : 0);
    else if (o.what == "list" && c) show_list(c->id);
}

void Engine::go() {
    if (following()) {
        const double t = mixer_.now();
        if (remote && t - last_go_ >= min_go_interval) { last_go_ = t; remote({"go"}); }
        return;
    }
    const double t = now();
    if (t - last_go_ < min_go_interval) return;
    last_go_ = t;
    // Slutet av listan: GO gör ingenting (börjar aldrig om från början av misstag).
    CuePtr c = ws_.find(playhead);
    if (!c) return;
    if (!second_trigger(c)) trigger(c, host_of(c).get(), {});
    const CuePtr next = after(c);
    set_playhead(next ? next->id : 0);
}

void Engine::start(const CuePtr& c) { if (following()) { if (remote && c) remote({"start", {c->id}}); return; } if (c && c->type != CueType::List && !second_trigger(c)) trigger(c, host_of(c).get(), {}); }

void Engine::start(const std::vector<CuePtr>& cues) {
    if (following()) { Order o{"start"}; for (const auto& c : cues) if (c) o.cues.push_back(c->id); if (remote && !o.cues.empty()) remote(o); return; }
    const uint64_t same = serial_++;
    for (const auto& c : cues) if (c && c->type != CueType::List && !second_trigger(c)) trigger(c, host_of(c).get(), {same, same});
}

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
    if (following()) { if (remote) remote({"release", {c->id}}); return; }
    if (c->second == SecondTrigger::Stop) {
        // Tonar cuen redan ut ska släppet inte klippa den.
        for (auto& r : running_) if (r->cue->id == c->id) stop_instance(r, ws_.settings.panic_fade);
    } else if (c->second == SecondTrigger::StopNow) stop(c, 0);
}

bool Engine::holds(const Instance& group, const Instance& i) const {
    for (auto g = by_serial(i.parent_group); g; g = by_serial(g->parent_group)) if (g->serial == group.serial) return true;
    return false;
}

std::vector<InstancePtr> Engine::playing(const CuePtr& target, const Instance* except) const {
    std::set<uint32_t> ids;
    std::function<void(const Cue&)> collect = [&](const Cue& c) { ids.insert(c.id); for (const auto& ch : c.children) collect(*ch); };
    collect(*target);
    std::vector<InstancePtr> out;
    for (const auto& r : running_)
        if (r->state != RunState::Done && ids.count(r->cue->id) && !(except && (r.get() == except || holds(*r, *except)))) out.push_back(r);
    return out;
}

void Engine::forget_scheduled(const CuePtr& target) {
    scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(), [&](const Scheduled& s) { return ws_.inside(s.cue->id, target->id); }), scheduled_.end());
}

double Engine::remaining(const Instance& i, double t) const {
    if (i.state == RunState::Done) return 0;
    if (i.state == RunState::PreWait) return -1;
    const Cue& c = *i.cue;
    if (c.type != CueType::Group) {
        const double len = i.action_length();
        return len < 0 ? -1 : std::max(0.0, len - i.elapsed(t));
    }
    // Kommer det mer i gruppen går tiden inte att veta.
    if (c.runs_itself() && next_in_playlist(i)) return -1;
    if (enters(c)) {
        const CuePtr last = ws_.find(i.last_child);
        for (CuePtr n = last ? next_in_list(last) : nullptr; n; n = next_in_list(n)) if (n->armed) return -1;
    }
    double most = -1;
    for (const auto& s : scheduled_) if (s.parent == i.serial) return -1;
    for (const auto& r : running_) {
        if (r->parent_group != i.serial || r->state == RunState::Done || r->leaving_to) continue;
        const double left = remaining(*r, t);
        if (left < 0 || (r->chains && r->cue->cont != Continue::None && !r->follow_fired && next_in_list(r->cue))) return -1;
        most = std::max(most, left);
    }
    return most;
}

InstancePtr Engine::host_of(const CuePtr& c) {
    const CuePtr group = ws_.parent_of(c->id);
    if (!c->armed || !group || !enters(*group)) return nullptr;
    for (auto it = running_.rbegin(); it != running_.rend(); ++it) if ((*it)->cue->id == group->id && (*it)->state != RunState::Done) return *it;
    // Gruppen hann ta slut innan nästa GO: den fortsätter där den var.
    const InstancePtr up = host_of(group);
    auto i = std::make_shared<Instance>();
    i->serial = i->root = i->together = i->chain = serial_++;
    i->cue = group;
    i->state = RunState::Running;
    i->triggered = i->action_start = now();
    i->parent_group = up ? up->serial : 0;
    running_.push_back(i);
    return i;
}

InstancePtr Engine::trigger(const CuePtr& c, Instance* parent, const Start& how) {
    const uint64_t parent_group = parent ? parent->serial : 0, together = how.together;
    const bool chains = !parent || (parent->cue->group_mode != GroupMode::Together && !parent->cue->runs_itself());
    if (!c->armed) {
        // Avstängd: hoppa över handlingen men fortsätt kedjan.
        if (c->cont != Continue::None && chains)
            if (CuePtr n = next_in_list(c)) schedule(n, now() + std::max(0.0, c->post_wait), {c->post_wait <= 0 ? together : 0, how.chain}, parent_group);
        return nullptr;
    }
    auto i = std::make_shared<Instance>();
    i->serial = serial_++;
    i->cue = c;
    i->triggered = now();
    i->parent_group = parent_group;
    i->root = parent && !chains ? parent->root : i->serial;
    i->chains = chains;
    i->chain = how.chain ? how.chain : parent && !chains ? parent->chain : i->serial;
    i->overlap = how.overlap;
    i->follows = how.follows;
    if (parent && parent->cue->runs_itself()) i->still = std::max(0.1, parent->cue->playlist_still);
    if (parent) parent->last_child = c->id;
    if (parent && parent->cue->group_mode == GroupMode::Slideshow) {
        i->slideshow = true;
        i->slide = how.beside ? how.beside : i->serial;
        i->slot = how.beside ? 1 : 0;
        i->slide_zoom = parent->cue->slide_zoom;
        i->slide_fit = parent->cue->slide_fit;
    }
    i->together = together && c->pre_wait <= 0 ? together : i->serial;
    i->live = i->seen = Values::of(*c);
    running_.push_back(i);
    prepare_ = true;
    if (c->pre_wait <= 0) begin_action(i);
    return i;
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
            v->prepare(p.from);
            p.video = v;
        }
    }
    if (p.error.empty() && has_audio(c.type) && p.sound && info.audio_tracks > 0) {
        auto a = std::make_shared<media::AudioSource>();
        std::string err;
        if (a->open(c.file, c.audio_track, err)) {
            // Videons längd styr loopen, så att bild och ljud varvar samtidigt.
            const double out = c.out > c.in ? c.out : (p.video ? c.in + p.video->lap_length() : 0);
            a->set_range(c.in, out, c.loops);
            a->prepare(p.from);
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

std::vector<media::FramePtr> Engine::coming_stills() const {
    std::vector<media::FramePtr> out;
    auto add = [&](const std::shared_ptr<media::VideoSource>& v) { if (v && v->is_still() && v->poster()) out.push_back(v->poster()); };
    for (const auto& r : running_) if (r->state == RunState::PreWait) add(r->video);
    for (const auto& [id, p] : prepared_) if (p->done) add(p->video);
    return out;
}

void Engine::prepare_around_playhead() {
    // Förbered det som startar av sig självt, sedan spelhuvudets cue och nästa, inklusive innehållet i grupper.
    prepare_ = false;
    std::vector<CuePtr> wanted;
    std::function<void(const CuePtr&)> add = [&](const CuePtr& c) {
        if (std::find(wanted.begin(), wanted.end(), c) != wanted.end()) return;
        if (c->type == CueType::Group) {
            if (c->group_mode == GroupMode::Slideshow) {
                learn_shapes(*c);
                if (!c->slide_random) dealt_.erase(c->id);
                else if (!dealt_.count(c->id)) dealt_[c->id] = shuffled(*c, {});
                for (const auto& ch : next_slide(*c, 0, c->slide_random ? dealt_[c->id] : std::vector<uint32_t>())) add(ch);
                return;
            }
            const bool all = c->group_mode == GroupMode::Together || c->group_mode == GroupMode::Random;
            int n = 0;
            for (auto& ch : c->children) if (ch->armed && (all || n++ < 2)) add(ch);
            return;
        }
        if ((c->type == CueType::Video || c->type == CueType::Audio || c->type == CueType::Image) && !c->file.empty() && c->armed)
            wanted.push_back(c);
        if (c->type == CueType::Ndi && !c->ndi_source.empty() && c->armed) wanted.push_back(c);
    };
    for (const auto& r : running_) {
        if (r->state == RunState::Done) continue;
        if (r->state == RunState::PreWait) add(r->cue);
        else if (r->cue->type == CueType::Group && r->cue->group_mode == GroupMode::Slideshow) { for (const auto& n : next_slide(*r->cue, r->last_child, r->deck)) add(n); }
        else if (r->cue->type == CueType::Group && r->cue->group_mode == GroupMode::Playlist) { if (const CuePtr n = next_in_playlist(*r)) add(n); }
        else if (r->chains && !r->follow_fired && r->cue->cont == Continue::AutoFollow) { if (const CuePtr n = next_in_list(r->cue)) add(n); }
    }
    for (const auto& s : scheduled_) add(s.cue);
    CuePtr c = ws_.find(playhead);
    for (int n = 0; c && n < 2; ++n, c = next_in_list(c)) add(c);
    // Standby i de andra listorna, så att GO där (från Companion) och ett byte av lista också startar direkt.
    for (const auto& l : ws_.lists) if (l != ws_.list()) if (const CuePtr s = ws_.find(standby_of(l->id))) add(s);
    if (following()) wanted.erase(std::remove_if(wanted.begin(), wanted.end(), [&](const CuePtr& w) { return w->type == CueType::Audio || !mine_(*w); }), wanted.end());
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
        if (!held_file_.empty() && same_file(w->file, held_file_) && now() < held_until_) continue;
        auto p = std::make_shared<Prepared>(*w);
        p->sound = !following();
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

void Engine::schedule(const CuePtr& c, double at, const Start& how, uint64_t parent) { scheduled_.push_back({at, c, how, parent}); }

double Engine::crossfade_x(const Instance& i, double t) const {
    return i.crossfade > 0 ? std::clamp((i.elapsed(t) - i.began) / i.crossfade, 0.0, 1.0) : 1.0;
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
    if (i->slot) {
        // Bredvid en annan bild i ett bildspel: samma plats i lagret och samma övergång som den.
        if (const auto first = by_serial(i->slide)) { i->order = first->order; i->crossfade = first->crossfade; }
        else i->order = ++top_;
        return;
    }
    if (i->follows) {
        // Nästa i en spellista tar bara över efter den förra. Annat som spelar rörs inte.
        const auto prev = by_serial(i->follows);
        i->order = prev && prev->order ? prev->order : ++top_;
        if (!prev || prev->leaving_to) return;
        i->crossfade = std::max(0.04, i->overlap);
        for (size_t k = 0; k < running_.size(); ++k) {
            const InstancePtr r = running_[k];
            if (r != prev && (!prev->slide || r->slide != prev->slide || r->leaving_to || r->state == RunState::Done)) continue;
            const Cue& o = *r->cue;
            const bool same = is_visual(c.type) ? is_visual(o.type) && o.output == c.output && o.layer == c.layer : o.type == CueType::Audio;
            if (same) r->leaving_to = i->serial;
            else stop_instance(r, i->crossfade);
        }
        return;
    }
    i->order = c.join == Join::Below ? --bottom_ : ++top_;
    if (c.join == Join::Above || c.join == Join::Below || (c.join == Join::Default && !ws_.settings.crossfade)) return;
    const bool picture = is_visual(c.type);
    const CuePtr home = ws_.home_of(c.id);
    bool any = false;
    for (auto& r : running_) {
        if (r == i || r->leaving_to || r->state == RunState::PreWait || r->state == RunState::Done) continue;
        const Cue& o = *r->cue;
        if (picture ? !is_visual(o.type) || o.output != c.output || o.layer != c.layer : o.type != CueType::Audio) continue;
        if (r->together == i->together) continue;
        // Listorna spelar oberoende av varandra, om cuen inte själv är satt till Crossfade.
        if (c.join == Join::Default && ws_.home_of(o.id) != home) continue;
        const bool same_group = r->root == i->root;
        if (same_group && c.join == Join::Default) continue;      // en grupp är byggd för att spela tillsammans
        any = true;
        r->leaving_to = i->serial;
        r->follow_fired = true;
        if (!same_group)
            for (auto g = by_serial(r->parent_group); g && !holds(*g, *i); g = by_serial(g->parent_group)) g->replaced = true;
    }
    // Noll sekunder är ett klipp, men den gamla bilden ligger kvar tills den nya hunnit fram till grafikkortet.
    // Startar cuen en stund innan den förra är slut varar övergången lika länge som de överlappar.
    const double time = std::max(0.04, c.crossfade_time > 0 ? c.crossfade_time : i->overlap > 0 ? i->overlap : ws_.settings.crossfade_time);
    if (any) i->crossfade = time;
    if (!ws_.settings.crossfade || !ws_.settings.crossfade_stops) return;
    // Allt annat i samma lista tonar ut under övergången, även andra lager och ljud. Det som samma GO har startat spelar vidare.
    for (size_t k = 0; k < running_.size(); ++k) {
        const InstancePtr r = running_[k];
        if (r == i || r->state == RunState::Done || r->leaving_to || r->root == i->root || r->together == i->together || r->chain == i->chain) continue;
        if (r->state != RunState::PreWait && !is_media(*r->cue) && r->cue->type != CueType::Group) continue;
        if (holds(*r, *i) || ws_.home_of(r->cue->id) != home) continue;
        if (r->cue->type != CueType::Group || r->state == RunState::PreWait) { stop_instance(r, time); continue; }
        // Innehållet tonar ut för sig, eftersom en del av det kan vara på väg ut i själva övergången.
        r->replaced = r->follow_fired = true;
        scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(), [&](const Scheduled& s) { return s.parent == r->serial; }), scheduled_.end());
        if (r->cue->runs_itself()) finish(r, false);
    }
}

void Engine::stop_others(const InstancePtr& i) {
    const Cue& c = *i->cue;
    if (c.stop_others == Others::None) return;
    const CuePtr list = ws_.home_of(c.id);
    for (size_t k = 0; k < running_.size(); ++k) {
        const InstancePtr r = running_[k];
        if (r == i || r->leaving_to || r->root == i->root || r->together == i->together || holds(*r, *i)) continue;
        if (c.stop_others == Others::List && ws_.home_of(r->cue->id) != list) continue;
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
    std::clog << "Cue " << (c.number.empty() ? "#" + std::to_string(c.id) : c.number) << " starts" << (c.file.empty() ? "" : ": " + c.file) << "\n";    // till loggen
    switch (c.type) {
        case CueType::Audio:
        case CueType::Video:
        case CueType::Image: {
            if (c.file.empty()) { report("Cue " + c.number + " has no file"); i->failed = true; i->state = RunState::Done; return; }
            auto p = take_prepared(c);
            if (!p->error.empty()) { report(media::utf8_filename(c.file) + ": " + p->error); i->failed = true; i->state = RunState::Done; return; }
            i->video = p->video;
            i->audio_src = p->audio;
            i->began = p->from;
            if (c.type == CueType::Audio && !i->audio_src) { report("Cue " + c.number + ": no audio in the file"); i->failed = true; i->state = RunState::Done; return; }
            replace_others(i);
            const int64_t start = mixer_.start_point();
            i->action_start = mixer_.sample_to_sec(start) - p->from;
            if (i->audio_src) {
                auto v = std::make_shared<audio::Voice>();
                v->source = i->audio_src;
                v->start_sample = start;
                v->pan = float(c.pan);
                v->gain = c.fade_in > 0 || c.sound_in > 0 || i->crossfade > 0 || p->from > 0 ? 0.0f : float(db_to_gain(c.level_db));
                i->voice = v;
                mixer_.add(v);
            }
            i->picture_changed = true;
            break;
        }
        case CueType::Ndi: {
            if (c.ndi_source.empty()) { report("Cue " + c.number + " has no NDI source"); i->failed = true; i->state = RunState::Done; return; }
            auto p = take_prepared(c);
            if (!p->error.empty()) { report("Cue " + c.number + ": " + p->error); i->failed = true; i->state = RunState::Done; return; }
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
            // Allt som spelar av målet. Är målet en grupp eller lista: allt i den.
            for (const auto& r : playing(target, i.get())) i->fades.push_back({r->serial, r->live});
            break;
        }
        case CueType::Stop: {
            if (c.stop_mode == StopMode::All) {
                for (size_t k = 0; k < running_.size(); ++k) if (running_[k] != i && !holds(*running_[k], *i)) stop_instance(running_[k], c.fade_time);
            } else if (const CuePtr target = ws_.find(c.target)) {
                forget_scheduled(target);
                for (const auto& r : playing(target, i.get())) stop_instance(r, c.fade_time);
            } else {
                report("Stop cue " + c.number + " has no target");
            }
            break;
        }
        case CueType::Group:
            switch (c.group_mode) {
                case GroupMode::Together:
                    for (const auto& ch : c.children) trigger(ch, i.get(), {i->together});
                    break;
                case GroupMode::Playlist:
                case GroupMode::Slideshow:
                    i->child_ended = true;       // den första startar som vanligt, i run_playlist
                    run_playlist(i, i->action_start);
                    break;
                case GroupMode::FirstEnter:
                    i->cue->expanded = true;     // standby går in i gruppen, så den måste synas
                    [[fallthrough]];
                case GroupMode::FirstNext:
                    if (const CuePtr first = first_armed(c)) trigger(first, i.get(), {i->together, i->chain});
                    break;
                case GroupMode::Random: {
                    // Alla får spela en gång innan någon kommer igen.
                    std::vector<CuePtr> left;
                    auto& drawn = drawn_[c.id];
                    for (int turn = 0; turn < 2 && left.empty(); ++turn) {
                        for (const auto& ch : c.children) if (ch->armed && !drawn.count(ch->id)) left.push_back(ch);
                        if (left.empty()) drawn.clear();
                    }
                    if (left.empty()) break;
                    static std::mt19937 dice{std::random_device{}()};
                    const CuePtr pick = left[dice() % left.size()];
                    drawn.insert(pick->id);
                    trigger(pick, i.get(), {i->together, i->chain});
                    break;
                }
            }
            break;
        case CueType::Wait:
            if (c.wait_for_target && !ws_.find(c.target)) report("Wait cue " + c.number + " has no target");
            break;
        case CueType::List:
        case CueType::Memo:
            break;
    }
    stop_others(i);
    if (c.cont == Continue::AutoContinue && i->chains)
        if (CuePtr n = next_in_list(i->cue)) schedule(n, i->action_start + std::max(0.0, c.post_wait), {c.post_wait <= 0 ? i->together : 0, i->chain}, i->parent_group);
}

void Engine::finish(const InstancePtr& i, bool natural) {
    if (i->state == RunState::Done && !i->voice && !i->video && !i->ndi) return;
    const bool was_done = i->state == RunState::Done;
    i->state = RunState::Done;
    if (i->voice) { i->voice->stopped = true; i->voice.reset(); }
    i->video.reset();          // stängs i en egen tråd (media/cleanup.h)
    i->audio_src.reset();
    if (i->ndi) { i->ndi->stop(); i->ndi.reset(); }
    if (!natural || was_done) return;
    if (const auto g = by_serial(i->parent_group); g && g->current == i->serial) g->child_ended = true;
    continue_after(i);
}

void Engine::continue_after(const InstancePtr& i) {
    if (i->follow_fired || !i->chains) return;
    i->follow_fired = true;
    if (i->cue->cont == Continue::AutoFollow)
        if (CuePtr n = next_in_list(i->cue)) schedule(n, now() + std::max(0.0, i->cue->post_wait), {}, i->parent_group);
}

// ---------- bildspel ----------

static bool in_slideshow(const Cue& c) { return c.armed && is_visual(c.type); }

double Engine::shape_of(const Cue& c) const {
    std::lock_guard<std::mutex> l(shapes_->lock);
    const auto it = shapes_->known.find(c.file);
    return it == shapes_->known.end() ? 0 : it->second;
}

// Läser bildernas mått i bakgrunden, så att de som passar ihop kan visas ihop.
void Engine::learn_shapes(const Cue& group) {
    if (!group.slide_pairs) return;
    std::vector<std::string> files;
    std::lock_guard<std::mutex> l(shapes_->lock);
    if (shapes_->busy) return;
    for (const auto& c : group.children) if (c->type == CueType::Image && !c->file.empty() && !shapes_->known.count(c->file)) files.push_back(c->file);
    if (files.empty()) return;
    shapes_->busy = true;
    std::thread([s = shapes_, files] {
        for (const auto& f : files) {
            const media::MediaInfo info = media::probe(f);
            std::lock_guard<std::mutex> l2(s->lock);
            s->known[f] = info.error.empty() && info.height > 0 ? double(info.width) / info.height : 0;
        }
        std::lock_guard<std::mutex> l2(s->lock);
        s->busy = false;
        s->news = true;
    }).detach();
}

std::vector<CuePtr> Engine::next_slide(const Cue& g, uint32_t last, const std::vector<uint32_t>& deck) const {
    std::vector<CuePtr> round;               // det som är kvar av varvet, i ordning
    if (g.slide_random) {
        for (uint32_t id : deck) for (const auto& c : g.children) if (c->id == id && in_slideshow(*c)) round.push_back(c);
    } else {
        size_t from = 0;
        for (size_t k = 0; k < g.children.size(); ++k) if (g.children[k]->id == last) from = k + 1;
        for (size_t k = from; k < g.children.size(); ++k) if (in_slideshow(*g.children[k])) round.push_back(g.children[k]);
        if (round.empty() && (g.playlist_loop || !last)) for (const auto& c : g.children) if (in_slideshow(*c)) round.push_back(c);
    }
    if (round.empty()) return {};
    std::vector<CuePtr> slide{round[0]};
    const Cue& a = *round[0];
    if (!g.slide_pairs || a.type != CueType::Image || a.pre_wait > 0 || a.output < 0 || a.output >= int(ws_.outputs.size())) return slide;
    const Output& out = ws_.outputs[size_t(a.output)];
    // I ordning paras bara bilder som ändå kommer efter varandra. I slumpad ordning får en senare bild komma fram.
    for (size_t k = 1; k < (g.slide_random ? round.size() : std::min<size_t>(2, round.size())); ++k) {
        const Cue& b = *round[k];
        if (b.type != CueType::Image || b.pre_wait > 0 || b.output != a.output || b.layer != a.layer || b.duration != a.duration) continue;
        if (pair_up(shape_of(a), shape_of(b), double(out.width) / out.height) == Pair::None) continue;
        slide.push_back(round[k]);
        break;
    }
    return slide;
}

std::vector<uint32_t> Engine::shuffled(const Cue& group, const std::vector<uint32_t>& just_shown) {
    static std::mt19937 dice{std::random_device{}()};
    std::vector<uint32_t> deck;
    for (const auto& c : group.children) if (in_slideshow(*c)) deck.push_back(c->id);
    std::shuffle(deck.begin(), deck.end(), dice);
    // Det som nyss visades kommer inte först igen.
    std::stable_partition(deck.begin(), deck.end(), [&](uint32_t id) { return deck.size() > 1 && std::find(just_shown.begin(), just_shown.end(), id) == just_shown.end(); });
    return deck;
}

// Ser till att nästa bild är bestämd i god tid, så att den hinner laddas.
void Engine::deal(Instance& i) {
    const Cue& g = *i.cue;
    if (g.group_mode != GroupMode::Slideshow || !g.slide_random) { i.deck.clear(); i.dealt = i.fresh = false; return; }
    i.deck.erase(std::remove_if(i.deck.begin(), i.deck.end(), [&](uint32_t id) {
        return std::none_of(g.children.begin(), g.children.end(), [&](const CuePtr& c) { return c->id == id && in_slideshow(*c); }); }), i.deck.end());
    if (i.fresh && !g.playlist_loop) { i.deck.clear(); i.fresh = false; }        // slingan slogs av
    if (!i.deck.empty() || (i.dealt && !g.playlist_loop)) return;
    std::vector<uint32_t> now;
    for (const auto& r : running_) if (r->parent_group == i.serial && r->state != RunState::Done) now.push_back(r->cue->id);
    i.fresh = i.dealt;
    if (const auto it = dealt_.find(g.id); !i.dealt && it != dealt_.end()) {
        i.deck = it->second;
        dealt_.erase(it);
        for (const auto& c : g.children)                                         // tillagda sedan dess
            if (in_slideshow(*c) && std::find(i.deck.begin(), i.deck.end(), c->id) == i.deck.end()) i.deck.push_back(c->id);
    } else i.deck = shuffled(g, now);
    i.dealt = true;
    prepare_ = true;
}

CuePtr Engine::next_in_playlist(const Instance& i) const {
    if (i.cue->group_mode == GroupMode::Slideshow) {
        const auto slide = next_slide(*i.cue, i.last_child, i.deck);
        return slide.empty() ? nullptr : slide.front();
    }
    const auto& list = i.cue->children;
    const int n = int(list.size());
    int at = -1;
    for (int k = 0; k < n; ++k) if (list[size_t(k)]->id == i.last_child) at = k;
    for (int k = 1; k <= n; ++k) {
        if (at + k >= n && !i.cue->playlist_loop) return nullptr;
        const CuePtr& c = list[size_t((at + k) % n)];
        if (c->armed && c->type != CueType::Memo) return c;
    }
    return nullptr;
}

// Startar nästa cue i spellistan när den förra är slut, eller en övergång innan.
void Engine::run_playlist(const InstancePtr& i, double t) {
    deal(*i);
    const auto cur = by_serial(i->current);
    Start how{i->together, i->chain};
    if (i->last_child) how.follows = ~uint64_t(0);     // inte den första: ersätter aldrig något utanför spellistan
    if (cur) {
        if (i->gave_up || cur->leaving_to || cur->stop_fade > 0 || cur->state != RunState::Running || !is_media(*cur->cue)) return;
        const double left = remaining(*cur, t);
        if (left < 0) return;
        // Noll sekunder är ett klipp, men nästa bild måste ändå hinna fram innan den gamla försvinner.
        how.overlap = std::min(std::max(0.04, i->cue->playlist_fade), cur->action_length() / 2);
        how.follows = cur->serial;
        if (left > how.overlap) return;
    }
    if (cur || i->child_ended) {
        for (size_t tries = 0; tries < i->cue->children.size() && !i->gave_up; ++tries) {
            deal(*i);
            std::vector<CuePtr> next;
            if (i->cue->group_mode == GroupMode::Slideshow) next = next_slide(*i->cue, i->last_child, i->deck);
            else if (const CuePtr c = next_in_playlist(*i)) next = {c};
            if (next.empty()) break;
            i->child_ended = false;
            InstancePtr first;
            for (const auto& c : next) {
                i->fresh = false;
                i->deck.erase(std::remove(i->deck.begin(), i->deck.end(), c->id), i->deck.end());
                how.beside = first ? first->serial : 0;
                const auto started = trigger(c, i.get(), how);
                if (!started || started->failed) continue;
                if (!first) { first = started; continue; }
                started->action_start = first->action_start;
                started->mate = shape_of(*first->cue);
                first->mate = shape_of(*started->cue);
            }
            if (first) { i->current = first->serial; deal(*i); return; }
            if (tries + 1 == i->cue->children.size()) i->gave_up = true;
        }
        if (cur) return;                 // den sista spelar klart
    }
    for (const auto& r : running_) if (r->parent_group == i->serial && r->state != RunState::Done) return;
    finish(i, i->child_ended && !i->replaced);
}

void Engine::stop_instance(const InstancePtr& i, double fade) {
    if (i->state == RunState::Done) return;
    if (following()) { if (remote) remote({"stopOne", {}, i->serial, fade}); return; }
    // Det som en grupp har startat stoppas med den.
    for (auto& r : running_) if (r->parent_group == i->serial) stop_instance(r, fade);
    if (fade > 0 && i->state != RunState::PreWait && (i->voice || is_visual(i->cue->type))) {
        if (i->stop_fade > 0 && i->stop_fade - (now() - i->stop_fade_start) <= fade) return; // tonar redan ut, och är klar före
        i->stop_fade = fade;
        i->stop_fade_start = now();
        i->stop_from_db = gain_to_db(i->out_gain);
        i->stop_from_opacity = i->out_opacity;
        return;                       // en pausad cue står still medan den tonar ut
    }
    i->follow_fired = true;
    finish(i, false);
}

void Engine::stop(const CuePtr& c, double fade) {
    if (following()) { if (remote) remote({"stop", {c->id}, 0, fade}); return; }
    forget_scheduled(c);
    for (const auto& r : playing(c, nullptr)) stop_instance(r, fade);
}

bool Engine::stop_cue(uint32_t id) {
    if (following()) { const bool on = remote && is_running(id); if (on) remote({"stopCue", {id}}); return on; }
    const CuePtr c = ws_.find(id);
    if (!c) return false;
    forget_scheduled(c);
    // En grupp tonar inte själv, så det är innehållet som visar om det är andra gången.
    const auto list = playing(c, nullptr);
    const bool fading = std::any_of(list.begin(), list.end(), [](const InstancePtr& r) { return r->stop_fade > 0; });
    for (const auto& r : list) stop_instance(r, fading ? 0 : ws_.settings.panic_fade);
    return !list.empty();
}

void Engine::stop_all(double fade) {
    if (following()) { if (remote) remote({"stopAll", {}, 0, fade}); return; }
    scheduled_.clear();
    for (auto& r : running_) stop_instance(r, fade);
    paused_all_ = false;
}

void Engine::toggle_pause(const InstancePtr& i) {
    if (following()) { if (remote) remote({"pause", {}, i->serial}); return; }
    const double t = now();
    if (i->state == RunState::Running) {
        i->state = RunState::Paused;
        i->paused_at = t;
        if (i->voice) i->voice->paused = true;
    } else if (i->state == RunState::Paused && i->stop_fade <= 0) {     // på väg ut startar den inte igen
        i->paused_total += t - i->paused_at;
        i->state = RunState::Running;
        if (i->voice) i->voice->paused = false;
    }
}

InstancePtr Engine::latest(uint32_t id) const {
    for (auto it = running_.rbegin(); it != running_.rend(); ++it)
        if ((*it)->cue->id == id && ((*it)->state == RunState::Running || (*it)->state == RunState::Paused)) return *it;
    return nullptr;
}

static double inside_length(double to, double len) { return std::max(0.0, len > 0 ? std::min(to, len - 0.05) : to); }

void Engine::begin_jump(Jump& j) {
    j.media = std::make_shared<Prepared>(*j.cue);
    j.media->from = j.to;
    std::thread([p = j.media, copy = *j.cue] { load(copy, *p); }).detach();
}

void Engine::seek(const InstancePtr& i, double to) {
    if (following()) { if (remote) remote({"seek", {}, i->serial, to}); return; }
    if ((i->state != RunState::Running && i->state != RunState::Paused) || (i->cue->type != CueType::Audio && i->cue->type != CueType::Video)) return;
    if (i->stop_fade > 0 || i->leaving_to) return;       // på väg bort
    to = inside_length(to, i->action_length());
    for (auto& j : jumps_) if (j.serial == i->serial) { j.next = to; return; }
    jumps_.push_back({i->serial, i->cue, to, nullptr});
    begin_jump(jumps_.back());
}

double Engine::seeking(const Instance& i) const {
    for (const auto& j : jumps_) if (j.serial == i.serial) return j.next >= 0 ? j.next : j.to;
    return -1;
}

void Engine::start_from(const CuePtr& c, double from) {
    if (following()) { if (remote) remote({"startFrom", {c->id}, 0, from}); return; }
    if (c->file.empty() || (c->type != CueType::Audio && c->type != CueType::Video) || from <= 0.01) { start(c); return; }
    for (const auto& j : jumps_) if (!j.serial && j.cue == c) return;
    jumps_.push_back({0, c, from, nullptr});
    begin_jump(jumps_.back());
}

// Byter till den nya platsen när bild och ljud där är inlästa.
void Engine::run_jumps() {
    for (size_t k = 0; k < jumps_.size();) {
        Jump& j = jumps_[k];
        const auto p = j.media;
        if (!p->done || (p->error.empty() && ((p->video && !p->video->ready()) || (p->audio && !p->audio->ready())))) { ++k; continue; }
        const InstancePtr i = j.serial ? by_serial(j.serial) : nullptr;
        const bool gone = j.serial && (!i || i->state == RunState::Done || i->stop_fade > 0 || i->leaving_to);
        if (gone || !p->error.empty() || !p->matches(i ? *i->cue : *j.cue)) {
            // Filen eller start- och slutpunkten ändrades under tiden.
            if (!gone && !p->error.empty()) report(media::utf8_filename(j.cue->file) + ": " + p->error);
            else if (i) { i->media_ended = false; }
            jumps_.erase(jumps_.begin() + ptrdiff_t(k));
            continue;
        }
        if (!j.serial) {
            const CuePtr c = ws_.find(j.cue->id);
            jumps_.erase(jumps_.begin() + ptrdiff_t(k));
            if (!c) continue;
            if (const auto it = prepared_.find(c->id); it != prepared_.end()) {
                if (!it->second->done) { report("The cue is still loading, try again"); continue; }
                prepared_.erase(it);
            }
            prepared_[c->id] = p;
            const InstancePtr s = trigger(c, host_of(c).get(), {});
            if (s && s->state == RunState::PreWait) begin_action(s);
            continue;
        }
        const double t = now();
        const int64_t start = mixer_.start_point();
        if (i->voice) { i->voice->stopped = true; i->voice.reset(); }
        i->video = p->video;
        i->audio_src = p->audio;
        i->media_ended = false;
        i->pending_frame.reset();
        i->paused_total = 0;
        const bool paused = i->state == RunState::Paused;
        i->action_start = (paused ? t : mixer_.sample_to_sec(start)) - p->from;
        i->paused_at = t;
        i->show_paused = paused;
        ++i->jumps;
        // Övergången vid starten är över, annars skulle den komma igen när man spolar tillbaka.
        if (i->crossfade > 0) {
            for (const auto& r : running_) if (r->leaving_to == i->serial) finish(r, false);
            i->crossfade = 0;
            i->mix = 1;
        }
        if (i->audio_src) {
            auto v = std::make_shared<audio::Voice>();
            v->source = i->audio_src;
            v->start_sample = start;
            v->applied_gain = 0;               // in mjukt över ett block, utan knäpp
            v->pan = float(i->live.pan);
            v->paused = paused;
            i->voice = v;
            apply_levels(i, t);
            mixer_.add(v);
        }
        if (j.next >= 0) {
            j.to = j.next;
            j.next = -1;
            begin_jump(j);
            ++k;
        } else {
            jumps_.erase(jumps_.begin() + ptrdiff_t(k));
        }
    }
}

void Engine::pause_all() {
    if (following()) { if (remote) remote({"pauseAll"}); return; }
    for (auto& r : running_) if (r->state == RunState::Running) toggle_pause(r);
    paused_all_ = true;
}

void Engine::resume_all() {
    if (following()) { if (remote) remote({"resumeAll"}); return; }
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
    const Values mine = Values::of(c);
    for (double Values::*v : {&Values::level_db, &Values::opacity, &Values::pan, &Values::scale, &Values::pos_x, &Values::pos_y, &Values::rotation})
        if (mine.*v != i->seen.*v) i->live.*v = i->seen.*v = mine.*v;
    if (i->voice) i->voice->pan = float(i->live.pan);
    if (i->slideshow) if (const auto g = by_serial(i->parent_group)) { i->slide_zoom = g->cue->slide_zoom; i->slide_fit = g->cue->slide_fit; }
    double mult = 1.0;
    if (c.fade_in > 0 && i->state != RunState::PreWait && i->crossfade <= 0) mult = apply_curve(Curve::SCurve, i->elapsed(t) / c.fade_in);
    double db = i->live.level_db, op = i->live.opacity;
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
    // Klippets egen toning av ljudet. Tillsammans med en övergång gäller den som är lägst just då, så att de inte dubblas.
    if (i->stop_fade <= 0 && has_audio(c.type) && i->state != RunState::PreWait) {
        const double e = i->elapsed(t), in = c.type == CueType::Audio ? c.fade_in : c.sound_in, len = i->action_length();
        double own = in > 0 ? apply_curve(Curve::SCurve, e / in) : 1.0;
        if (c.sound_out > 0 && len > 0) own = std::min(own, apply_curve(Curve::SCurve, (len - e) / c.sound_out));
        if (c.type == CueType::Audio) mult = 1.0;
        cross = std::min(cross, std::max(0.0, own));
    }
    i->out_gain = db_to_gain(db) * mult * cross;
    i->out_opacity = std::clamp(op * mult, 0.0, 1.0);
    if (i->voice) i->voice->gain = float(i->out_gain);
}

// ---------- följare ----------

void Engine::follow(std::function<double()> clock, std::function<bool(const Cue&)> mine, bool keep) {
    if (keep) {
        wanted_ = state();
        scheduled_.clear();
        jumps_.clear();
        joining_.clear();
        prepared_.clear();
        for (auto& r : running_) { r->audio_src.reset(); if (r->voice) { r->voice->stopped = true; r->voice.reset(); } }
        clock_ = std::move(clock);
        mine_ = std::move(mine);
        return;
    }
    // Det egna stoppas, och det speglade släpps.
    clock_ = nullptr;
    scheduled_.clear();
    jumps_.clear();
    joining_.clear();
    ahead_.clear();
    for (auto& r : running_) finish(r, false);
    running_.clear();
    prepared_.clear();
    paused_all_ = false;
    wanted_ = EngineState{};
    if (clock) serial_ = 1;
    clock_ = std::move(clock);
    mine_ = std::move(mine);
}

void Engine::let_go(const std::string& file) {
    held_file_ = file;
    held_until_ = now() + 2.5;
    auto same = [&](const auto& p) { return same_file(p.second->file, file) && p.second->done; };
    for (auto it = prepared_.begin(); it != prepared_.end();) it = same(*it) ? prepared_.erase(it) : std::next(it);
    for (auto it = ahead_.begin(); it != ahead_.end();) it = same(*it) ? ahead_.erase(it) : std::next(it);
}

void Engine::shift_times(double by) {
    for (auto& i : running_) for (double* t : {&i->triggered, &i->action_start, &i->paused_at, &i->stop_fade_start}) *t += by;
    for (auto& i : wanted_.items) for (double* t : {&i.triggered, &i.action_start, &i.paused_at, &i.stop_fade_start}) *t += by;
    for (auto& n : wanted_.scheduled) n.at += by;
}

double Engine::take_over() {
    if (!following()) return 0;
    const double shift = mixer_.now() - clock_();
    clock_ = nullptr;
    joining_.clear();
    ahead_.clear();
    prepared_.clear();
    serial_ = std::max(serial_, wanted_.serial);
    for (auto& i : running_) {
        for (double* t : {&i->triggered, &i->action_start, &i->paused_at, &i->stop_fade_start}) *t += shift;
        i->together = i->together ? i->together : i->serial;
        serial_ = std::max(serial_, i->serial + 1);
        top_ = std::max(top_, i->order);
        bottom_ = std::min(bottom_, i->order);
        i->try_after = 0;
        i->arriving = i->state != RunState::PreWait && (is_media(*i->cue)) && !i->cue->file.empty() && (has_audio(i->cue->type) || !i->video);
    }
    scheduled_.clear();
    for (const auto& n : wanted_.scheduled)
        if (const CuePtr c = ws_.find(n.cue)) scheduled_.push_back({n.at + shift, c, {n.together, n.chain, n.overlap, n.follows, n.beside}, n.parent});
    paused_all_ = !running_.empty() && std::all_of(running_.begin(), running_.end(), [](const InstancePtr& i) { return i->state == RunState::Paused; });
    wanted_ = EngineState{};
    last_update_ = 0;
    prepare_ = true;
    return -shift;
}

void Engine::bring_media() {
    const double t = now();
    for (const auto& i : running_) {
        if (!i->arriving) continue;
        const auto j = joining_.find(i->serial);
        if (j == joining_.end()) {
            const double e = i->elapsed(t);
            Cue copy = *i->cue;
            if (i->video) copy.type = CueType::Audio;            // bilden går redan, bara ljudet saknas
            if (!i->video && copy.type == CueType::Audio && copy.out <= copy.in) copy.out = 0;
            auto p = std::make_shared<Prepared>(copy);
            p->from = std::max(0.0, copy.type == CueType::Image ? 0.0 : i->state == RunState::Paused ? e : e + lead_);
            p->asked = t;
            joining_[i->serial] = p;
            std::thread([p, copy] { load(copy, *p); }).detach();
            continue;
        }
        const auto p = j->second;
        if (!p->done || (p->error.empty() && ((p->video && !p->video->ready()) || (p->audio && !p->audio->ready())))) continue;
        joining_.erase(j);
        lead_ = std::clamp((t - p->asked) * 1.3 + 0.05, 0.1, 2.0);
        if (i->video && !p->error.empty()) { i->arriving = false; continue; }                        // film utan ljudspår
        if (!p->error.empty()) { report(media::utf8_filename(i->cue->file) + ": " + p->error); i->arriving = false; continue; }
        if (p->audio) {
            const bool paused = i->state == RunState::Paused;
            const int64_t start = std::llround((i->action_start + i->paused_total + p->from) * audio::Mixer::RATE);
            if (!paused && start < mixer_.start_point()) continue;                                    // hann inte: en gång till, längre fram
            i->audio_src = p->audio;
            auto v = std::make_shared<audio::Voice>();
            v->source = i->audio_src;
            v->start_sample = paused ? mixer_.start_point() : start;
            v->applied_gain = 0;
            v->pan = float(i->live.pan);
            v->paused = paused;
            v->gain = float(i->out_gain);
            i->voice = v;
            mixer_.add(v);
        }
        if (!i->video) i->video = p->video;
        i->show_paused = i->state == RunState::Paused;
        i->arriving = false;
    }
}

EngineState Engine::state() const {
    EngineState s;
    s.serial = serial_;
    for (const auto& n : scheduled_) s.scheduled.push_back({n.at, n.how.overlap, n.cue->id, n.how.together, n.how.chain, n.how.follows, n.how.beside, n.parent});
    s.playhead = playhead;
    s.list = ws_.list()->id;
    for (const auto& l : ws_.lists) s.standby.push_back({l->id, standby_of(l->id)});
    for (const auto& d : dealt_) s.dealt.push_back(d);
    for (const auto& r : running_) {
        if (r->state == RunState::Done) continue;
        EngineState::Item i;
        i.serial = r->serial; i.root = r->root; i.parent = r->parent_group; i.leaving_to = r->leaving_to; i.slide = r->slide;
        i.cue = r->cue->id; i.last_child = r->last_child;
        i.state = r->state;
        i.triggered = r->triggered; i.action_start = r->action_start; i.paused_at = r->paused_at; i.paused_total = r->paused_total;
        i.crossfade = r->crossfade; i.still = r->still; i.mix = r->mix; i.opacity = r->out_opacity; i.mate = r->mate; i.zoom = r->slide_zoom; i.seeking = seeking(*r);
        i.order = r->order; i.slot = r->slot; i.fit = int(r->slide_fit); i.jumps = r->jumps;
        i.slideshow = r->slideshow; i.chains = r->chains; i.follow_fired = r->follow_fired;
        i.live = r->live;
        i.deck = r->deck;
        i.together = r->together; i.chain = r->chain; i.follows = r->follows; i.current = r->current;
        i.overlap = r->overlap; i.stop_fade = r->stop_fade; i.stop_fade_start = r->stop_fade_start;
        i.stop_from_db = r->stop_from_db; i.stop_from_opacity = r->stop_from_opacity; i.duck_db = r->duck_db;
        i.child_ended = r->child_ended; i.replaced = r->replaced; i.media_ended = r->media_ended;
        for (const auto& f : r->fades) i.fades.push_back({f.serial, f.from});
        s.items.push_back(std::move(i));
    }
    return s;
}

void Engine::mirror(EngineState s) {
    // Något nytt har startat eller standby har flyttats: ladda det som kommer sedan.
    bool news = s.playhead != wanted_.playhead || s.standby != wanted_.standby || s.dealt != wanted_.dealt || s.items.size() != wanted_.items.size();
    for (size_t k = 0; !news && k < s.items.size(); ++k) news = s.items[k].serial != wanted_.items[k].serial || s.items[k].last_child != wanted_.items[k].last_child;
    prepare_ = prepare_ || news;
    wanted_ = std::move(s);
}

void Engine::update_mirror() {
    const double t = now();
    playhead = wanted_.playhead;
    for (const auto& [list, cue] : wanted_.standby) playheads_[list] = cue;
    dealt_.clear();
    for (const auto& [group, deck] : wanted_.dealt) dealt_[group] = deck;

    std::vector<InstancePtr> next;
    for (const auto& w : wanted_.items) {
        const CuePtr c = ws_.find(w.cue);
        InstancePtr i;
        for (const auto& r : running_) if (r->serial == w.serial) i = r;
        if (!c && !i) continue;                      // visningen har inte kommit fram än
        const bool fresh = !i;
        if (fresh) {
            i = std::make_shared<Instance>();
            i->serial = w.serial;
            i->picture_changed = true;
        }
        if (c) i->cue = c;
        const bool jumped = !fresh && i->jumps != w.jumps;
        i->root = w.root; i->parent_group = w.parent; i->leaving_to = w.leaving_to; i->slide = w.slide; i->last_child = w.last_child;
        i->triggered = w.triggered; i->paused_at = w.paused_at;
        i->crossfade = w.crossfade; i->still = w.still; i->mix = w.mix; i->out_opacity = w.opacity; i->mate = w.mate; i->slide_zoom = w.zoom;
        i->order = w.order; i->slot = w.slot; i->slide_fit = SlideFit(w.fit);
        i->slideshow = w.slideshow; i->chains = w.chains; i->follow_fired = w.follow_fired;
        i->live = i->seen = w.live;
        i->deck = w.deck;
        i->together = w.together; i->chain = w.chain; i->follows = w.follows; i->current = w.current;
        i->overlap = w.overlap; i->stop_fade = w.stop_fade; i->stop_fade_start = w.stop_fade_start;
        i->stop_from_db = w.stop_from_db; i->stop_from_opacity = w.stop_from_opacity; i->duck_db = w.duck_db;
        i->child_ended = w.child_ended; i->replaced = w.replaced; i->media_ended = w.media_ended;
        i->fades.clear();
        for (const auto& [serial, from] : w.fades) i->fades.push_back({serial, from});
        i->state = w.state;
        const bool film = (i->cue->type == CueType::Video || i->cue->type == CueType::Image || i->cue->type == CueType::Ndi) && mine_(*i->cue);
        if (film && w.seeking >= 0 && !jumped) {
            if (auto& p = ahead_[i->serial]; !p || std::abs(p->from - w.seeking) > 0.001) {
                p = std::make_shared<Prepared>(*i->cue);
                p->sound = false;
                p->from = w.seeking;
                std::thread([p = p, copy = *i->cue] { load(copy, *p); }).detach();
            }
        }
        // Efter en spolning visas den gamla bilden kvar tills den nya platsen är inläst.
        if (w.state != RunState::PreWait && film && ((!i->video && !i->ndi && !joining_.count(i->serial) && t >= i->try_after) || jumped)) {
            const double e = (w.state == RunState::Paused ? w.paused_at : t) - w.action_start - w.paused_total;
            const auto ready = prepared_.find(i->cue->id);
            const auto ahead = ahead_.find(i->serial);
            if (jumped && ahead != ahead_.end() && ahead->second->from <= e + 0.1 && e - ahead->second->from < 1) {
                joining_[i->serial] = ahead->second;
                ahead_.erase(ahead);
            } else if (!jumped && e < 0.3 && ready != prepared_.end() && ready->second->matches(*i->cue)) {
                joining_[i->serial] = ready->second;
                prepared_.erase(ready);
            } else {
                // Mitt i: läs in en plats strax framför, och gå in när klockan är där.
                auto p = std::make_shared<Prepared>(*i->cue);
                p->sound = false;
                p->from = i->cue->type != CueType::Video || e < 0.3 ? 0 : w.state == RunState::Paused ? e : e + lead_;
                p->asked = t;
                joining_[i->serial] = p;
                std::thread([p, copy = *i->cue] { load(copy, *p); }).detach();
            }
            i->jumps = w.jumps;
        }
        if (const auto j = joining_.find(i->serial); j != joining_.end() && j->second->done) {
            const auto p = j->second;
            if (!p->error.empty()) {
                // Filen kan vara på väg från huvuddatorn. Då går cuen in så fort den har kommit fram.
                std::error_code ec;
                if (i->try_after <= 0 && std::filesystem::exists(std::filesystem::u8path(i->cue->file), ec)) report(media::utf8_filename(i->cue->file) + ": " + p->error);
                i->try_after = t + 0.5;
                joining_.erase(j);
            }
            else if (!p->video || p->video->ready() || p->from <= 0) {
                if (p->asked > 0) lead_ = std::clamp((t - p->asked) * 1.3 + 0.05, 0.1, 2.0);
                i->video = p->video;
                i->ndi = p->ndi;
                i->show_paused = w.state == RunState::Paused;
                i->action_start = w.action_start;
                i->paused_total = w.paused_total;
                joining_.erase(j);
            }
        }
        if (!i->video || !joining_.count(i->serial)) { i->action_start = w.action_start; i->paused_total = w.paused_total; }
        next.push_back(i);
    }
    for (const auto& r : running_) if (std::find(next.begin(), next.end(), r) == next.end()) { joining_.erase(r->serial); ahead_.erase(r->serial); finish(r, false); }
    running_ = std::move(next);

    for (const auto& i : running_) {
        if (i->state == RunState::PreWait) continue;
        const double e = i->elapsed(t);
        if (i->video && (i->state == RunState::Running || i->show_paused))
            if (auto f = i->video->frame_at(e)) { i->pending_frame = std::move(f); i->show_paused = false; }
        if (i->ndi && i->state == RunState::Running) if (auto f = i->ndi->frame()) i->pending_frame = std::move(f);
    }
    if (shapes_->news.exchange(false)) prepare_ = true;
    if (prepare_) prepare_around_playhead();
}

void Engine::update() {
    if (following()) { update_mirror(); mixer_.remove_finished(); return; }
    const double t = now();
    mixer_.master_gain = float(db_to_gain(ws_.settings.master_db));
    // Schemalagda fortsättningar
    for (size_t k = 0; k < scheduled_.size();) {
        if (scheduled_[k].at <= t) {
            CuePtr c = scheduled_[k].cue;
            const Start how = scheduled_[k].how;
            const auto parent = by_serial(scheduled_[k].parent);
            scheduled_.erase(scheduled_.begin() + ptrdiff_t(k));
            if (!second_trigger(c)) trigger(c, (parent ? parent : host_of(c)).get(), how);
        } else {
            ++k;
        }
    }
    run_jumps();
    bring_media();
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
        if (i->state == RunState::Paused) {
            if (i->show_paused && i->video)
                if (auto f = i->video->frame_at(i->elapsed(t))) { i->pending_frame = std::move(f); i->show_paused = false; }
            continue;
        }
        i->show_paused = false;
        const bool stay = i->leaving_to != 0;  // tar filmen slut mitt i övergången står sista bilden kvar tills den är över
        const double e = i->elapsed(t);
        if (c.cont == Continue::AutoFollow && c.post_wait < 0 && i->chains && !i->follow_fired && !stay && i->stop_fade <= 0) {
            const double left = remaining(*i, t);
            if (left >= 0 && left <= -c.post_wait) {
                i->follow_fired = true;
                Start how;
                if (is_media(c) || c.type == CueType::Group) how.overlap = left;
                if (CuePtr n = next_in_list(i->cue)) schedule(n, t, how, i->parent_group);
            }
        }
        switch (c.type) {
            case CueType::Fade: {
                const double x = c.fade_time > 0 ? apply_curve(c.curve, e / c.fade_time) : 1.0;
                // Byter en spellista cue under tiden tonar även den nya.
                for (const auto& r : running_) {
                    const auto g = by_serial(r->parent_group);
                    auto has = [&](uint64_t serial) { return std::any_of(i->fades.begin(), i->fades.end(), [&](const auto& f) { return f.serial == serial; }); };
                    if (g && g->cue->runs_itself() && r != i && has(g->serial) && !has(r->serial)) i->fades.push_back({r->serial, r->live});
                }
                for (const auto& f : i->fades) {
                    const auto r = by_serial(f.serial);
                    if (!r) continue;
                    auto to = [&](bool on, double Values::*v, double target) { if (on) r->live.*v = f.from.*v + (target - f.from.*v) * x; };
                    to(c.fade_level, &Values::level_db, c.target_level_db);
                    to(c.fade_opacity, &Values::opacity, c.target_opacity);
                    if (!c.fade_advanced) continue;
                    to(c.fade_pan, &Values::pan, c.target_pan);
                    to(c.fade_scale, &Values::scale, c.target_scale);
                    to(c.fade_position, &Values::pos_x, c.target_x);
                    to(c.fade_position, &Values::pos_y, c.target_y);
                    to(c.fade_rotation, &Values::rotation, c.target_rotation);
                }
                if (e >= c.fade_time) {
                    if (c.stop_when_done) {
                        if (const CuePtr target = ws_.find(c.target)) forget_scheduled(target);
                        for (const auto& f : i->fades) if (const auto r = by_serial(f.serial)) stop_instance(r, 0);
                    }
                    finish(i, true);
                }
                break;
            }
            case CueType::Stop:
            case CueType::Memo:
                if (e >= c.fade_time || c.type == CueType::Memo) finish(i, true);
                break;
            case CueType::Wait:
                if (c.wait_for_target) {
                    const CuePtr target = ws_.find(c.target);
                    bool any = false;
                    if (target) {
                        for (const auto& r : playing(target, i.get())) any = any || r->cue->type != CueType::Wait;
                        for (const auto& s : scheduled_) any = any || ws_.inside(s.cue->id, target->id);
                    }
                    if (!any) finish(i, true);
                } else if (e >= c.wait_time) finish(i, true);
                break;
            case CueType::Audio:
                if (!stay && !i->arriving && (!i->voice || i->voice->done)) finish(i, true);
                break;
            case CueType::Video: {
                if (i->video) {
                    if (auto f = i->video->frame_at(e)) i->pending_frame = std::move(f);
                    const bool audio_done = !i->arriving && (!i->voice || i->voice->done);
                    if (!i->media_ended && i->video->finished(e) && audio_done && !stay) {
                        i->media_ended = true;
                        if (c.hold_last_frame && i->still <= 0) continue_after(i); // bilden står kvar, men kedjan går vidare
                        else finish(i, true);
                    }
                } else if (!i->arriving) {
                    finish(i, true);
                }
                break;
            }
            case CueType::Image:
                if (i->video) if (auto f = i->video->frame_at(e)) i->pending_frame = std::move(f);
                if (!stay && i->action_length() > 0 && e >= i->action_length()) finish(i, true);
                break;
            case CueType::Ndi:
                if (i->ndi) if (auto f = i->ndi->frame()) i->pending_frame = std::move(f);
                if (!stay && i->action_length() > 0 && e >= i->action_length()) finish(i, true);
                break;
            case CueType::Text:
                if (!stay && i->action_length() > 0 && e >= i->action_length()) finish(i, true);
                break;
            case CueType::Group: {
                if (c.runs_itself()) { run_playlist(i, t); break; }
                bool any = std::any_of(scheduled_.begin(), scheduled_.end(), [&](const Scheduled& s) { return s.parent == i->serial; });
                for (auto& r : running_) if (r->parent_group == i->serial && r->state != RunState::Done) any = true;
                if (any || e <= 0) break;
                // En grupp som stegas med GO är klar först när den sista cuen är det.
                bool more = false;
                if (enters(c)) {
                    const CuePtr last = ws_.find(i->last_child);
                    for (CuePtr n = last ? next_in_list(last) : first_armed(c); n; n = next_in_list(n)) more = more || n->armed;
                }
                finish(i, !i->replaced && !more);
                break;
            }
            case CueType::List: finish(i, false); break;
        }
    }
    if (shapes_->news.exchange(false)) prepare_ = true;     // nu kan nästa bild ha fått sällskap
    if (prepare_) prepare_around_playhead();
    // Rensa färdiga instanser. Bilden släpps av renderaren när instansen försvinner.
    running_.erase(std::remove_if(running_.begin(), running_.end(), [](const InstancePtr& i) { return i->state == RunState::Done; }), running_.end());
    mixer_.remove_finished();
}

}
