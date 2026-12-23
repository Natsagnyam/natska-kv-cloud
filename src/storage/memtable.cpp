#include "kv/engine.hpp"
#include <cstring>

namespace kv {

bool MemTable::put(const Record& rec) {
  for (size_t i = 0; i < count_; ++i) {
    if (std::strncmp(slots_[i].key.data(), rec.key.data(), sizeof(rec.key)) == 0) {
      // Bug fix #1: Monotonic term/index guard prevents stale out-of-order overwrites.
      if (rec.term > slots_[i].term ||
          (rec.term == slots_[i].term && rec.index >= slots_[i].index)) {
        slots_[i] = rec;
      }
      return true;
    }
  }
  if (count_ >= MAX_ENTRIES) return false;
  slots_[count_++] = rec;
  return true;
}

bool MemTable::get(const char* key, Record& out) const {
  for (size_t i = count_; i > 0; --i) {
    const size_t idx = i - 1;
    if (std::strncmp(slots_[idx].key.data(), key, sizeof(out.key)) == 0) {
      out = slots_[idx];
      return true;
    }
  }
  return false;
}

} // namespace kv
