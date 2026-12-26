#include "show/cue.h"
#include <algorithm>
#include <cmath>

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
