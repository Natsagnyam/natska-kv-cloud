#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

namespace natska::kv::fault4 {

static void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

struct WireHeaderV1 {
    uint32_t magic;      // 0x4E545331
    uint16_t version;    // 1
    uint16_t flags;      // 0
    uint64_t seq;        // monotonic sequence
    uint32_t payload_len;
    uint32_t crc32;
};

static_assert(std::is_standard_layout_v<WireHeaderV1>, "WireHeaderV1 must be standard layout");
static_assert(sizeof(WireHeaderV1) == 24U, "WireHeaderV1 ABI size drift");
static_assert(offsetof(WireHeaderV1, magic) == 0U);
static_assert(offsetof(WireHeaderV1, version) == 4U);
static_assert(offsetof(WireHeaderV1, seq) == 8U);
static_assert(offsetof(WireHeaderV1, crc32) == 20U);

bool accept_header(const WireHeaderV1& h) noexcept {
    return h.magic == 0x4E545331U && h.version == 1U;
}

} // namespace natska::kv::fault4

int main() {
    using namespace natska::kv::fault4;

    constexpr WireHeaderV1 valid{0x4E545331U, 1U, 0U, 999ULL, 64U, 0xA5A5A5A5U};
    constexpr WireHeaderV1 canary_bad_ver{0x4E545331U, 2U, 0U, 999ULL, 64U, 0xA5A5A5A5U};

    require(accept_header(valid), "valid v1 header must be accepted");
    require(!accept_header(canary_bad_ver), "version-gated canary must reject v2 header");

    std::puts("PASS: abi_drift_guard_test (standard_layout, sizeof=24, version canary verified)");
    return 0;
}
