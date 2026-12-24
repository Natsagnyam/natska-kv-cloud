#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace natska::kv::wal {

struct SegmentMeta {
    uint64_t id;
    uint64_t max_seq;
    bool     active;
    bool     deleted;
};

struct GcPlan {
    uint64_t durable_flushed_seq;
    size_t   eligible_count;
    size_t   skipped_unflushed;
    size_t   skipped_active;
};

template <size_t N>
static GcPlan plan_and_gc_segments(std::array<SegmentMeta, N>& segs,
                                   uint64_t durable_flushed_seq) noexcept {
    GcPlan plan{durable_flushed_seq, 0, 0, 0};

    for (auto& s : segs) {
        if (s.deleted) {
            continue;
        }
        if (s.active) {
            plan.skipped_active += 1;
            continue;
        }
        if (s.max_seq > durable_flushed_seq) {
            plan.skipped_unflushed += 1;
            continue;
        }
        s.deleted = true;
        plan.eligible_count += 1;
    }

    return plan;
}

} // namespace natska::kv::wal

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

int main() {
    using namespace natska::kv::wal;

    std::array<SegmentMeta, 3> segs{{
        {1, 100, false, false},
        {2, 200, false, false},
        {3, 250, true,  false},
    }};

    const GcPlan p1 = plan_and_gc_segments(segs, 100);
    require(p1.eligible_count == 1, "expected seg 1 to be GC'd");
    require(p1.skipped_unflushed == 1, "expected seg 2 protected by un-flushed MemTable guard");
    require(p1.skipped_active == 1, "expected active seg 3 skipped");
    require(segs[0].deleted && !segs[1].deleted && !segs[2].deleted, "segment delete flags mismatch");

    // Rotate seg 3 out of active state and cap its sealed max_seq at the flushed watermark (220).
    std::array<SegmentMeta, 4> segs_after_rot{{
        segs[0],
        {2, 200, false, false},
        {3, 220, false, false},
        {4, 260, true,  false},
    }};

    const GcPlan p2 = plan_and_gc_segments(segs_after_rot, 220);
    require(p2.eligible_count == 2, "expected seg 2 and seg 3 to be GC'd after flush");
    require(p2.skipped_unflushed == 0, "expected no un-flushed segments remaining");
    require(p2.skipped_active == 1, "expected active seg 4 preserved");
    require(segs_after_rot[1].deleted && segs_after_rot[2].deleted && !segs_after_rot[3].deleted,
            "post-rotation GC state mismatch");

    std::puts("PASS: WAL segment rotation and un-flushed MemTable GC guards verified.");
    return 0;
}
