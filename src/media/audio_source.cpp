#include "media/audio_source.h"
#include "media/cleanup.h"
#include "media/probe.h"
#include "wlc2_ffmpeg.h"
#include "wlc2_stream.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace media {

namespace {
constexpr int RING_FRAMES = AudioSource::RATE * 2; // två sekunder framförhållning
constexpr int READY_FRAMES = AudioSource::RATE / 4;

struct Track {
    int key = -1;
    AVCodecContext* dec = nullptr;
    SwrContext* swr = nullptr;
    AVRational tb{1, 48000};
    std::vector<float> fifo;   // stereo
    int64_t written = 0;       // sampel lämnade i det här varvet (inklusive fifo)
    bool done = false;         // varvet slut för spåret
    bool synced = false;
};
}

struct AudioSource::Impl {
    std::string path;
    AVFormatContext* fmt = nullptr;
    bool wlc2 = false;
    wlc2fmt::StreamReader reader;
    std::vector<size_t> index;
    size_t cursor = 0;
    double start = 0, duration = 0;
    std::vector<Track> tracks;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();

    double in = 0, out = 0;
    int loops = 1;
    int64_t lap = 0;
    bool eof = false;

    // Ringbuffert: en skrivare (avkodartråden), en läsare (mixern).
    std::vector<float> ring = std::vector<float>(size_t(RING_FRAMES) * 2);
    std::atomic<int64_t> wpos{0}, rpos{0};
    std::atomic<bool> ended{false};      // inget mer kommer att skrivas
    std::atomic<bool> quit{false};
    std::atomic<uint64_t> under{0}, io{0};
    std::thread thread;

    ~Impl() {
        stop_thread();
        for (auto& t : tracks) { swr_free(&t.swr); avcodec_free_context(&t.dec); }
        avformat_close_input(&fmt);
        reader.close();
        av_packet_free(&pkt);
        av_frame_free(&frame);
    }

    int64_t lap_samples() const {
        const double end_sec = out > in ? (duration > 0 ? std::min(out, duration) : out) : duration;
        return end_sec > in ? std::llround((end_sec - in) * RATE) : INT64_MAX;
    }

