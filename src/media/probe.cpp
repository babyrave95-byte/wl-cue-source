#include "media/probe.h"
#include "wlc.h"
#include "wlc2_ffmpeg.h"
#include "wlc2_stream.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace media {

static fs::path to_path(const std::string& utf8) {
#if defined(_WIN32)
    return fs::u8path(utf8);
#else
    return fs::path(utf8);
#endif
}

std::string utf8_filename(const std::string& path) {
#if defined(_WIN32)
    return to_path(path).filename().u8string();
#else
    return to_path(path).filename().string();
#endif
}

bool is_wlc2_file(const std::string& path) {
    std::ifstream f(to_path(path), std::ios::binary);
    char sig[8] = {};
    f.read(sig, 8);
    return std::memcmp(sig, "WLC2FMT2", 8) == 0;
}

FileKind guess_kind_from_extension(const std::string& path) {
    std::string ext = to_path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const char* images[] = {".png", ".jpg", ".jpeg", ".tif", ".tiff", ".bmp", ".tga", ".exr", ".webp", ".gif", ".dpx"};
    static const char* audio[] = {".wav", ".aif", ".aiff", ".mp3", ".flac", ".ogg", ".m4a", ".aac", ".opus", ".caf", ".w64"};
    static const char* video[] = {".mov", ".mp4", ".m4v", ".mkv", ".avi", ".mxf", ".wlc", ".wlc2", ".webm", ".ts", ".mts", ".mpg"};
    for (auto e : images) if (ext == e) return FileKind::Image;
    for (auto e : audio) if (ext == e) return FileKind::Audio;
    for (auto e : video) if (ext == e) return FileKind::Video;
    return FileKind::Unknown;
}

static std::string codec_label(const AVCodecParameters* par) {
    if (par->codec_tag == wlc::FOURCC_WLC1) return "WLC1";
    switch (par->codec_id) {
        case AV_CODEC_ID_PRORES: {
            const char* p = avcodec_profile_name(par->codec_id, par->profile);
            return p ? std::string("ProRes ") + p : "ProRes";
        }
        case AV_CODEC_ID_HAP: return "HAP";
        case AV_CODEC_ID_H264: return "H.264";
        case AV_CODEC_ID_HEVC: return "H.265";
        case AV_CODEC_ID_NOTCHLC: return "NotchLC";
        default: break;
    }
    const AVCodecDescriptor* d = avcodec_descriptor_get(par->codec_id);
    return d ? d->name : "unknown";
}

static MediaInfo probe_wlc2(const std::string& path) {
    MediaInfo info;
    info.wlc2 = true;
    wlc2fmt::StreamReader r;
    if (!r.open(path, info.error)) return info;
    const wlc2fmt::Stream* video = nullptr;
    for (const auto& s : r.streams()) {
        if (s.kind == wlc2fmt::Kind::Video && !video) video = &s;
        if (s.kind == wlc2fmt::Kind::Audio) {
            if (!info.audio_tracks) { info.audio_rate = int(s.sample_rate); info.audio_channels = s.channels; }
            ++info.audio_tracks;
        }
    }
    if (!video) {
        info.kind = info.audio_tracks ? FileKind::Audio : FileKind::Unknown;
        if (!info.audio_tracks) info.error = "No video or audio in the WLC2 file";
        return info;
    }
    info.kind = FileKind::Video;
    info.codec = "WLC2";
    info.width = int(video->width);
    info.height = int(video->height);
    info.bit_depth = wlc2ff::bit_depth(video->pixel);
    info.has_alpha = wlc2ff::has_alpha(video->pixel);
    int64_t first = INT64_MIN, prev = INT64_MIN, last = 0, step = 0, frames = 0;
    for (const auto& ix : r.index()) {
        if (ix.stream_id != video->id) continue;
        if (first == INT64_MIN) first = ix.pts;
        if (prev != INT64_MIN && ix.pts > prev && (!step || ix.pts - prev < step)) step = ix.pts - prev;
        prev = last = ix.pts;
        ++frames;
    }
    const double tick = double(video->time_num) / video->time_den;
    const double frame = step ? double(step) * tick : 1.0 / 30.0;
    info.fps = 1.0 / frame;
    info.duration = frames ? double(last - first) * tick + frame : 0;
    return info;
}

int quarter_turns(const int32_t* matrix) {
    const double angle = av_display_rotation_get(matrix);      // grader moturs
    return std::isnan(angle) ? 0 : int((std::lround(-angle / 90.0) % 4 + 4) % 4);
}

