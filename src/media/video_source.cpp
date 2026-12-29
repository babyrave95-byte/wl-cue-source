#include "media/video_source.h"
#include "media/cleanup.h"
#include "wlc.h"
#include "wlc2_ffmpeg.h"
#include "wlc2_stream.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/pixdesc.h>
#include <libavutil/imgutils.h>
}

#if defined(__APPLE__)
#include <pthread.h>
#endif
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace media {

namespace {

// Läser WLC1-paket (ofta 5–15 MB per 4K-bild) på bestämda positioner i filen.
// FFmpegs vanliga läsning allokerar ett nytt paket per bild och går via filcachen, vilket med många lager samtidigt
// räckte till ungefär halva diskens hastighet. Här:
//  - läses paketet i en buffert som återanvänds,
//  - på Windows och Mac utan filcachen (disken skriver direkt i bufferten, en kopiering mindre genom arbetsminnet),
//  - och nästa paket kan förhämtas medan det här packas upp, så att disken inte står still emellan.
class RawFile {
public:
    RawFile() = default;
    RawFile(const RawFile&) = delete;
    RawFile& operator=(const RawFile&) = delete;
    ~RawFile() { close(); }

    bool open(const std::string& utf8_path) {
        close();
#if defined(_WIN32)
        const int n = MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, nullptr, 0);
        if (n <= 0) return false;
        std::wstring w(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, w.data(), n);
        const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
        h_ = CreateFileW(w.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING, nullptr);
        unbuffered_ = h_ != INVALID_HANDLE_VALUE;
        if (!unbuffered_)
            h_ = CreateFileW(w.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) return false;
        for (Slot& s : slots_) s.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return true;
#else
        fd_ = ::open(utf8_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) return false;
#if defined(__APPLE__)
        unbuffered_ = ::fcntl(fd_, F_NOCACHE, 1) == 0;
#endif
        quit_ = false;
        reader_ = std::thread([this] { work(); });
        return true;
#endif
    }

    void close() {
#if defined(_WIN32)
        if (h_ != INVALID_HANDLE_VALUE) {
            cancel();
            CloseHandle(h_);
        }
        h_ = INVALID_HANDLE_VALUE;
        for (Slot& s : slots_) {
            if (s.ov.hEvent) CloseHandle(s.ov.hEvent);
            s.ov.hEvent = nullptr;
        }
#else
        if (reader_.joinable()) {
            { std::lock_guard<std::mutex> l(m_); quit_ = true; }
            cv_.notify_all();
            reader_.join();
        }
        for (Slot& s : slots_) { s.pending = false; s.pos = -1; }
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
#endif
    }

    // Paketet på 'pos' med storleken 'size'. Pekaren gäller till nästa anrop av read_packet. nullptr = läsfel.
    const uint8_t* read_packet(int64_t pos, size_t size) {
#if defined(_WIN32)
        Slot* hit = nullptr;
        for (Slot& s : slots_)
            if (s.pending && s.pos == pos && s.size == size) hit = &s;
        if (!hit) {
            cancel();
            hit = &slots_[0];
            if (!start(*hit, pos, size)) return nullptr;
        }
        const uint8_t* data = finish(*hit);
        current_ = int(hit - slots_);
        return data;
#else
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return !busy_ && !slots_[0].pending && !slots_[1].pending; });
        int hit = -1;
        for (int i = 0; i < 2; ++i) if (slots_[i].pos == pos && slots_[i].size == size && slots_[i].data) hit = i;
        l.unlock();                      // läsaren vilar tills nästa prefetch
        if (hit < 0) {
            hit = current_ ^ 1;
            slots_[hit].pos = pos;
            slots_[hit].size = size;
            load(slots_[hit]);
        }
        current_ = hit;
        slots_[hit].pos = -1;
        return slots_[hit].data;
#endif
    }

    // Börjar läsa nästa paket i bakgrunden (en hint: read_packet läser ändå rätt paket om något annat efterfrågas).
    void prefetch(int64_t pos, size_t size) {
#if defined(_WIN32)
        Slot& s = slots_[current_ ^ 1];
        if (s.pending) return;
        start(s, pos, size);
#else
        {
            std::lock_guard<std::mutex> l(m_);
            Slot& s = slots_[current_ ^ 1];
            s.pos = pos;
            s.size = size;
            s.data = nullptr;
            s.pending = true;
        }
        cv_.notify_all();
#endif
    }

private:
    struct Slot {
        std::vector<uint8_t> mem;
        int64_t pos = -1;
        size_t size = 0;
        bool pending = false;
        uint8_t* data = nullptr;   // paketets början i mem
#if defined(_WIN32)
        OVERLAPPED ov{};
        DWORD span = 0;            // så mycket som läses (hela sektorer utan filcachen)
#endif
    };
    Slot slots_[2];
    int current_ = 0;

