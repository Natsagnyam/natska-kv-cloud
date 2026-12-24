#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace natska::kv::step4 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

struct DiagEvent {
    uint64_t seq;
    uint32_t code; // 1 = page_fault_spike, 2 = io_stall, 3 = crc_trunc
    uint32_t detail;
};

struct alignas(64) DiagRing {
    static constexpr uint32_t kCap  = 16U;
    static constexpr uint32_t kMask = kCap - 1U;

    uint8_t pad_top[124]{};
    uint32_t head{0};
    uint32_t tail{0};
    uint64_t dropped{0};
    uint8_t pad_bot[104]{};
    std::array<DiagEvent, kCap> events{};

    void record(uint32_t code, uint32_t detail) noexcept {
        const uint32_t next = (tail + 1U) & kMask;
        if (next == head) {
            dropped += 1U; // Bounded overwrite/drop: never block hot I/O
            return;
        }
        events[tail] = DiagEvent{tail + 1U, code, detail};
        tail = next;
    }
};

} // namespace natska::kv::step4

int main() {
    using namespace natska::kv::step4;

    static DiagRing diag{};
    for (uint32_t i = 0; i < 64U; ++i) {
        diag.record((i % 3U) + 1U, i);
    }

    require(diag.dropped > 0U, "expected bounded drop counter on overflow");
    require(diag.tail < DiagRing::kCap, "ring index out of bounds");

    std::printf("PASS: systems_diagnostics_test tail=%u dropped=%llu\n",
                diag.tail,
                static_cast<unsigned long long>(diag.dropped));
    return 0;
}