// Hur kameran hölls står i JPEG-filens Exif-del, som ligger först i filen.
static int jpeg_turn(const std::string& path) {
    std::ifstream f(to_path(path), std::ios::binary);
    uint8_t h[4] = {};
    if (!f.read(reinterpret_cast<char*>(h), 2) || h[0] != 0xFF || h[1] != 0xD8) return 0;
    while (f.read(reinterpret_cast<char*>(h), 4) && h[0] == 0xFF && h[1] != 0xDA) {
        const int size = (h[2] << 8 | h[3]) - 2;
        if (size < 0) return 0;
        if (h[1] != 0xE1) { f.seekg(size, std::ios::cur); continue; }
        std::string d(size_t(size), '\0');
        if (!f.read(d.data(), size)) return 0;
        if (size < 14 || d.compare(0, 6, std::string("Exif\0\0", 6)) != 0) continue;
        const bool little = d[6] == 'I';
        auto num = [&](size_t at, int bytes) {
            uint32_t v = 0;
            for (int k = 0; k < bytes; ++k) {
                const size_t p = 6 + at + size_t(little ? bytes - 1 - k : k);
                v = v << 8 | (p < d.size() ? uint8_t(d[p]) : 0u);
            }
            return v;
        };
        const size_t dir = num(4, 4);
        for (uint32_t k = 0, n = num(dir, 2); k < n && dir + 2 + k * 12 + 12 <= d.size(); ++k) {
            const size_t at = dir + 2 + size_t(k) * 12;
            if (num(at, 2) != 0x0112) continue;
            switch (num(at + 8, 2)) { case 3: case 4: return 2; case 5: case 6: return 1; case 7: case 8: return 3; default: return 0; }
        }
        return 0;
    }
    return 0;
}

MediaInfo probe(const std::string& path) {
    if (is_wlc2_file(path)) return probe_wlc2(path);
    MediaInfo info;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
        info.error = "Could not open the file";
        return info;
    }
    const int level = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    avformat_find_stream_info(fmt, nullptr);
    av_log_set_level(level);
    const bool image_demuxer = fmt->iformat && (std::strstr(fmt->iformat->name, "image2") || std::strstr(fmt->iformat->name, "_pipe"));
    int video = -1;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const AVStream* st = fmt->streams[i];
        const AVCodecParameters* par = st->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
            if (!info.audio_tracks) { info.audio_rate = par->sample_rate; info.audio_channels = par->ch_layout.nb_channels; }
            ++info.audio_tracks;
        } else if ((par->codec_type == AVMEDIA_TYPE_VIDEO || par->codec_tag == wlc::FOURCC_WLC1) && video < 0 &&
                   !(st->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            video = int(i);
        }
    }
    if (fmt->duration > 0) info.duration = double(fmt->duration) / AV_TIME_BASE;
    if (video >= 0) {
        const AVStream* st = fmt->streams[video];
        const AVCodecParameters* par = st->codecpar;
        info.codec = codec_label(par);
        info.width = par->width;
        info.height = par->height;
        const AVRational fr = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
        info.fps = fr.num > 0 && fr.den > 0 ? av_q2d(fr) : 0;
        if (st->duration > 0) info.duration = double(st->duration) * av_q2d(st->time_base);
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(par->format));
        info.bit_depth = d ? d->comp[0].depth : 8;
        info.has_alpha = d && (d->flags & AV_PIX_FMT_FLAG_ALPHA);
        if (info.codec == "WLC1") { info.bit_depth = 0; }
        if (par->codec_id == AV_CODEC_ID_NOTCHLC) info.bit_depth = 12;
        if (par->codec_id == AV_CODEC_ID_HAP) info.has_alpha = par->codec_tag == MKTAG('H', 'a', 'p', '5') || par->codec_tag == MKTAG('H', 'a', 'p', 'A');
        const bool still = image_demuxer || st->nb_frames == 1 || (info.duration <= 0 && info.audio_tracks == 0);
        info.kind = still ? FileKind::Image : FileKind::Video;
        if (still) info.duration = 0;
        if (const AVPacketSideData* sd = av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
            sd && sd->size >= 9 * sizeof(int32_t)) info.turn = quarter_turns(reinterpret_cast<const int32_t*>(sd->data));
        else if (still && par->codec_id == AV_CODEC_ID_MJPEG) info.turn = jpeg_turn(path);
        if (info.turn & 1) std::swap(info.width, info.height);
    } else if (info.audio_tracks) {
        info.kind = FileKind::Audio;
        const AVStream* st = nullptr;
        for (unsigned i = 0; i < fmt->nb_streams; ++i) if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { st = fmt->streams[i]; break; }
        if (st) {
            const AVCodecDescriptor* d = avcodec_descriptor_get(st->codecpar->codec_id);
            info.codec = d ? d->name : "audio";
            if (st->duration > 0) info.duration = double(st->duration) * av_q2d(st->time_base);
        }
    } else {
        info.error = "No video or audio in the file";
    }
    avformat_close_input(&fmt);
    return info;
}

}