#if defined(_WIN32)
    bool start(Slot& s, int64_t pos, size_t size) {
        constexpr int64_t SECTOR = 4096;
        int64_t first = pos;
        size_t span = size;
        if (unbuffered_) {
            // Utan filcachen måste position, längd och minnesadress vara hela sektorer: läs ett utrundat område.
            first = pos & ~(SECTOR - 1);
            span = size_t(((pos + int64_t(size) + SECTOR - 1) & ~(SECTOR - 1)) - first);
        }
        if (span > 0x7fffffffu) return false;
        if (s.mem.size() < span + size_t(SECTOR)) s.mem.resize(span + size_t(SECTOR));
        uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(s.mem.data()) + SECTOR - 1) & ~uintptr_t(SECTOR - 1));
        s.data = base + (pos - first);
        s.span = DWORD(span);
        s.pos = pos;
        s.size = size;
        HANDLE ev = s.ov.hEvent;
        s.ov = OVERLAPPED{};
        s.ov.hEvent = ev;
        s.ov.Offset = DWORD(uint64_t(first) & 0xffffffffu);
        s.ov.OffsetHigh = DWORD(uint64_t(first) >> 32);
        ResetEvent(ev);
        if (!ReadFile(h_, base, s.span, nullptr, &s.ov) && GetLastError() != ERROR_IO_PENDING) return false;
        s.pending = true;
        return true;
    }

    const uint8_t* finish(Slot& s) {
        DWORD got = 0;
        const BOOL ok = GetOverlappedResult(h_, &s.ov, &got, TRUE);
        s.pending = false;
        // Vid filens slut läses färre byte än det utrundade området; själva paketet måste finnas med.
        const size_t needed = size_t(s.data - reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(s.mem.data()) + 4095) & ~uintptr_t(4095))) + s.size;
        if (!ok || got < needed) return nullptr;
        return s.data;
    }

    void cancel() {
        for (Slot& s : slots_) {
            if (!s.pending) continue;
            CancelIoEx(h_, &s.ov);
            DWORD got = 0;
            GetOverlappedResult(h_, &s.ov, &got, TRUE);
            s.pending = false;
        }
    }

    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    // Läser in platsens paket. Utan filcachen läses hela minnessidor, som på Windows.
    void load(Slot& s) {
        constexpr int64_t PAGE = 16384;
        const int64_t first = unbuffered_ ? s.pos & ~(PAGE - 1) : s.pos;
        const size_t needed = size_t(s.pos - first) + s.size;
        const size_t span = unbuffered_ ? (needed + size_t(PAGE) - 1) & ~size_t(PAGE - 1) : needed;
        if (s.mem.size() < span + size_t(PAGE)) s.mem.resize(span + size_t(PAGE));
        uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(s.mem.data()) + PAGE - 1) & ~uintptr_t(PAGE - 1));
        size_t got = 0;
        while (got < needed) {
            const ssize_t n = ::pread(fd_, base + got, span - got, off_t(first) + off_t(got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += size_t(n);
        }
        s.data = got >= needed ? base + (s.pos - first) : nullptr;
    }

    void work() {
        std::unique_lock<std::mutex> l(m_);
        for (;;) {
            cv_.wait(l, [this] { return quit_ || slots_[0].pending || slots_[1].pending; });
            if (quit_) return;
            Slot& s = slots_[slots_[0].pending ? 0 : 1];
            busy_ = true;
            l.unlock();
            load(s);
            l.lock();
            s.pending = busy_ = false;
            cv_.notify_all();
        }
    }

    int fd_ = -1;
    std::thread reader_;                 // hämtar nästa paket medan det förra packas upp
    std::mutex m_;
    std::condition_variable cv_;
    bool busy_ = false, quit_ = false;
#endif
    bool unbuffered_ = false;
};

// En bild i filens index (WLC1 är bara nyckelbilder, så varje bild kan läsas för sig).
struct IndexEntry {
    int64_t pos = 0, ts = 0;
    int size = 0;
};
constexpr size_t QUEUE = 8;

void low_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif
}
enum class DecodeResult { Ok, End, Failed };

