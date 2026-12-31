#pragma once
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
#if defined(__APPLE__)
#include <pthread.h>
#endif
#endif

namespace media {

// Avkodningens trådar går före det mesta men aldrig före ritloopen och ljudet.
inline void low_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif
}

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

}
