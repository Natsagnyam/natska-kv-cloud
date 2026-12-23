#pragma once
#include <cstdint>
#include <cstddef>
#include <array>
#include <atomic>

namespace kv {

// Natska-Rule++ cache-line isolation: separate producer/consumer metadata
// to prevent MESI false sharing across WAL flush and compaction threads.
struct alignas(64) ProducerCtrl {
  uint8_t pad_top[124];
  std::atomic<uint32_t> tail{0};
  uint8_t pad_bot[124];
};

struct alignas(64) ConsumerCtrl {
  uint8_t pad_top[124];
  std::atomic<uint32_t> head{0};
  uint8_t pad_bot[124];
};

struct Record {
  uint64_t term;
  uint64_t index;
  uint32_t crc32;
  uint32_t key_len;
  uint32_t val_len;
  uint8_t tombstone;
  std::array<char, 64> key{};
  std::array<char, 256> val{};
};

struct WalRotationStatus {
  bool rotated;
  uint64_t active_segment_id;
  uint64_t bytes_written;
};

class WalEngine {
public:
  static constexpr size_t RING_CAP = 1u << 16; // Power-of-two -> & MASK
  static constexpr size_t RING_MASK = RING_CAP - 1;
  static constexpr uint64_t DEFAULT_MAX_SEGMENT_BYTES = 64u * 1024u * 1024u; // 64 MiB

  bool append_and_fsync(int fd, const Record& rec);
  bool replay_verified(int fd, uint64_t last_applied_index);

  // Rotate WAL when active segment reaches max_segment_bytes.
  // Writes the new deterministic segment path (e.g. "wal-00000002.log") into out_path.
  WalRotationStatus maybe_rotate_segment(uint64_t max_segment_bytes,
                                         char* out_path,
                                         size_t out_path_cap) noexcept;

  uint64_t active_segment_id() const noexcept { return active_segment_id_; }
  uint64_t segment_bytes_written() const noexcept { return segment_bytes_written_; }

private:
  ProducerCtrl prod_{};
  ConsumerCtrl cons_{};
  static std::array<Record, RING_CAP> ring_; // Static BSS, zero heap, stack-safe
  uint64_t active_segment_id_{1};
  uint64_t segment_bytes_written_{0};
};

class MemTable {
public:
  static constexpr size_t MAX_ENTRIES = 4096;
  bool put(const Record& rec);
  bool get(const char* key, Record& out) const;
  bool should_flush() const noexcept { return count_ >= MAX_ENTRIES; }
  size_t size() const noexcept { return count_; }

private:
  std::array<Record, MAX_ENTRIES> slots_{};
  size_t count_{0};
};

struct CompactionPlan {
  uint32_t l0_segments;
  uint32_t target_level;
  bool write_amplification_ok;
};

struct TombstoneGcDecision {
  bool can_drop;
  uint32_t reason_code; // 0=keep(live/older-level), 1=keep(snapshot), 2=drop(safe)
};

CompactionPlan plan_leveled_compaction(uint32_t l0_segments, uint32_t budget_mb);

// Bug fix #4: Tombstone GC rule to prevent zombie-key resurrection.
// A tombstone at `rec.index` can ONLY be dropped during compaction if:
//   1. It is actually a tombstone (rec.tombstone == 1),
//   2. We are compacting into the bottommost level (no older SSTables can hold this key),
//   3. No active read snapshot still needs to see the pre-delete value
//      (rec.index <= oldest_snapshot_index).
TombstoneGcDecision can_gc_tombstone(const Record& rec,
                                     bool is_bottommost_level,
                                     uint64_t oldest_snapshot_index) noexcept;

bool quorum_ack(uint32_t cluster_size, uint32_t acks_received) noexcept;

} // namespace kv