// Byte-buffertar som återanvänds mellan bilderna. En 4K-bild i WLC1 är cirka 9 MB: en ny allokering per bild
// låter Windows nollställa och mappa nytt minne hela tiden (flera GB/s med många lager), vilket tar processortid
// från både avkodningen och ritloopen.
struct BytePool {
    std::mutex m;
    std::vector<std::vector<uint8_t>> free;
    std::vector<uint8_t> take() {
        std::lock_guard<std::mutex> l(m);
        if (free.empty()) return {};
        std::vector<uint8_t> v = std::move(free.back());
        free.pop_back();
        return v;
    }
    void give(std::vector<uint8_t>&& v) {
        if (v.capacity() == 0) return;
        std::lock_guard<std::mutex> l(m);
        if (free.size() < 4) free.push_back(std::move(v));
    }
};

// En ny bild vars byte-buffert lämnas tillbaka till poolen när den sista användaren släpper bilden.
FramePtr pooled_frame(const std::shared_ptr<BytePool>& pool) {
    VideoFrame* f = new VideoFrame;
    f->bytes = pool->take();
    return FramePtr(f, [pool](VideoFrame* p) {
        pool->give(std::move(p->bytes));
        delete p;
    });
}

bool describe_planes(VideoFrame& out, AVPixelFormat fmt, uint8_t* const data[4], const int stride[4]) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmt);
    if (!d || (d->flags & (AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BAYER | AV_PIX_FMT_FLAG_HWACCEL))) return false;
    const bool rgb = (d->flags & AV_PIX_FMT_FLAG_RGB) != 0;
    out.has_alpha = (d->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
    out.depth = d->comp[0].depth;
    out.planes.clear();
    if (fmt == AV_PIX_FMT_RGBA || fmt == AV_PIX_FMT_RGB24) {
        out.kind = PictureKind::RGBA;
        out.planes.push_back({data[0], out.width, out.height, stride[0], fmt == AV_PIX_FMT_RGBA ? 4 : 3, 1});
        return true;
    }
    if (d->nb_components < 3 || av_pix_fmt_count_planes(fmt) != d->nb_components) return false;
    const int bytes = out.depth > 8 ? 2 : 1;
    for (int i = 0; i < d->nb_components; ++i) {
        if (d->comp[i].shift || d->comp[i].step != bytes || d->comp[i].depth != out.depth) return false;
        const bool chroma = !rgb && (i == 1 || i == 2);
        out.planes.push_back({data[i], AV_CEIL_RSHIFT(out.width, chroma ? d->log2_chroma_w : 0),
                              AV_CEIL_RSHIFT(out.height, chroma ? d->log2_chroma_h : 0), stride[i], 1, bytes});
    }
    out.kind = rgb ? PictureKind::GBR : PictureKind::YUV;
    out.chroma_left = !rgb && d->log2_chroma_w == 1;
    return true;
}

void set_color(VideoFrame& out, AVColorSpace cs, AVColorRange range, AVChromaLocation loc) {
    out.matrix = wlc2ff::effective_matrix(cs, out.height);
    out.full_range = range == AVCOL_RANGE_JPEG;
    if (loc == AVCHROMA_LOC_CENTER || loc == AVCHROMA_LOC_TOP || loc == AVCHROMA_LOC_BOTTOM) out.chroma_left = false;
}

bool is_full_range_format(int f) {
    return f == AV_PIX_FMT_YUVJ420P || f == AV_PIX_FMT_YUVJ422P || f == AV_PIX_FMT_YUVJ444P;
}
}

struct VideoSource::Impl {
    MediaInfo info;
    std::string path;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    AVPacket* pkt = av_packet_alloc();
    SwsContext* sws = nullptr;
    int sws_key[3] = {0, 0, -1};
    int stream = -1;
    bool is_wlc1 = false, is_notchlc = false, is_wlc2 = false, draining = false;
    std::vector<uint8_t> notch_buffer;
    // WLC1: paketen läses direkt ur filen efter indexet (se RawFile).
    RawFile raw;
    std::vector<IndexEntry> wlc1_index;
    size_t wlc1_cursor = 0;
    uint64_t raw_bytes = 0;
    wlc2fmt::StreamReader reader;
    wlc2fmt::Stream wlc2_video;
    size_t cursor = 0;
    double start_sec = 0;      // filens gemensamma nollpunkt
    double decoded_until = 0;

    double in = 0, out = 0;    // spelområde (out = 0: till slutet)
    int loops = 1;
    int64_t lap = 0;

    std::mutex media_mtx, queue_mtx;
    std::thread thread;
    std::atomic<bool> quit{false};
    std::deque<FramePtr> queue;
    std::shared_ptr<BytePool> pool = std::make_shared<BytePool>();
    bool end = false;          // alla varv avkodade (queue_mtx)
    FramePtr first, shown;
    std::atomic<uint64_t> presented{0}, dropped{0}, io_bytes{0};
    std::atomic<double> playhead{-1}; // senaste tiden frame_at frågade efter (-1: inte börjat)
    double last_at = 0;        // sista bildens slut, sekunder från cuens start

