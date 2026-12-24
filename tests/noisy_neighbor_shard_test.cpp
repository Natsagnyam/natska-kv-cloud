#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace natska::kv::fault3 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

template <typename T, uint32_t Pow2Size>
struct IsolatedShardRing {
    static_assert((Pow2Size & (Pow2Size - 1U)) == 0U, "Pow2Size must be power of two");
    static constexpr uint32_t kMask = Pow2Size - 1U;

    struct alignas(64) Ctrl {
        uint8_t              pad_top[124]{};
        std::atomic<uint32_t> idx{0};
        uint8_t              pad_bot[120]{};
    };

    Ctrl                    head{};
    Ctrl                    tail{};
    std::array<T, Pow2Size> slots{};

    bool try_push(const T& v) noexcept {
        const uint32_t t = tail.idx.load(std::memory_order_relaxed);
        const uint32_t h = head.idx.load(std::memory_order_acquire);
        if ((t - h) == Pow2Size) {
            return false;
        }
        slots[t & kMask] = v;
        tail.idx.store(t + 1U, std::memory_order_release);
        return true;
    }

    bool try_pop(T& out) noexcept {
        const uint32_t h = head.idx.load(std::memory_order_relaxed);
        const uint32_t t = tail.idx.load(std::memory_order_acquire);
        if (h == t) {
            return false;
        }
        out = slots[h & kMask];
        head.idx.store(h + 1U, std::memory_order_release);
        return true;
    }
};

static IsolatedShardRing<uint64_t, 64>   g_hot_shard0{};
static IsolatedShardRing<uint64_t, 1024> g_cold_shard1{};

uint64_t p99_ceil_us(std::array<uint64_t, 256>& s, size_t n) noexcept {
    if (n == 0) {
        return 0;
    }
    std::sort(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
    const size_t rank = static_cast<size_t>((0.99 * static_cast<double>(n)) + 0.999999);
    const size_t idx = (rank == 0) ? 0 : (rank - 1);
    return s[idx < n ? idx : (n - 1)];
}

} // namespace natska::kv::fault3

int main() {
    using namespace natska::kv::fault3;
    using clock = std::chrono::steady_clock;

    std::atomic<bool>     producer_done{false};
    std::atomic<uint64_t> hot_drops{0};
    std::atomic<uint64_t> cold_pushed{0};
    std::atomic<uint64_t> cold_done{0};

    std::array<uint64_t, 256> cold_lat_us{};
    size_t cold_samples = 0;

    // Hot shard 0 consumer (throttled to force backpressure drops)
    std::thread hot_cons([&]() {
        uint64_t v = 0;
        while (!producer_done.load(std::memory_order_acquire) || g_hot_shard0.try_pop(v)) {
            if (!g_hot_shard0.try_pop(v)) {
                std::this_thread::yield();
            }
        }
    });

    // Cold shard 1 consumer (drains until producer done and ring empty)
    std::thread cold_cons([&]() {
        uint64_t v = 0;
        for (;;) {
            if (g_cold_shard1.try_pop(v)) {
                cold_done.fetch_add(1U, std::memory_order_relaxed);
            } else if (producer_done.load(std::memory_order_acquire) &&
                       cold_done.load(std::memory_order_acquire) >= cold_pushed.load(std::memory_order_acquire)) {
                break;
            } else {
                std::this_thread::yield();
            }
        }
    });

    // Flood shard 0 while measuring cold shard 1 push latency
    for (uint64_t i = 0; i < 4096U; ++i) {
        if (!g_hot_shard0.try_push(i)) {
            hot_drops.fetch_add(1U, std::memory_order_relaxed);
        }
        if ((i % 16U) == 0U && cold_samples < cold_lat_us.size()) {
            const auto t0 = clock::now();
            while (!g_cold_shard1.try_push(i)) {
                std::this_thread::yield();
            }
            const auto t1 = clock::now();
            cold_pushed.fetch_add(1U, std::memory_order_relaxed);
            cold_lat_us[cold_samples++] = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        }
    }

    producer_done.store(true, std::memory_order_release);
    hot_cons.join();
    cold_cons.join();

    require(hot_drops.load(std::memory_order_relaxed) > 0U, "shard 0 must trigger backpressure");
    require(cold_done.load(std::memory_order_relaxed) == cold_pushed.load(std::memory_order_relaxed) &&
                cold_done.load(std::memory_order_relaxed) > 0U,
            "shard 1 must make forward progress");

    const uint64_t cold_p99 = p99_ceil_us(cold_lat_us, cold_samples);
    std::printf("PASS: noisy_neighbor_shard_test hot_drops=%llu cold_done=%llu cold_p99_us=%llu\n",
                static_cast<unsigned long long>(hot_drops.load()),
                static_cast<unsigned long long>(cold_done.load()),
                static_cast<unsigned long long>(cold_p99));
    return 0;
}
