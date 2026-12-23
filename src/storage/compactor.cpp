#include "kv/engine.hpp"

namespace kv {

CompactionPlan plan_leveled_compaction(uint32_t l0_segments, uint32_t budget_mb) {
  // Bug fix #2: Never divide by zero or trigger unbounded L0 stalls when budget is tight.
  const uint32_t safe_budget = (budget_mb == 0) ? 1u : budget_mb;
  const uint32_t target_level = (l0_segments >= 4u) ? 1u : 0u;
  const bool ok = (l0_segments * 64u) <= (safe_budget * 4u);
  return CompactionPlan{l0_segments, target_level, ok};
}

TombstoneGcDecision can_gc_tombstone(const Record& rec,
                                     bool is_bottommost_level,
                                     uint64_t oldest_snapshot_index) noexcept {
  if (rec.tombstone == 0u || !is_bottommost_level) {
    return TombstoneGcDecision{false, 0u};
  }
  if (rec.index > oldest_snapshot_index) {
    return TombstoneGcDecision{false, 1u};
  }
  return TombstoneGcDecision{true, 2u};
}

} // namespace kv
