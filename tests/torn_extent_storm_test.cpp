#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace natska::kv::fault2 {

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
            const uint32_t m = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1U)));
            crc = (crc >> 1U) ^ (0xEDB88320U & m);
        }
    }
    return ~crc;
}

struct Frame {
    uint32_t magic;
    uint64_t seq;
    uint32_t crc32;
};

constexpr size_t kCrcOffset = offsetof(Frame, crc32);

} // namespace natska::kv::fault2

int main() {
    using namespace natska::kv::fault2;

    const char* path = "/tmp/natska_torn_extent_storm.bin";
    int fd = ::open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    require(fd >= 0, "open storm file");

    std::array<Frame, 4> frames{{
        {0x4E545331U, 100, 0},
        {0x4E545331U, 101, 0},
        {0x4E545331U, 102, 0},
        {0x4E545331U, 103, 0},
    }};
    for (auto& f : frames) {
        std::array<uint8_t, sizeof(Frame)> raw{};
        std::memcpy(raw.data(), &f, sizeof(Frame));
        f.crc32 = crc32_ieee(raw.data(), kCrcOffset);
    }

    for (size_t i = 0; i < frames.size(); ++i) {
        const off_t off = static_cast<off_t>(i * sizeof(Frame));
        require(::pwrite(fd, &frames[i], sizeof(Frame), off) == static_cast<ssize_t>(sizeof(Frame)),
                "pwrite frame");
        if ((i & 1U) == 1U) {
            require(::fdatasync(fd) == 0, "fdatasync storm");
        }
    }

    // Flip a bit inside frame 2's seq field (which is covered by CRC32)
    uint8_t flip = 0;
    const off_t flip_off = static_cast<off_t>(2U * sizeof(Frame) + offsetof(Frame, seq) + 1U);
    require(::pread(fd, &flip, 1, flip_off) == 1, "read byte to flip");
    flip ^= 0x80U;
    require(::pwrite(fd, &flip, 1, flip_off) == 1, "write bit-flipped byte");
    require(::fdatasync(fd) == 0, "fdatasync after flip");

    // Scanner must halt at frame 1 (seq 101) with zero out-of-bounds reads
    uint64_t last_valid_seq = 0;
    off_t valid_bytes = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        Frame cur{};
        const off_t off = static_cast<off_t>(i * sizeof(Frame));
        const ssize_t r = ::pread(fd, &cur, sizeof(cur), off);
        if (r != static_cast<ssize_t>(sizeof(cur))) {
            break;
        }
        std::array<uint8_t, sizeof(Frame)> raw{};
        std::memcpy(raw.data(), &cur, sizeof(Frame));
        const uint32_t want = crc32_ieee(raw.data(), kCrcOffset);
        if (cur.magic != 0x4E545331U || cur.crc32 != want || cur.seq <= last_valid_seq) {
            break;
        }
        last_valid_seq = cur.seq;
        valid_bytes = off + static_cast<off_t>(sizeof(Frame));
    }

    require(last_valid_seq == 101U, "scanner must halt before bit-flipped frame 2");
    require(::ftruncate(fd, valid_bytes) == 0, "truncate to last valid boundary");
    require(::fdatasync(fd) == 0, "fdatasync post-truncate");

    struct stat st{};
    require(::fstat(fd, &st) == 0, "fstat");
    require(st.st_size == static_cast<off_t>(2U * sizeof(Frame)), "unexpected post-truncate size");
    ::close(fd);

    std::puts("PASS: torn_extent_storm_test (bit-flip detected, halted at seq=101, truncated)");
    return 0;
}
