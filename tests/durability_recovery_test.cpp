#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

namespace natska::kv::step2 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

uint32_t crc32_ieee(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1U)));
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

struct WalRecord {
    uint64_t seq;
    uint32_t payload;
    uint32_t crc32;
};

struct WalSegmentMeta {
    uint64_t id;
    uint64_t max_seq;
    bool     rotated;
    bool     reclaimed;
};

} // namespace natska::kv::step2

int main() {
    using namespace natska::kv::step2;

    const char* path = "/tmp/natska_wal_step2.bin";
    int fd = ::open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    require(fd >= 0, "open WAL test file");

    std::array<WalRecord, 3> batch{{
        {10, 0x11110001U, 0},
        {20, 0x22220002U, 0},
        {30, 0x33330003U, 0},
    }};
    for (auto& rec : batch) {
        rec.crc32 = crc32_ieee(reinterpret_cast<const uint8_t*>(&rec),
                               sizeof(WalRecord) - sizeof(uint32_t));
    }

    // Batch write + single fdatasync group commit
    const ssize_t wrote = ::pwrite(fd, batch.data(), sizeof(batch), 0);
    require(wrote == static_cast<ssize_t>(sizeof(batch)), "batch pwrite");
    require(::fdatasync(fd) == 0, "batch fdatasync");

    // Append a torn tail (half a record) to simulate crash mid-write
    const uint8_t torn[6]{0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02};
    const ssize_t torn_w = ::pwrite(fd, torn, sizeof(torn), static_cast<off_t>(sizeof(batch)));
    require(torn_w == static_cast<ssize_t>(sizeof(torn)), "torn write");

    // Replay & truncate back to last verified CRC32 boundary
    off_t valid_end = 0;
    uint64_t last_seq = 0;
    for (size_t i = 0; i < 4; ++i) {
        WalRecord rec{};
        const off_t offset = static_cast<off_t>(i * sizeof(WalRecord));
        const ssize_t r = ::pread(fd, &rec, sizeof(rec), offset);
        if (r != static_cast<ssize_t>(sizeof(rec))) {
            break;
        }
        const uint32_t expected = crc32_ieee(reinterpret_cast<const uint8_t*>(&rec),
                                             sizeof(WalRecord) - sizeof(uint32_t));
        if (rec.crc32 != expected || rec.seq <= last_seq) {
            break;
        }
        last_seq = rec.seq;
        valid_end = offset + static_cast<off_t>(sizeof(WalRecord));
    }

    require(last_seq == 30, "expected last valid seq == 30");
    require(::ftruncate(fd, valid_end) == 0, "truncate torn tail");
    require(::fdatasync(fd) == 0, "post-truncate fdatasync");
    ::close(fd);

    // WAL GC watermark guard: only rotated segments with max_seq <= durable_flushed_seq
    constexpr uint64_t durable_flushed_seq = 20;
    std::array<WalSegmentMeta, 3> segs{{
        {1, 10, true,  false},
        {2, 20, true,  false},
        {3, 30, false, false}, // Un-flushed / active must NOT be reclaimed
    }};

    size_t reclaimed = 0;
    for (auto& s : segs) {
        if (s.rotated && s.max_seq <= durable_flushed_seq) {
            s.reclaimed = true;
            reclaimed += 1U;
        }
    }

    require(reclaimed == 2, "expected exact 2 WAL segments reclaimed");
    require(!segs[2].reclaimed, "un-flushed WAL segment was prematurely GC'd");

    std::puts("PASS: durability_recovery_test (CRC32 replay, torn-tail truncation, GC watermark)");
    return 0;
}
