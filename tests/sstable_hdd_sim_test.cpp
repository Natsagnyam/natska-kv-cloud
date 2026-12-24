#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace natska::kv::sstable {

constexpr size_t kBlockSize = 4096;

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

} // namespace natska::kv::sstable

int main() {
    using namespace natska::kv::sstable;
    using clock = std::chrono::steady_clock;

    const char* env_path = std::getenv("SST_SIM_PATH");
    const char* path = (env_path != nullptr && env_path[0] != '\0')
                           ? env_path
                           : "/tmp/natska-sstable-sim/sst_0001.bin";

    int flags = O_CREAT | O_RDWR | O_TRUNC;
#ifdef O_DIRECT
    flags |= O_DIRECT;
#endif
    int fd = ::open(path, flags, 0644);
    if (fd < 0 && errno == EINVAL) {
        // Fallback if a mount/filesystem rejects O_DIRECT.
        fd = ::open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    }
    require(fd >= 0, "open SSTable sim file");

    void* raw_buf = nullptr;
    require(::posix_memalign(&raw_buf, kBlockSize, kBlockSize * 4) == 0, "posix_memalign");
    auto* buf = static_cast<uint8_t*>(raw_buf);
    std::memset(buf, 0, kBlockSize * 4);

    const auto t0 = clock::now();
    for (int i = 0; i < 4; ++i) {
        std::snprintf(reinterpret_cast<char*>(buf + i * kBlockSize), 64,
                      "key:%06d=val_block_%d", i * 100, i);
    }
    const ssize_t w = ::pwrite(fd, buf, kBlockSize * 4, 0);
    require(w == static_cast<ssize_t>(kBlockSize * 4), "pwrite SSTable blocks");
    require(::fdatasync(fd) == 0, "fdatasync SSTable blocks");
    const auto t1 = clock::now();

    std::memset(buf, 0, kBlockSize);
    const ssize_t r = ::pread(fd, buf, kBlockSize, static_cast<off_t>(kBlockSize * 2));
    require(r == static_cast<ssize_t>(kBlockSize), "pread SSTable block");
    const auto t2 = clock::now();

    const auto flush_us = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    const auto read_us  = std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count();
    std::printf("PASS (%s): flush=%lld us, cold read=%lld us\n",
                path, static_cast<long long>(flush_us), static_cast<long long>(read_us));

    std::free(raw_buf);
    ::close(fd);
    return 0;
}
