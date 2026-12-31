// Packar upp WLC1 på det nya sättet och jämför med codecens eget, och provar minnet som bilderna delar.
#include "media/frame_memory.h"
#include "media/unpack.h"
#include <cstdio>
#include <cstring>

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

int main() {
    media::Helper helper;
    for (const auto& [w, h, grain] : {std::tuple{1920, 1080, 31}, std::tuple{1920, 1080, 3}, std::tuple{64, 36, 1000}, std::tuple{3840, 2160, 31}}) {
        wlc1::Header head;
        head.depth = 10; head.planes = 3; head.chroma_shift = 1; head.width = uint32_t(w); head.height = uint32_t(h);
        std::vector<uint16_t> px(size_t(w) * size_t(h));
        uint32_t r = 99;
        for (size_t i = 0; i < px.size(); ++i) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; px[i] = uint16_t(200 + i % 500 / 4 + r % uint32_t(grain)) & 1023; }
        const uint8_t* data[4] = {reinterpret_cast<uint8_t*>(px.data()), reinterpret_cast<uint8_t*>(px.data()), reinterpret_cast<uint8_t*>(px.data())};
        const ptrdiff_t stride[4] = {w * 2, w, w};
        std::vector<uint8_t> packet, right;
        CHECK(wlc1::encode(head, data, stride, 2, packet));
        wlc1::Header a, b;
        CHECK(wlc1::unpack(packet.data(), packet.size(), a, right, true));
        media::Wlc1Unpacker u;
        CHECK(u.open(packet.data(), packet.size(), b) && std::memcmp(&a, &b, sizeof a) == 0);
        std::vector<uint8_t> room(right.size() + 80);
        uint8_t* to = room.data() + (64 - (reinterpret_cast<uintptr_t>(room.data()) & 63));
        for (int k = 0; k < 40; ++k) {
            std::memset(to, k, right.size() + 8);
            CHECK(u.unpack(to, k % 2 ? &helper : nullptr) && std::memcmp(to, right.data(), right.size()) == 0 && to[right.size()] == k);
        }
        // Skadade paket ska ge nej, aldrig skriva utanför
        for (size_t n : {size_t(0), size_t(10), size_t(48), packet.size() / 2}) CHECK(!u.open(packet.data(), n, b));
        for (int k = 0; k < 300; ++k) {
            auto bad = packet;
            for (int j = 0; j < 4; ++j) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; bad[k < 150 ? r % std::min<size_t>(bad.size(), 400) : r % bad.size()] ^= uint8_t(r >> 24 | 1); }
            if (u.open(bad.data(), bad.size(), b) && b.raw_size <= right.size()) { to[right.size()] = 7; u.unpack(to, &helper); CHECK(to[right.size()] == 7); }
        }
    }
    {
        media::FrameMemory m;
        CHECK(!m.take(10) && m.wanted() == 0);                 // avstängt
        m.turn_on();
        CHECK(!m.take(10) && m.wanted() == 10 && m.wanted() == 0);
        uint8_t bytes[64];
        m.add({bytes, 64, 1});
        CHECK(!m.take(65) && !m.take(10));                     // för liten, och onödigt stor
        auto a = m.take(40);
        CHECK(a && a->data == bytes && !m.take(40));
        m.written();
        media::FrameMemory::Slab old;
        CHECK(!m.take_unused(100, 10, old));                   // används
        a.reset();
        CHECK(!m.take_unused(105, 10, old) && m.take_unused(111, 10, old) && old.data == bytes && m.everything().empty());
        m.add({bytes, 64, 1});
        std::thread writer([&, s = m.take(40)]() mutable { std::this_thread::sleep_for(std::chrono::milliseconds(50)); std::memset(s->data, 1, 40); m.written(); s.reset(); });
        m.turn_off();
        CHECK(bytes[39] == 1 && !m.take(40));
        writer.join();
    }
    std::puts(failed ? "unpack test failed" : "unpack test ok");
    return failed != 0;
}
