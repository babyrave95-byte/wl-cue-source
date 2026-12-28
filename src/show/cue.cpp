#include "show/cue.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace show {

const char* type_name(CueType t) {
    switch (t) {
        case CueType::Group: return "Group";
        case CueType::Audio: return "Audio";
        case CueType::Video: return "Video";
        case CueType::Image: return "Image";
        case CueType::Text: return "Text";
        case CueType::Fade: return "Fade";
        case CueType::Stop: return "Stop";
        case CueType::Wait: return "Wait";
        case CueType::Memo: return "Memo";
        case CueType::Ndi: return "NDI";
    }
    return "?";
}

const char* continue_name(Continue c) {
    switch (c) {
        case Continue::None: return "Do not continue";
        case Continue::AutoContinue: return "Auto-continue";
        case Continue::AutoFollow: return "Auto-follow";
    }
    return "?";
}

bool is_visual(CueType t) { return t == CueType::Video || t == CueType::Image || t == CueType::Text || t == CueType::Ndi; }
bool has_audio(CueType t) { return t == CueType::Audio || t == CueType::Video || t == CueType::Ndi; }
bool has_target(CueType t) { return t == CueType::Fade || t == CueType::Stop; }

bool has_triggers(const Cue& c) { return !c.hotkey.empty() || c.midi.on || c.clock_on; }

bool midi_matches(const MidiTrigger& t, const MidiMessage& m, int previous) {
    if (!t.on || t.type != m.type || t.number != m.number || (t.channel && t.channel != m.channel)) return false;
    if (t.type == MidiType::Program) return true;
    if (t.value >= 0) return t.value == m.value && (t.type != MidiType::Control || previous != m.value);
    return t.type == MidiType::NoteOn || (m.value >= 64 && previous < 64);
}

bool clock_matches(const Cue& c, int seconds, int weekday) {
    return c.clock_on && c.clock_time == seconds && (c.clock_days >> weekday & 1);
}

std::string clock_text(int s) {
    char buf[16];
    s = std::clamp(s, 0, 86399);
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return buf;
}

bool clock_from_text(const std::string& s, int& out) {
    int h = 0, m = 0, sec = 0, used = 0;
    const int n = std::sscanf(s.c_str(), "%2d%*1[:.]%2d%n", &h, &m, &used);
    if (n != 2) return false;
    if (size_t(used) < s.size()) {
        int more = 0;
        if (std::sscanf(s.c_str() + used, "%*1[:.]%2d%n", &sec, &more) != 1 || size_t(used + more) != s.size()) return false;
    }
    if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return false;
    out = h * 3600 + m * 60 + sec;
    return true;
}

std::string midi_text(const MidiTrigger& t) {
    std::string s = t.type == MidiType::NoteOn ? "Note " : t.type == MidiType::Control ? "Control " : "Program ";
    s += std::to_string(t.number);
    if (t.value >= 0 && t.type != MidiType::Program) s += " = " + std::to_string(t.value);
    return s + (t.channel ? ", channel " + std::to_string(t.channel) : "");
}

const std::vector<FrameRate>& frame_rates() {
    static const std::vector<FrameRate> r = {{"23.98", 24000, 1001}, {"24", 24, 1}, {"25", 25, 1}, {"29.97", 30000, 1001},
                                             {"30", 30, 1}, {"50", 50, 1}, {"59.94", 60000, 1001}, {"60", 60, 1}};
    return r;
}

FrameRate frame_rate(const std::string& name) {
    for (const auto& r : frame_rates()) if (name == r.name) return r;
    return {"50", 50, 1};
}

double db_to_gain(double db) { return db <= -60.0 ? 0.0 : std::pow(10.0, db / 20.0); }
double gain_to_db(double gain) { return gain <= 0.001 ? -60.0 : 20.0 * std::log10(gain); }

double apply_curve(Curve c, double x) {
    x = std::clamp(x, 0.0, 1.0);
    switch (c) {
        case Curve::Linear: return x;
        case Curve::SCurve: return x * x * (3.0 - 2.0 * x);
        case Curve::Exponential: return x * x;
    }
    return x;
}

}