    ~Impl() {
        stop_thread();
        close();
        av_packet_free(&pkt);
    }

    void close() {
        if (sws) { sws_freeContext(sws); sws = nullptr; }
        if (dec) avcodec_free_context(&dec);
        if (fmt) avformat_close_input(&fmt);
        reader.close();
        raw.close();
        wlc1_index.clear();
    }

    double lap_len() const {
        const double end_sec = out > in ? std::min(out, info.duration > 0 ? info.duration : out) : info.duration;
        return std::max(0.0, end_sec - in);
    }

    bool picture_from_avframe(std::shared_ptr<AVFrame> f, VideoFrame& o) {
        o.width = f->width;
        o.height = f->height;
        const auto pf = static_cast<AVPixelFormat>(f->format);
        if (describe_planes(o, pf, f->data, f->linesize)) {
            set_color(o, f->colorspace, is_full_range_format(pf) ? AVCOL_RANGE_JPEG : f->color_range, f->chroma_location);
            o.av = std::move(f);
            return true;
        }
        // Ovanliga format (t.ex. NV12, paletter): konvertera på processorn med rätt färgmatris.
        if (!sws || sws_key[0] != f->width || sws_key[1] != f->height || sws_key[2] != f->format) {
            if (sws) sws_freeContext(sws);
            sws = sws_getContext(f->width, f->height, pf, f->width, f->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!sws) return false;
            const int* coef = sws_getCoefficients(wlc2ff::effective_matrix(f->colorspace, f->height));
            sws_setColorspaceDetails(sws, coef, f->color_range == AVCOL_RANGE_JPEG, coef, 1, 0, 1 << 16, 1 << 16);
            sws_key[0] = f->width; sws_key[1] = f->height; sws_key[2] = f->format;
        }
        o.bytes.resize(size_t(o.width) * o.height * 4);
        uint8_t* dst[4] = {o.bytes.data()};
        int lines[4] = {o.width * 4};
        if (sws_scale(sws, f->data, f->linesize, 0, f->height, dst, lines) != f->height) return false;
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(pf);
        const bool alpha = d && (d->flags & AV_PIX_FMT_FLAG_ALPHA);
        if (!describe_planes(o, AV_PIX_FMT_RGBA, dst, lines)) return false;
        o.has_alpha = alpha;
        return true;
    }

