#include "kv/engine.hpp"
#include <unistd.h>
#include <cstdio>
#include <cstring>

namespace kv {

std::array<Record, WalEngine::RING_CAP> WalEngine::ring_{};

static uint32_t compute_crc32(const Record& r) noexcept {
  uint32_t crc = 0xFFFFFFFFu;
  const auto* bytes = reinterpret_cast<const uint8_t*>(&r);
  constexpr size_t offset_crc = offsetof(Record, crc32);
  for (size_t i = 0; i < sizeof(Record); ++i) {
    if (i >= offset_crc && i < offset_crc + sizeof(r.crc32)) continue;
    crc ^= bytes[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc >> 1) ^ (0xEDB88320u & (-(static_cast<int32_t>(crc & 1u))));
    }
  }
  return ~crc;
}

bool WalEngine::append_and_fsync(int fd, const Record& rec) {
  Record stamped = rec;
  stamped.crc32 = compute_crc32(stamped);

  const uint32_t t = prod_.tail.load(std::memory_order_relaxed);
  const uint32_t h = cons_.head.load(std::memory_order_acquire);
  if (((t + 1u) & RING_MASK) == (h & RING_MASK)) {
    return false; // Backpressure: ring full, never block or malloc
  }
  ring_[t & RING_MASK] = stamped;
  prod_.tail.store((t + 1u) & RING_MASK, std::memory_order_release);

  segment_bytes_written_ += sizeof(stamped);

  if (fd >= 0) {
    const ssize_t written = ::write(fd, &stamped, sizeof(stamped));
    if (written != static_cast<ssize_t>(sizeof(stamped))) return false;
    return ::fdatasync(fd) == 0;
  }
  return true;
}

bool WalEngine::replay_verified(int fd, uint64_t last_applied_index) {
  if (fd < 0) return false;
  ::lseek(fd, 0, SEEK_SET);
  Record rec{};
  while (true) {
    const ssize_t n = ::read(fd, &rec, sizeof(rec));
    if (n == 0) break;
    if (n != static_cast<ssize_t>(sizeof(rec))) return false; // Torn tail record
    if (compute_crc32(rec) != rec.crc32) return false;        // Bit-rot detected
    if (rec.index <= last_applied_index) continue;            // Idempotent replay
    cons_.head.store((cons_.head.load(std::memory_order_relaxed) + 1u) & RING_MASK,
                     std::memory_order_release);
  }
  return true;
}

WalRotationStatus WalEngine::maybe_rotate_segment(uint64_t max_segment_bytes,
                                                  char* out_path,
                                                  size_t out_path_cap) noexcept {
  const uint64_t limit = (max_segment_bytes == 0) ? DEFAULT_MAX_SEGMENT_BYTES : max_segment_bytes;
  if (segment_bytes_written_ < limit) {
    return WalRotationStatus{false, active_segment_id_, segment_bytes_written_};
  }

  ++active_segment_id_;
  segment_bytes_written_ = 0;

  if (out_path != nullptr && out_path_cap > 0) {
    std::snprintf(out_path, out_path_cap, "wal-%08llu.log",
                  static_cast<unsigned long long>(active_segment_id_));
  }
  return WalRotationStatus{true, active_segment_id_, segment_bytes_written_};
}

} // namespace kv
