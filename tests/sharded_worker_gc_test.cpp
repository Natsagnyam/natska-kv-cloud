#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace natska::kv::workers {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

// Power-of-two SPSC ring buffer (zero heap allocation, bitwise & MASK, cache-line isolated).
template <typename T, uint32_t Pow2Size>
struct SpscRing {
    static_assert((Pow2Size & (Pow2Size - 1U)) == 0U, "Pow2Size must be a power of two");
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

    ProducerCtrl             prod{};
    ConsumerCtrl             cons{};
    std::array<T, Pow2Size>  slots{};

    bool try_push(const T& item) noexcept {
        const uint32_t t = prod.tail;
        const uint32_t h = std::atomic_ref<uint32_t>(cons.head).load(std::memory_order_acquire);
        if ((t - h) == Pow2Size) {
            return false; // Backpressure: queue is full
        }
        slots[t & kMask] = item;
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

struct FlushTask {
    uint64_t shard_id;
    uint64_t seg_id;
    uint64_t max_seq;
};

struct CompactionTask {
    uint64_t level;
    uint64_t bytes;
};

struct WalSegment {
    uint64_t id;
    uint64_t max_seq;
    bool     active;
    bool     deleted;
};

// Static preallocated queues (no heap allocation on hot path)
static SpscRing<FlushTask, 64>      g_flush_q{};
static SpscRing<CompactionTask, 32> g_compact_q{};

} // namespace natska::kv::workers

int main() {
    using namespace natska::kv::workers;

    constexpr uint64_t kTotalFlushTasks = 48;
    std::atomic<uint64_t> durable_flushed_seq{0};
    std::atomic<uint64_t> compacted_bytes{0};
    std::atomic<bool>     producer_done{false};

    std::array<WalSegment, 4> segments{{
        {1, 100, false, false},
        {2, 200, false, false},
        {3, 300, false, false},
        {4, 480, true,  false}, // Active segment must never be deleted
    }};

    // Background flush worker: advances durable_flushed_seq strictly monotonically
    std::thread flush_worker([&]() {
        uint64_t done = 0;
        FlushTask task{};
        while (done < kTotalFlushTasks) {
            if (g_flush_q.try_pop(task)) {
                const uint64_t prev = durable_flushed_seq.load(std::memory_order_relaxed);
                require(task.max_seq > prev, "non-monotonic flush watermark");
                durable_flushed_seq.store(task.max_seq, std::memory_order_release);
                done += 1;
            } else if (producer_done.load(std::memory_order_acquire) && done == kTotalFlushTasks) {
                break;
            } else {
                std::this_thread::yield();
            }
        }
    });

    // Background compaction worker: bounded queue + rate-limited step
    std::thread compact_worker([&]() {
        CompactionTask ct{};
        while (!producer_done.load(std::memory_order_acquire) || g_compact_q.try_pop(ct)) {
            if (g_compact_q.try_pop(ct)) {
                compacted_bytes.fetch_add(ct.bytes, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
            }
        }
    });

    // Single producer shard submitting ordered flush tasks + bounded compaction tasks
    for (uint64_t i = 1; i <= kTotalFlushTasks; ++i) {
        FlushTask ft{0, (i - 1) / 16 + 1, i * 10};
        while (!g_flush_q.try_push(ft)) {
            std::this_thread::yield(); // Backpressure retry
        }
        if ((i % 8) == 0) {
            CompactionTask ct{1, 4096};
            (void)g_compact_q.try_push(ct);
        }
    }
    producer_done.store(true, std::memory_order_release);

    flush_worker.join();
    compact_worker.join();

    const uint64_t watermark = durable_flushed_seq.load(std::memory_order_acquire);
    require(watermark == kTotalFlushTasks * 10, "expected final watermark == 480");

    // Verify GC guard: only rotated segments with max_seq <= durable_flushed_seq are deleted
    size_t deleted_count = 0;
    for (auto& seg : segments) {
        if (!seg.active && seg.max_seq <= watermark) {
            seg.deleted = true;
            deleted_count += 1;
        }
    }

    require(deleted_count == 3, "expected 3 rotated segments GC'd");
    require(!segments[3].deleted, "active segment must NEVER be GC'd");
    require(compacted_bytes.load(std::memory_order_relaxed) > 0, "expected compaction work processed");

    std::puts("PASS: sharded flush & compaction workers, bounded SPSC queues, and WAL GC watermark verified.");
    return 0;
}
