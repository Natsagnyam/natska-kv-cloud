#include "kv/engine.hpp"
#include <cstdio>
#include <cstring>

int main() {
  kv::WalEngine wal;
  kv::MemTable mem;

  kv::Record r{};
  r.term = 2;
  r.index = 101;
  std::snprintf(r.key.data(), r.key.size(), "acct:uk:margin:01");
  std::snprintf(r.val.data(), r.val.size(), "state=ACTIVE;epoch=42");
  r.key_len = static_cast<uint32_t>(std::strlen(r.key.data()));
  r.val_len = static_cast<uint32_t>(std::strlen(r.val.data()));

  if (!wal.append_and_fsync(-1, r) || !mem.put(r)) {
    return 1;
  }
  const auto plan = kv::plan_leveled_compaction(4, 256);
  const bool quorum = kv::quorum_ack(5, 3);
  std::printf("natska-kv-cloud ready: mem=%zu l%u quorum=%d\n",
              mem.size(), plan.target_level, quorum ? 1 : 0);
  return 0;
}
