#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace natska::kv::fault1 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

struct WalSeg {
    uint64_t id;
    uint64_t max_seq;
    bool     quarantined;
    bool     deleted;
};

struct WatermarkGuard {
    uint64_t last_seen_seq{0};
    uint64_t durable_flushed_seq{0};
    uint64_t anomalies{0};

    bool observe_flush(uint64_t seq) noexcept {
        if (seq < last_seen_seq) {
            anomalies += 1U;
            return false; // Out-of-order watermark: quarantine GC instead of trusting it
        }
        last_seen_seq = seq;
        durable_flushed_seq = seq;
        return true;
    }
};

} // namespace natska::kv::fault1

int main() {
    using namespace natska::kv::fault1;

    WatermarkGuard guard{};
    require(guard.observe_flush(40), "initial seq 40 should commit");
    // Inject out-of-order / regressed watermark (50 then 40 -> simulate 50 before 40 on fresh guard)
    WatermarkGuard split{};
    require(split.observe_flush(50), "seq 50");
    const bool ok_regress = split.observe_flush(40);
    require(!ok_regress && split.anomalies == 1U, "must reject regressed watermark 40 after 50");

    std::array<WalSeg, 3> segs{{
        {1, 30, false, false},
        {2, 45, false, false},
        {3, 60, false, false},
    }};

    // Quarantine GC whenever an anomaly occurred; never delete segments above durable_flushed_seq
    size_t deleted = 0;
    size_t quarantined = 0;
    for (auto& s : segs) {
        if (split.anomalies > 0U && s.max_seq > guard.durable_flushed_seq) {
            s.quarantined = true;
            quarantined += 1U;
            continue;
        }
        if (s.max_seq <= guard.durable_flushed_seq) {
            s.deleted = true;
            deleted += 1U;
        }
    }

    require(deleted == 1U && quarantined == 2U, "expected 1 safe GC and 2 quarantined segments");
    require(!segs[1].deleted && !segs[2].deleted, "resurrection risk blocked");

    std::puts("PASS: resurrection_gc_test (out-of-order watermark quarantined, no resurrection)");
    return 0;
}
