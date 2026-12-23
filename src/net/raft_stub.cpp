#include "kv/engine.hpp"

namespace kv {

bool quorum_ack(uint32_t cluster_size, uint32_t acks_received) noexcept {
  // Bug fix #3: Strict majority quorum (prevents split-brain on even-sized clusters).
  if (cluster_size == 0) return false;
  const uint32_t majority = (cluster_size / 2u) + 1u;
  return acks_received >= majority;
}

} // namespace kv
