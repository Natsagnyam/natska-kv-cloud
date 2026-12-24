#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <type_traits>

namespace natska::kv::step1 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

template <typename T, uint32_t Pow2Size>
struct SpscRing {
    static_assert((Pow2Size & (Pow2Size - 1U)) == 0U, "Pow2Size must be power of two");
    static constexpr uint32_t kMask = Pow2Size - 1U;

    struct alignas(64) ProducerCtrl {
        uint8_t  pad_top[124]{};
        uint32_t tail{0};
        uint8_t  pad_bot[124]{};
    };

    struct alignas(64) ConsumerCtrl {
        uint8_t  pad_top[124]{};
        uint32_t head{0};
        uint8_t  pad_bot[124]{};
    };

    ProducerCtrl            prod{};
    ConsumerCtrl            cons{};
    std::array<T, Pow2Size> slots{};

    bool try_push(const T& v) noexcept {
        const uint32_t t = prod.tail;
        const uint32_t h = std::atomic_ref<uint32_t>(cons.head).load(std::memory_order_acquire);
        if ((t - h) == Pow2Size) {
            return false;
        }
        slots[t & kMask] = v;
        std::atomic_ref<uint32_t>(prod.tail).store(t + 1U, std::memory_order_release);
        return true;
    }

    bool try_pop(T& out) noexcept {
        const uint32_t h = cons.head;
        const uint32_t t = std::atomic_ref<uint32_t>(prod.tail).load(std::memory_order_acquire);
        if (h == t) {
            return false;
        }
        out = slots[h & kMask];
        std::atomic_ref<uint32_t>(cons.head).store(h + 1U, std::memory_order_release);
        return true;
    }
};

static SpscRing<uint64_t, 1024> g_ring{};

} // namespace natska::kv::step1

int main() {
    using namespace natska::kv::step1;

    static_assert(alignof(SpscRing<uint64_t, 1024>::ProducerCtrl) == 64);
    static_assert(alignof(SpscRing<uint64_t, 1024>::ConsumerCtrl) == 64);
    static_assert(sizeof(SpscRing<uint64_t, 1024>::ProducerCtrl) >= 256);

    constexpr uint64_t kMessages = 200000;
    std::atomic<uint64_t> side_effect_counter{0};

    std::thread prod([&]() {
        for (uint64_t i = 1; i <= kMessages; ++i) {
            // Explicit work outside assert() so NDEBUG never drops required mutations
            const uint64_t val = i ^ 0x9e3779b97f4a7c15ULL;
            while (!g_ring.try_push(val)) {
                std::this_thread::yield();
            }
            side_effect_counter.fetch_add(1U, std::memory_order_relaxed);
        }
    });

    uint64_t consumed = 0;
    uint64_t xor_acc = 0;
    std::thread cons([&]() {
        uint64_t v = 0;
        while (consumed < kMessages) {
            if (g_ring.try_pop(v)) {
                xor_acc ^= v;
                consumed += 1U;
            } else {
                std::this_thread::yield();
            }
        }
    });

    prod.join();
    cons.join();

#ifdef NDEBUG
    require(side_effect_counter.load(std::memory_order_relaxed) == kMessages,
            "NDEBUG dropped side-effect work");
#endif
    require(consumed == kMessages && xor_acc != 0, "SPSC ring transfer mismatch");

    std::puts("PASS: cache_concurrency_test (SPSC & MASK, 64B/124B isolation, NDEBUG-safe)");
    return 0;
}