    bool add_track(int key, AVCodecContext* dec, AVRational tb) {
        Track t;
        t.key = key;
        t.dec = dec;
        t.tb = tb;
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&t.swr, &stereo, AV_SAMPLE_FMT_FLT, RATE, &dec->ch_layout, dec->sample_fmt, dec->sample_rate, 0, nullptr) < 0 ||
            swr_init(t.swr) < 0) {
            swr_free(&t.swr);
            avcodec_free_context(&dec);
            return false;
        }
        tracks.push_back(std::move(t));
        return true;
    }

    void push(Track& t, const AVFrame* f) {
        const int max = swr_get_out_samples(t.swr, f ? f->nb_samples : 0);
        if (max <= 0) return;
        std::vector<float> buf(size_t(max) * 2);
        uint8_t* o[1] = {reinterpret_cast<uint8_t*>(buf.data())};
        const int n = swr_convert(t.swr, o, max, f ? const_cast<const uint8_t**>(f->extended_data) : nullptr, f ? f->nb_samples : 0);
        if (n <= 0) return;
        buf.resize(size_t(n) * 2);
        int64_t at = t.written;
        if (f && f->pts != AV_NOPTS_VALUE) at = std::llround((double(f->pts) * av_q2d(t.tb) - start - in) * RATE);
        size_t skip = 0;
        if (at < t.written) {
            // Före 'in' eller överlapp efter sökning: kasta början.
            skip = size_t(std::min<int64_t>(t.written - at, n));
        } else if (at > t.written + (t.synced ? RATE / 20 : 0) && at - t.written < int64_t(RATE) * 60) {
            t.fifo.resize(t.fifo.size() + size_t(at - t.written) * 2, 0.0f); // hål i ljudet: tystnad
            t.written = at;
        }
        t.synced = true;
        const int64_t limit = lap_samples();
        int64_t keep = int64_t(n) - int64_t(skip);
        if (t.written + keep > limit) keep = std::max<int64_t>(0, limit - t.written);
        if (keep > 0) {
            t.fifo.insert(t.fifo.end(), buf.begin() + ptrdiff_t(skip * 2), buf.begin() + ptrdiff_t((skip + size_t(keep)) * 2));
            t.written += keep;
        }
        if (t.written >= limit) t.done = true;
    }

    void decode(Track& t, const AVPacket* p) {
        if (t.done) return;
        if (avcodec_send_packet(t.dec, p) < 0) return;
        while (avcodec_receive_frame(t.dec, frame) >= 0) push(t, frame);
        if (!p) push(t, nullptr);
    }

    void read_packet() {
        if (wlc2) {
            if (cursor >= index.size()) eof = true;
            else {
                wlc2fmt::Packet p;
                std::string e;
                if (reader.packet(index[cursor++], p, e, false) && !p.bytes.empty() && av_new_packet(pkt, int(p.bytes.size())) >= 0) {
                    std::memcpy(pkt->data, p.bytes.data(), p.bytes.size());
                    pkt->pts = pkt->dts = p.pts;
                    for (auto& t : tracks) if (t.key == int(p.stream_id)) decode(t, pkt);
                    av_packet_unref(pkt);
                }
                io = reader.payload_bytes_read();
            }
        } else if (av_read_frame(fmt, pkt) < 0) {
            eof = true;
        } else {
            if (fmt->pb) io = uint64_t(fmt->pb->bytes_read);
            for (auto& t : tracks) if (t.key == pkt->stream_index) decode(t, pkt);
            av_packet_unref(pkt);
        }
        if (eof) for (auto& t : tracks) { decode(t, nullptr); t.done = true; }
    }

    // offset: så långt in i varvet som läsningen börjar, i sekunder.
    void position_file(double offset) {
        const double target = in + offset;
        if (wlc2) {
            cursor = index.size();
            for (const auto& t : tracks) {
                size_t found = index.size();
                for (size_t i = 0; i < index.size(); ++i) {
                    const auto& ix = reader.index()[index[i]];
                    if (int(ix.stream_id) != t.key) continue;
                    if (found == index.size() || double(ix.pts) * av_q2d(t.tb) - start <= target) found = i; else break;
                }
                cursor = std::min(cursor, found);
            }
        } else if (fmt && !tracks.empty()) {
            const double early = (target + start - 0.1) / av_q2d(tracks[0].tb);
            if (av_seek_frame(fmt, tracks[0].key, int64_t(std::floor(std::max(0.0, early))), AVSEEK_FLAG_BACKWARD) < 0)
                av_seek_frame(fmt, -1, int64_t((target + start) * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
        }
        for (auto& t : tracks) {
            avcodec_flush_buffers(t.dec);
            swr_init(t.swr);
            t.fifo.clear();
            t.written = std::llround(offset * RATE);     // det som kommer före kastas i push()
            t.done = false;
            t.synced = false;
        }
        eof = false;
    }

    // Skriver så mycket som finns klart i alla spår till ringen. false = ringen är full.
    bool flush_to_ring() {
        size_t ready = SIZE_MAX;
        for (const auto& t : tracks) if (!t.done || !t.fifo.empty()) ready = std::min(ready, t.fifo.size() / 2);
        bool all_done = true;
        for (const auto& t : tracks) all_done = all_done && t.done;
        if (all_done) {
            // Spåren kan vara olika långa: ta det längsta, de kortare fylls med tystnad.
            ready = 0;
            for (const auto& t : tracks) ready = std::max(ready, t.fifo.size() / 2);
        }
        if (ready == SIZE_MAX || ready == 0) return true;
        const int64_t space = RING_FRAMES - (wpos.load() - rpos.load());
        const size_t n = size_t(std::min<int64_t>(int64_t(ready), space));
        if (!n) return false;
        int64_t w = wpos.load();
        for (size_t i = 0; i < n; ++i, ++w) {
            float l = 0, r = 0;
            for (const auto& t : tracks)
                if (i < t.fifo.size() / 2) { l += t.fifo[i * 2]; r += t.fifo[i * 2 + 1]; }
            const size_t at = size_t(w % RING_FRAMES) * 2;
            ring[at] = l;
            ring[at + 1] = r;
        }
        for (auto& t : tracks) t.fifo.erase(t.fifo.begin(), t.fifo.begin() + ptrdiff_t(std::min(n, t.fifo.size() / 2) * 2));
        wpos.store(w);
        return n == ready;
    }

    void pad_silence_to_lap() {
        // Ett loopande ljud som är kortare än bilden fylls ut, så att nästa varv startar i takt med bilden.
        const int64_t limit = lap_samples();
        if (limit == INT64_MAX) return;
        for (auto& t : tracks)
            if (t.written < limit && limit - t.written < int64_t(RATE) * 600) {
                t.fifo.resize(t.fifo.size() + size_t(limit - t.written) * 2, 0.0f);
                t.written = limit;
            }
    }

    void worker() {
        while (!quit) {
            if (!flush_to_ring()) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
            bool all_done = true;
            for (const auto& t : tracks) all_done = all_done && t.done;
            bool fifos_empty = true;
            for (const auto& t : tracks) fifos_empty = fifos_empty && t.fifo.empty();
            if (all_done && fifos_empty) {
                if (loops == 0 || lap + 1 < loops) {
                    ++lap;
                    position_file(0);
                    continue;
                }
                ended = true;
                break;
            }
            if (all_done) continue;
            if (wpos.load() - rpos.load() > RING_FRAMES - RATE / 10) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
            read_packet();
            if (eof && (loops == 0 || lap + 1 < loops)) pad_silence_to_lap();
        }
    }

    void stop_thread() {
        quit = true;
        if (thread.joinable()) thread.join();
        quit = false;
    }
};

AudioSource::AudioSource() : d_(new Impl) {}
AudioSource::~AudioSource() {
    d_->quit = true;           // sluta avkoda nu, stäng sedan utan att den som släpper ljudet behöver vänta
    clean_up_later([d = std::shared_ptr<Impl>(std::move(d_))]() mutable { d.reset(); });
}

bool AudioSource::open(const std::string& path, int track, std::string& error) {
    Impl& d = *d_;
    d.path = path;
    const MediaInfo info = probe(path);
    if (!info.error.empty()) { error = info.error; return false; }
    d.duration = info.duration;
    int number = 0;
    auto wanted = [&] { ++number; return track <= 0 || number == track; };
    if (is_wlc2_file(path)) {
        d.wlc2 = true;
        if (!d.reader.open(path, error)) return false;
        double start = 1e30;
        for (const auto& st : d.reader.streams())
            for (const auto& ix : d.reader.index())
                if (ix.stream_id == st.id) { start = std::min(start, double(ix.pts) * st.time_num / st.time_den); break; }
        d.start = start < 1e29 ? start : 0;
        for (const auto& s : d.reader.streams()) {
            if (s.kind != wlc2fmt::Kind::Audio || !wanted()) continue;
            if (AVCodecContext* dec = wlc2ff::open_pcm_decoder(s)) d.add_track(int(s.id), dec, dec->pkt_timebase);
        }
        for (size_t i = 0; i < d.reader.index().size(); ++i)
            for (const auto& t : d.tracks) if (t.key == int(d.reader.index()[i].stream_id)) d.index.push_back(i);
    } else {
        if (avformat_open_input(&d.fmt, path.c_str(), nullptr, nullptr) < 0) { error = "Could not open the file"; return false; }
        const int level = av_log_get_level();
        av_log_set_level(AV_LOG_QUIET);
        avformat_find_stream_info(d.fmt, nullptr);
        av_log_set_level(level);
        if (d.fmt->start_time != AV_NOPTS_VALUE) d.start = double(d.fmt->start_time) / AV_TIME_BASE;
        for (unsigned i = 0; i < d.fmt->nb_streams; ++i) {
            AVStream* st = d.fmt->streams[i];
            st->discard = AVDISCARD_ALL;
            if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || !wanted()) continue;
            const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
            AVCodecContext* dec = codec ? avcodec_alloc_context3(codec) : nullptr;
            if (!dec) continue;
            avcodec_parameters_to_context(dec, st->codecpar);
            dec->pkt_timebase = st->time_base;
            if (avcodec_open2(dec, codec, nullptr) < 0) { avcodec_free_context(&dec); continue; }
            wlc2ff::fix_layout(dec->ch_layout);
            if (d.add_track(int(i), dec, st->time_base)) st->discard = AVDISCARD_DEFAULT;
        }
    }
    if (d.tracks.empty()) { error = "No playable audio track"; return false; }
    return true;
}

