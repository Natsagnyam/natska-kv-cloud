#include "kv/engine.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
  // 1. Split-brain guard: 2/4 acks must NOT form quorum.
  assert(!kv::quorum_ack(4, 2));
  assert(kv::quorum_ack(4, 3));

  // 2. Stale-write guard: lower term must not clobber newer committed state.
  kv::MemTable mem;
  kv::Record newer{};
  newer.term = 5;
  newer.index = 10;
  std::snprintf(newer.key.data(), newer.key.size(), "pos:eurusd");
  std::snprintf(newer.val.data(), newer.val.size(), "v=500");
  assert(mem.put(newer));

  kv::Record stale = newer;
  stale.term = 3;
  std::snprintf(stale.val.data(), stale.val.size(), "v=100");
  assert(mem.put(stale));

  kv::Record out{};
  const bool got_pos = mem.get("pos:eurusd", out);
  (void)got_pos;
  assert(got_pos);
  assert(std::strcmp(out.val.data(), "v=500") == 0);

  // 3. Zero-budget compaction safety.
  const auto plan = kv::plan_leveled_compaction(6, 0);
  (void)plan;
  assert(plan.target_level == 1u);

  // 4. Tombstone GC rules (prevent zombie-key resurrection & broken snapshots).
  kv::Record del{};
  del.term = 5;
  del.index = 200;
  del.tombstone = 1;
  std::snprintf(del.key.data(), del.key.size(), "acct:closed:99");

  // Must NOT drop on non-bottommost level (older SSTable could resurrect key).
  assert(!kv::can_gc_tombstone(del, false, 250).can_drop);
  // Must NOT drop while an active snapshot at index 150 still needs to see the delete.
  assert(!kv::can_gc_tombstone(del, true, 150).can_drop);
  // Safe to drop only on bottommost level when oldest snapshot >= tombstone index.
  assert(kv::can_gc_tombstone(del, true, 200).can_drop);

  // 5. WAL segment rotation at byte threshold.
  kv::WalEngine wal;
  char next_seg[64]{};
  assert(wal.append_and_fsync(-1, del));
  const auto r1 = wal.maybe_rotate_segment(sizeof(kv::Record) * 2, next_seg, sizeof(next_seg));
  (void)r1;
  assert(!r1.rotated);
  assert(r1.active_segment_id == 1u);

  assert(wal.append_and_fsync(-1, del));
  const auto r2 = wal.maybe_rotate_segment(sizeof(kv::Record) * 2, next_seg, sizeof(next_seg));
  (void)r2;
  assert(r2.rotated);
  assert(r2.active_segment_id == 2u);
  assert(r2.bytes_written == 0u);
  assert(std::strcmp(next_seg, "wal-00000002.log") == 0);

  std::puts("ALL BUG-FIX INVARIANTS PASSED");
  return 0;
}