    // Avkodar nästa bild. Anroparen håller media_mtx.
    DecodeResult decode_next(VideoFrame& o) {
        // Behåll byte-bufferten (återanvänd från poolen), nollställ resten.
        std::vector<uint8_t> keep = std::move(o.bytes);
        o = VideoFrame{};
        o.bytes = std::move(keep);
        const double frame_sec = 1.0 / std::max(1.0, info.fps > 0 ? info.fps : 30.0);
        auto finish = [&](int64_t pts, int64_t duration, AVRational tb) {
            o.pts = pts == AV_NOPTS_VALUE ? decoded_until : double(pts) * av_q2d(tb) - start_sec;
            o.duration = duration > 0 ? double(duration) * av_q2d(tb) : frame_sec;
            decoded_until = o.pts + o.duration;
            return DecodeResult::Ok;
        };
        if (is_wlc2) {
            const auto& index = reader.index();
            const auto& v = wlc2_video;
            while (cursor < index.size() && index[cursor].stream_id != v.id) ++cursor;
            if (cursor >= index.size()) return DecodeResult::End;
            wlc2fmt::Packet packet;
            std::string error;
            if (!reader.packet(cursor++, packet, error, false)) { std::cerr << "WLC2: " << error << "\n"; return DecodeResult::Failed; }
            io_bytes = reader.payload_bytes_read();
            o.width = int(v.width);
            o.height = int(v.height);
            o.bytes = std::move(packet.bytes);
            uint8_t* data[4] = {};
            int stride[4] = {};
            size_t offset = 0;
            for (size_t i = 0; i < v.planes.size() && i < 4; ++i) {
                data[i] = o.bytes.data() + offset;
                stride[i] = int(v.planes[i].row_bytes);
                offset += size_t(v.planes[i].row_bytes) * v.planes[i].height;
            }
            if (offset != o.bytes.size() || !describe_planes(o, wlc2ff::to_av(v.pixel), data, stride)) return DecodeResult::Failed;
            for (size_t i = 0; i < o.planes.size(); ++i) {
                const auto& p = o.planes[i];
                if (i >= v.planes.size() || p.height > int(v.planes[i].height) || p.width * p.components * p.bytes_per_sample > p.stride) return DecodeResult::Failed;
            }
            set_color(o, AVColorSpace(v.color.matrix), AVColorRange(v.color.range), AVChromaLocation(v.color.chroma_location));
            return finish(packet.pts, packet.duration, AVRational{int(v.time_num), int(v.time_den)});
        }
        if (!fmt || stream < 0) return DecodeResult::Failed;
        const AVRational tb = fmt->streams[stream]->time_base;
        // Ett paket i WLC-spåret: WLC1 (avkodas på grafikkortet) eller äldre WLC (avkodas här till RGBA).
        auto wlc_packet = [&](const uint8_t* data, size_t size, int64_t pts, int64_t dur) {
            if (wlc1::is_packet(data, size)) {
                if (!wlc1::unpack(data, size, o.wlc1, o.bytes, false)) return DecodeResult::Failed;
                o.width = int(o.wlc1.width);
                o.height = int(o.wlc1.height);
                o.is_wlc1_buffer = true;
                uint8_t* none[4] = {};
                const int stride[4] = {};
                if (!describe_planes(o, wlc1ff::to_av(o.wlc1), none, stride)) return DecodeResult::Failed;
                set_color(o, AVColorSpace(o.wlc1.matrix), AVColorRange(o.wlc1.range), AVChromaLocation(o.wlc1.chroma_location));
                return finish(pts, dur, tb);
            }
            wlc::FrameHeader h{};
            if (!wlc::decode_frame_to_rgba(data, size, h, o.bytes)) return DecodeResult::Failed;
            o.width = int(h.width);
            o.height = int(h.height);
            uint8_t* rgba[4] = {o.bytes.data()};
            const int stride[4] = {o.width * 4};
            describe_planes(o, AV_PIX_FMT_RGBA, rgba, stride);
            o.has_alpha = (h.flags & wlc::FLAG_HAS_ALPHA) != 0;
            return finish(pts, dur, tb);
        };
        if (is_wlc1 && !wlc1_index.empty()) {
            if (wlc1_cursor >= wlc1_index.size()) return DecodeResult::End;
            const size_t at = wlc1_cursor++;
            const IndexEntry& e = wlc1_index[at];
            const uint8_t* data = raw.read_packet(e.pos, size_t(e.size));
            if (!data) return DecodeResult::Failed;
            // Nästa paket läses från disken medan det här packas upp.
            if (at + 1 < wlc1_index.size()) raw.prefetch(wlc1_index[at + 1].pos, size_t(wlc1_index[at + 1].size));
            raw_bytes += uint64_t(e.size);
            io_bytes = raw_bytes;
            const int64_t dur = at + 1 < wlc1_index.size() ? wlc1_index[at + 1].ts - e.ts : 0;
            return wlc_packet(data, size_t(e.size), e.ts, dur);
        }
        for (;;) {
            if (dec) {
                std::shared_ptr<AVFrame> f(av_frame_alloc(), [](AVFrame* p) { av_frame_free(&p); });
                const int r = avcodec_receive_frame(dec, f.get());
                if (r >= 0) {
                    const int64_t pts = f->best_effort_timestamp, dur = f->duration;
                    return picture_from_avframe(std::move(f), o) ? finish(pts, dur, tb) : DecodeResult::Failed;
                }
                if (r == AVERROR_EOF || draining) return DecodeResult::End;
            }
            const int r = av_read_frame(fmt, pkt);
            if (r < 0) {
                if (!dec) return DecodeResult::End;
                draining = true;
                avcodec_send_packet(dec, nullptr);
                continue;
            }
            if (fmt->pb) io_bytes = uint64_t(fmt->pb->bytes_read);
            if (pkt->stream_index != stream) { av_packet_unref(pkt); continue; }
            if (is_notchlc) {
                std::shared_ptr<AVFrame> f(av_frame_alloc(), [](AVFrame* p) { av_frame_free(&p); });
                const bool ok = f && notchff::decode(*pkt, notch_buffer, *f);
                const int64_t pts = pkt->pts, dur = pkt->duration;
                av_packet_unref(pkt);
                return ok && picture_from_avframe(std::move(f), o) ? finish(pts, dur, tb) : DecodeResult::Failed;
            }
            if (!is_wlc1) {
                avcodec_send_packet(dec, pkt);
                av_packet_unref(pkt);
                continue;
            }
            const DecodeResult res = wlc_packet(pkt->data, size_t(pkt->size), pkt->pts, pkt->duration);
            av_packet_unref(pkt);
            return res;
        }
    }