int AudioSource::tracks() const { return int(d_->tracks.size()); }

double AudioSource::lap_length() const {
    const double end = d_->out > d_->in ? (d_->duration > 0 ? std::min(d_->out, d_->duration) : d_->out) : d_->duration;
    return std::max(0.0, end - d_->in);
}

void AudioSource::set_range(double in, double out, int loops) {
    d_->in = std::max(0.0, in);
    d_->out = out;
    d_->loops = std::max(0, loops);
}

void AudioSource::prepare(double from) {
    Impl& d = *d_;
    d.stop_thread();
    d.wpos = 0;
    d.rpos = 0;
    d.ended = false;
    const double len = lap_length();
    from = std::max(0.0, from);
    d.lap = len > 0 ? int64_t(from / len) : 0;
    if (d.loops > 0) d.lap = std::min<int64_t>(d.lap, d.loops - 1);
    d.position_file(std::max(0.0, from - double(d.lap) * len));
    d.thread = std::thread([&d] { d.worker(); });
}

bool AudioSource::ready() const {
    return d_->ended || d_->wpos.load() - d_->rpos.load() >= READY_FRAMES;
}

int AudioSource::read(float* out, int frames) {
    Impl& d = *d_;
    const int64_t r = d.rpos.load();
    const int64_t avail = d.wpos.load() - r;
    const int n = int(std::min<int64_t>(avail, frames));
    for (int i = 0; i < n; ++i) {
        const size_t at = size_t((r + i) % RING_FRAMES) * 2;
        out[i * 2] = d.ring[at];
        out[i * 2 + 1] = d.ring[at + 1];
    }
    d.rpos.store(r + n);
    if (n < frames && !d.ended) ++d.under;
    return n;
}

bool AudioSource::finished() const { return d_->ended && d_->wpos.load() == d_->rpos.load(); }
uint64_t AudioSource::underruns() const { return d_->under; }
uint64_t AudioSource::bytes_read() const { return d_->io; }
void AudioSource::stop() { d_->stop_thread(); }

}
