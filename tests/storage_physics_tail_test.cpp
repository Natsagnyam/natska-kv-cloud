#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

namespace natska::kv::step3 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

uint64_t nearest_rank_ceil_us(std::array<uint64_t, 64> samples, size_t n, double pct) noexcept {
    std::sort(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(n));
    const size_t rank = static_cast<size_t>((pct * static_cast<double>(n)) + 0.999999);
    const size_t idx = (rank == 0) ? 0 : (rank - 1);
    return samples[idx < n ? idx : (n - 1)];
}

} // namespace natska::kv::step3

int main() {
    using namespace natska::kv::step3;
    using clock = std::chrono::steady_clock;

    const char* env_path = std::getenv("SST_SIM_PATH");
    const char* path = (env_path && env_path[0] != '\0') ? env_path : "/tmp/natska_sst_step3.bin";

    int fd = ::open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    require(fd >= 0, "open SSTable tail test file");

    alignas(4096) std::array<uint8_t, 4096> block{};
    block.fill(0x5A);

    std::array<uint64_t, 64> write_us{};
    for (size_t i = 0; i < write_us.size(); ++i) {
        const auto t0 = clock::now();
        const ssize_t w = ::pwrite(fd, block.data(), block.size(),
                                   static_cast<off_t>(i * block.size()));
        require(w == static_cast<ssize_t>(block.size()), "pwrite block");
        if ((i % 16U) == 15U) {
            require(::fdatasync(fd) == 0, "periodic fdatasync");
        }
        const auto t1 = clock::now();
        write_us[i] = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    }
    ::close(fd);

    const uint64_t p50 = nearest_rank_ceil_us(write_us, write_us.size(), 0.50);
    const uint64_t p99 = nearest_rank_ceil_us(write_us, write_us.size(), 0.99);
    require(p99 >= p50, "P99 must be >= P50");

    std::printf("PASS: storage_physics_tail_test path=%s p50_us=%llu p99_us=%llu\n",
                path,
                static_cast<unsigned long long>(p50),
                static_cast<unsigned long long>(p99));
    return 0;
}