    // Till filens första bild. En vanlig sökning dit kan misslyckas eller hamna på en senare bild som inte går att avkoda
    // utan den första: i MP4 med två bilder på samma tid först (bl.a. från VLC), och i MPEG-TS.
    // false = tiden är inte början, eller formatet behöver inget särskilt.
    bool seek_first(int64_t ts) {
        const char* name = fmt->iformat ? fmt->iformat->name : "";
        if (std::strstr(name, "mov")) {
            const AVIndexEntry* head = avformat_index_get_entry(fmt->streams[stream], 0);
            return head && head->timestamp != AV_NOPTS_VALUE && ts <= head->timestamp &&
                   av_seek_frame(fmt, stream, head->timestamp - 1, AVSEEK_FLAG_BACKWARD) >= 0;
        }
        const int64_t start = fmt->streams[stream]->start_time;
        return std::strcmp(name, "mpegts") == 0 && start != AV_NOPTS_VALUE && ts <= start &&
               av_seek_frame(fmt, stream, 0, AVSEEK_FLAG_BYTE) >= 0;
    }

    void seek_file(double sec) {
        if (is_wlc2) {
            const auto& v = wlc2_video;
            const int64_t pts = int64_t(std::floor((sec + start_sec) * v.time_den / v.time_num + 1e-6));
            cursor = reader.seek_pts(v.id, pts);
        } else if (is_wlc1 && !wlc1_index.empty()) {
            // Sista bilden som börjar på eller före 'sec' (alla WLC1-bilder är nyckelbilder).
            const AVRational tb = fmt->streams[stream]->time_base;
            const int64_t ts = int64_t(std::floor((sec + start_sec) / av_q2d(tb) + 1e-6));
            auto it = std::upper_bound(wlc1_index.begin(), wlc1_index.end(), ts,
                                       [](int64_t v, const IndexEntry& e) { return v < e.ts; });
            wlc1_cursor = it == wlc1_index.begin() ? 0 : size_t(it - wlc1_index.begin()) - 1;
        } else if (fmt) {
            const AVStream* st = fmt->streams[stream];
            const int64_t ts = int64_t((sec + start_sec) / av_q2d(st->time_base));
            if (!seek_first(ts) && av_seek_frame(fmt, stream, ts, AVSEEK_FLAG_BACKWARD) < 0)
                avformat_seek_file(fmt, stream, INT64_MIN, ts, INT64_MAX, 0);
            if (dec) avcodec_flush_buffers(dec);
            draining = false;
        }
        decoded_until = sec;
    }

    bool open_wlc2(std::string& error) {
        if (!reader.open(path, error)) return false;
        const wlc2fmt::Stream* video = nullptr;
        for (const auto& st : reader.streams()) if (st.kind == wlc2fmt::Kind::Video) { video = &st; break; }
        if (!video) { error = "No video stream"; return false; }
        wlc2_video = *video;
        is_wlc2 = true;
        double start = 1e30;
        for (const auto& st : reader.streams())
            for (const auto& ix : reader.index())
                if (ix.stream_id == st.id) { start = std::min(start, double(ix.pts) * st.time_num / st.time_den); break; }
        start_sec = start < 1e29 ? start : 0;
        return true;
    }

    // Indexet för direktläsningen av WLC1. Saknas eller ser det konstigt ut läses filen med FFmpeg som vanligt.
    void build_wlc1_index(AVStream* st) {
        wlc1_index.clear();
        wlc1_cursor = 0;
        const int n = avformat_index_get_entries_count(st);
        if (n <= 0 || !raw.open(path)) return;
        wlc1_index.reserve(size_t(n));
        for (int i = 0; i < n; ++i) {
            const AVIndexEntry* e = avformat_index_get_entry(st, i);
            if (!e || e->size <= 0 || e->pos < 0 || e->timestamp == AV_NOPTS_VALUE || (e->flags & AVINDEX_DISCARD_FRAME) ||
                (!wlc1_index.empty() && e->timestamp <= wlc1_index.back().ts)) {
                wlc1_index.clear();
                raw.close();
                return;
            }
            wlc1_index.push_back({e->pos, e->timestamp, e->size});
        }
    }

