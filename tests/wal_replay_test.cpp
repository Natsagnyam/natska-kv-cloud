#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <span>
#include <unistd.h>

namespace natska::kv::wal {

enum class OpType : uint8_t {
    Put    = 1,
    Delete = 2,
};

struct [[gnu::packed]] RecordHeader {
    uint64_t term;
    uint64_t index;
    uint32_t key_len;
    uint32_t val_len;
    OpType   op;
    uint8_t  reserved[3];
};

constexpr uint32_t crc32_update(uint32_t crc, std::span<const uint8_t> data) noexcept {
    crc = ~crc;
    for (uint8_t b : data) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) {
            const uint32_t mask = -(crc & 1U);
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static size_t encode_record(std::span<uint8_t> out,
                            uint64_t term,
                            uint64_t index,
                            OpType op,
                            std::span<const uint8_t> key,
                            std::span<const uint8_t> val) noexcept {
    RecordHeader hdr{};
    hdr.term    = term;
    hdr.index   = index;
    hdr.key_len = static_cast<uint32_t>(key.size());
    hdr.val_len = static_cast<uint32_t>(val.size());
    hdr.op      = op;

    const size_t total = sizeof(hdr) + key.size() + val.size() + sizeof(uint32_t);
    if (out.size() < total) {
        std::abort();
    }

    uint8_t* p = out.data();
    std::memcpy(p, &hdr, sizeof(hdr));
    p += sizeof(hdr);
    if (!key.empty()) {
        std::memcpy(p, key.data(), key.size());
        p += key.size();
    }
    if (!val.empty()) {
        std::memcpy(p, val.data(), val.size());
        p += val.size();
    }

    const uint32_t crc = crc32_update(0U, std::span<const uint8_t>(out.data(), total - sizeof(uint32_t)));
    std::memcpy(p, &crc, sizeof(crc));
    return total;
}

struct ReplayStats {
    size_t   replayed_count     = 0;
    size_t   valid_bytes        = 0;
    uint64_t last_index         = 0;
    bool     truncated_bad_tail = false;
};

static ReplayStats replay_and_verify_tail(std::span<const uint8_t> file_bytes) noexcept {
    ReplayStats stats{};
    size_t offset = 0;

    while (offset < file_bytes.size()) {
        const size_t remaining = file_bytes.size() - offset;
        if (remaining < sizeof(RecordHeader) + sizeof(uint32_t)) {
            stats.truncated_bad_tail = true;
            break;
        }

        RecordHeader hdr{};
        std::memcpy(&hdr, file_bytes.data() + offset, sizeof(hdr));

        constexpr uint32_t kMaxPayload = 1024U * 1024U;
        if (hdr.key_len > kMaxPayload || hdr.val_len > kMaxPayload) {
            stats.truncated_bad_tail = true;
            break;
        }

        const size_t body_len  = sizeof(hdr) + hdr.key_len + hdr.val_len;
        const size_t total_len = body_len + sizeof(uint32_t);
        if (remaining < total_len) {
            stats.truncated_bad_tail = true;
            break;
        }

        uint32_t stored_crc = 0;
        std::memcpy(&stored_crc, file_bytes.data() + offset + body_len, sizeof(stored_crc));
        const uint32_t calc_crc = crc32_update(
            0U, std::span<const uint8_t>(file_bytes.data() + offset, body_len));

        if (calc_crc != stored_crc) {
            stats.truncated_bad_tail = true;
            break;
        }

        if (hdr.index <= stats.last_index) {
            std::abort();
        }
        if (hdr.op != OpType::Put && hdr.op != OpType::Delete) {
            std::abort();
        }

        stats.last_index = hdr.index;
        stats.replayed_count += 1;
        offset += total_len;
        stats.valid_bytes = offset;
    }

    return stats;
}

} // namespace natska::kv::wal

static std::span<const uint8_t> as_bytes(const char* s) noexcept {
    return {reinterpret_cast<const uint8_t*>(s), std::strlen(s)};
}

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

int main() {
    using namespace natska::kv::wal;

    std::array<uint8_t, 4096> seg{};
    size_t pos = 0;

    pos += encode_record(std::span(seg).subspan(pos), 1, 10, OpType::Put,    as_bytes("k1"), as_bytes("v1"));
    pos += encode_record(std::span(seg).subspan(pos), 1, 11, OpType::Put,    as_bytes("k2"), as_bytes("v2"));
    pos += encode_record(std::span(seg).subspan(pos), 1, 12, OpType::Delete, as_bytes("k1"), {});
    const size_t clean_end = pos;

    std::array<uint8_t, 128> fourth{};
    const size_t fourth_len = encode_record(fourth, 1, 13, OpType::Put, as_bytes("k3"), as_bytes("partial_val"));
    require(fourth_len > 19, "encoded record shorter than torn slice");
    std::memcpy(seg.data() + pos, fourth.data(), 19);
    pos += 19;

    const char* path = "/tmp/natska_wal_torn_tail_test.log";
    const int fd = ::open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
    require(fd >= 0, "open WAL test file");
    const ssize_t written = ::write(fd, seg.data(), pos);
    require(written == static_cast<ssize_t>(pos), "short write to WAL test file");
    require(::fdatasync(fd) == 0, "fdatasync WAL test file");

    const ReplayStats s1 = replay_and_verify_tail(std::span<const uint8_t>(seg.data(), pos));
    require(s1.replayed_count == 3, "expected 3 valid records before torn tail");
    require(s1.last_index == 12, "expected last_index == 12");
    require(s1.valid_bytes == clean_end, "expected valid_bytes == clean_end");
    require(s1.truncated_bad_tail, "expected truncated_bad_tail == true");

    require(::ftruncate(fd, static_cast<off_t>(s1.valid_bytes)) == 0, "ftruncate torn tail");
    require(::fdatasync(fd) == 0, "fdatasync after ftruncate");
    ::close(fd);
    ::unlink(path);

    seg[clean_end - 6] ^= 0x01U;
    const ReplayStats s2 = replay_and_verify_tail(std::span<const uint8_t>(seg.data(), clean_end));
    require(s2.replayed_count == 2, "expected CRC32 mismatch to stop before corrupted 3rd record");
    require(s2.last_index == 11, "expected last_index == 11 after CRC32 rejection");
    require(s2.truncated_bad_tail, "expected truncated_bad_tail == true on CRC32 mismatch");

    std::puts("PASS: WAL CRC32 torn-tail truncation and sequence replay order verified.");
    return 0;
}