    bool open_ffmpeg(std::string& error) {
        if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) { error = "Could not open file"; return false; }
        const int level = av_log_get_level();
        av_log_set_level(AV_LOG_QUIET);
        avformat_find_stream_info(fmt, nullptr);
        av_log_set_level(level);
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            AVStream* st = fmt->streams[i];
            const bool w1 = st->codecpar->codec_tag == wlc::FOURCC_WLC1;
            if (stream < 0 && (w1 || st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) && !(st->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
                stream = int(i);
                is_wlc1 = w1;
            } else {
                st->discard = AVDISCARD_ALL; // ljudet läses av AudioSource
            }
        }
        if (stream < 0) { error = "No video stream found"; return false; }
        AVStream* st = fmt->streams[stream];
        if (fmt->start_time != AV_NOPTS_VALUE && info.kind != FileKind::Image) start_sec = double(fmt->start_time) / AV_TIME_BASE;
        if (is_wlc1) {
            build_wlc1_index(st);
            return true;
        }
        if (st->codecpar->codec_id == AV_CODEC_ID_NOTCHLC) { is_notchlc = true; return true; }
        const AVCodec* c = avcodec_find_decoder(st->codecpar->codec_id);
        if (!c) { error = "No decoder for this video codec"; return false; }
        dec = avcodec_alloc_context3(c);
        avcodec_parameters_to_context(dec, st->codecpar);
        dec->pkt_timebase = st->time_base;
        dec->thread_count = light ? 1 : 0;
        if (light) dec->skip_frame = AVDISCARD_NONREF;
        if (avcodec_open2(dec, c, nullptr) < 0) { error = "Could not open decoder"; return false; }
        return true;
    }

    void stop_thread() {
        quit = true;
        if (thread.joinable()) thread.join();
        quit = false;
    }

    // WLC1 har bara nyckelbilder: ligger läsningen efter uppspelningen hoppar vi direkt till bilden som behövs nu,
    // i stället för att läsa bilder från disken som ändå skulle kastas. Annars äter de bandbredden som behövs
    // för att komma ikapp, och med många lager nära diskens gräns kommer man aldrig ikapp.
    void skip_late_wlc1() {
        if (!is_wlc1 || wlc1_index.empty() || wlc1_cursor >= wlc1_index.size()) return;
        const double t = playhead.load();
        if (t < 0) return;
        const double tb = av_q2d(fmt->streams[stream]->time_base);
        const double len = lap_len();
        auto pts_of = [&](size_t i) { return double(wlc1_index[i].ts) * tb - start_sec; };
        auto at_of = [&](size_t i) { return std::max(0.0, pts_of(i) - in) + double(lap) * len; };
        if (at_of(wlc1_cursor) >= t) return; // inte efter
        // Sikta lite framåt: bilden ska hinna läsas och laddas upp innan den visas.
        constexpr double LEAD = 0.04;
        size_t target = wlc1_cursor;
        while (target + 1 < wlc1_index.size() && at_of(target + 1) <= t + LEAD &&
               !(len > 0 && pts_of(target + 1) >= in + len - 1e-6))
            ++target;
        dropped += target - wlc1_cursor;
        wlc1_cursor = target;
    }

    void worker() {
        if (light) low_priority();
        bool rewound = true; // första bilden efter en sökning: hoppa fram till 'in'
        while (!quit) {
            bool room, ended;
            {
                std::lock_guard<std::mutex> q(queue_mtx);
                room = queue.size() < (light ? 1 : QUEUE);
                ended = end;
            }
            if (!room || ended) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); continue; }
            std::lock_guard<std::mutex> lock(media_mtx);
            auto frame = pooled_frame(pool);
            skip_late_wlc1();
            const DecodeResult r = decode_next(*frame);
            const double len = lap_len();
            const bool past_out = r == DecodeResult::Ok && len > 0 && frame->pts >= in + len - 1e-6;
            if (r == DecodeResult::Ok && !past_out) {
                // H.264 och liknande börjar vid nyckelbilden före 'in': kasta bilderna före.
                if (frame->pts + frame->duration <= in + (lap == first_lap ? first_offset : 0) + 1e-6) continue;
                frame->at = std::max(0.0, frame->pts - in) + double(lap) * len;
                rewound = false;
                std::lock_guard<std::mutex> q(queue_mtx);
                queue.push_back(std::move(frame));
            } else if (r == DecodeResult::End || past_out) {
                if ((loops == 0 || lap + 1 < loops) && !rewound && len > 0) {
                    ++lap;
                    seek_file(in);
                    rewound = true;
                } else {
                    std::lock_guard<std::mutex> q(queue_mtx);
                    end = true;
                }
            }
            // Failed: hoppa över den skadade bilden.
        }
    }

    bool light = false;
    int64_t first_lap = 0;               // där uppspelningen börjar
    double first_offset = 0;

    void start_thread(double from) {
        stop_thread();
        {
            std::lock_guard<std::mutex> lock(media_mtx);
            std::lock_guard<std::mutex> q(queue_mtx);
            queue.clear();
            end = false;
            const double len = lap_len();
            from = std::max(0.0, from);
            first_lap = len > 0 ? int64_t(from / len) : 0;
            if (loops > 0) first_lap = std::min<int64_t>(first_lap, loops - 1);
            first_offset = std::max(0.0, from - double(first_lap) * len);
            lap = decltype(lap)(first_lap);
            last_at = 0;
            shown.reset();
            playhead = -1;
            seek_file(in + first_offset);
        }
        thread = std::thread([this] { worker(); });
    }
};

VideoSource::VideoSource() : d_(new Impl) {}
VideoSource::~VideoSource() {
    d_->quit = true;           // sluta avkoda nu, stäng sedan utan att ritloopen behöver vänta
    clean_up_later([d = std::shared_ptr<Impl>(std::move(d_))]() mutable { d.reset(); });
}

bool VideoSource::open(const std::string& path, std::string& error) {
    Impl& d = *d_;
    d.path = path;
    d.info = probe(path);
    if (!d.info.error.empty()) { error = d.info.error; return false; }
    if (d.info.kind != FileKind::Video && d.info.kind != FileKind::Image) { error = "The file has no picture"; return false; }
    const bool ok = is_wlc2_file(path) ? d.open_wlc2(error) : d.open_ffmpeg(error);
    if (!ok) { d.close(); return false; }
    std::lock_guard<std::mutex> lock(d.media_mtx);
    auto f = std::make_shared<VideoFrame>();
    DecodeResult r;
    while ((r = d.decode_next(*f)) == DecodeResult::Failed) {}
    if (r != DecodeResult::Ok) { error = "No video frame could be decoded"; d.close(); return false; }
    if (d.info.width <= 0) { d.info.width = f->width; d.info.height = f->height; }
    if (f->is_wlc1_buffer) d.info.bit_depth = f->wlc1.depth;
    d.info.has_alpha = d.info.has_alpha || f->has_alpha;
    d.first = std::move(f);
    if (d.info.kind == FileKind::Image) d.close(); // stillbild: en bild räcker
    return true;
}

void VideoSource::set_light() { d_->light = true; }
const MediaInfo& VideoSource::info() const { return d_->info; }
bool VideoSource::is_still() const { return d_->info.kind == FileKind::Image; }

void VideoSource::set_range(double in, double out, int loops) {
    std::lock_guard<std::mutex> lock(d_->media_mtx);
    d_->in = std::max(0.0, in);
    d_->out = out;
    d_->loops = std::max(0, loops);
}

double VideoSource::lap_length() const { return d_->lap_len(); }

void VideoSource::prepare(double from) {
    if (is_still()) return;
    d_->start_thread(from);
}

bool VideoSource::ready() const {
    if (is_still()) return true;
    std::lock_guard<std::mutex> q(d_->queue_mtx);
    return d_->end || d_->queue.size() >= QUEUE - 2;
}

FramePtr VideoSource::frame_at(double t) {
    Impl& d = *d_;
    if (is_still()) {
        if (d.shown) return nullptr;
        d.shown = d.first;
        ++d.presented;
        return d.shown;
    }
    d.playhead = t;
    FramePtr next;
    {
        std::lock_guard<std::mutex> q(d.queue_mtx);
        while (!d.queue.empty() && d.queue.front()->at <= t + 0.004) {
            // Klockan följer ljudkortet och hoppar några millisekunder. Går utgången i filmens egen takt (t.ex. bara NDI)
            // skulle två bilder ibland bli aktuella samtidigt och ibland ingen. Har den andra just blivit aktuell
            // får den vänta till nästa gång, i stället för att den första hoppas över.
            if (next && t + 0.004 - d.queue.front()->at < std::min(0.010, next->duration / 2)) break;
            if (next) ++d.dropped;
            next = std::move(d.queue.front());
            d.queue.pop_front();
        }
    }
    if (!next) return nullptr;
    d.last_at = next->at + next->duration;
    ++d.presented;
    d.shown = next;
    return next;
}

FramePtr VideoSource::poster() const { return d_->first; }

bool VideoSource::finished(double t) const {
    Impl& d = *d_;
    if (is_still()) return false;
    std::lock_guard<std::mutex> q(d.queue_mtx);
    return d.end && d.queue.empty() && t >= d.last_at;
}

void VideoSource::stop() { d_->stop_thread(); }

VideoStats VideoSource::stats() const {
    VideoStats s;
    s.presented = d_->presented;
    s.dropped = d_->dropped;
    s.bytes_read = d_->io_bytes;
    s.queue_capacity = int(QUEUE);
    std::lock_guard<std::mutex> q(d_->queue_mtx);
    s.queued = int(d_->queue.size());
    return s;
}

}
