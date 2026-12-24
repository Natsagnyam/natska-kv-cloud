# `natska-kv-cloud`

**A deterministic, zero-heap-allocation C++20 LSM-tree storage, WAL rotation, tombstone GC, and quorum-invariant engine.**

Built to bridge single-node hardware concurrency discipline into distributed storage internals—combining Write-Ahead Logging (WAL) with CRC32 verification, segment rotation, monotonic `MemTable` versioning, leveled compaction planning, tombstone garbage collection, and strict majority quorum checks.

---

## Philosophy: Mechanical Sympathy for Distributed Storage

Most distributed storage code hides hardware physics behind layers of dynamic allocation, GC pauses, and shared-cache contention. `natska-kv-cloud` takes the opposite stance:

1. **Invariants before abstractions:** Durability (`fdatasync` + `CRC32`), monotonicity (`(term, index)`), safety (`quorum_ack`), and GC soundness (`can_gc_tombstone`) are modeled as explicit state-machine rules rather than implicit assumptions.
2. **Deterministic memory over allocator convenience:** Hot paths avoid heap allocation (`malloc`/`new`) on the write/ring path. Large ring buffers belong in static/BSS or `mmap`-backed storage—never on an 8 MiB thread stack.
3. **Cache-line sovereignty:** Producer and consumer control metadata are isolated across cache lines to suppress MESI false sharing under concurrent WAL/compaction workloads.
4. **Failure-first engineering:** Bugs are treated as first-class artifacts—torn tails, stale term overwrites, even-cluster split-brain, and zombie-key resurrection are codified with regression tests.

---

## Theory & Architecture

### 1. Log-Structured Merge (LSM) Pipeline

* **Write Path:** Incoming mutations stamp a `CRC32` checksum, advance a power-of-two ring buffer (`WalEngine`), and persist via `write` + `fdatasync` before mutating in-memory state.
* **MemTable:** Bounded in-memory table (`MAX_ENTRIES`) enforcing monotonic `(term, index)` ordering so out-of-order or delayed replication writes cannot clobber newer committed entries.
* **Leveled Compaction Planner:** Evaluates L0 segment pressure against a memory/I/O budget (`plan_leveled_compaction`), avoiding division-by-zero traps when budget is zero.
* **Tombstone Garbage Collection:** Deletes are represented as tombstones (`tombstone == 1`) so older SSTables cannot resurrect keys prematurely. `can_gc_tombstone` drops a tombstone only when all three safety conditions hold:
  1. The record is a tombstone.
  2. Compaction targets the bottommost level (no older SSTables below it can hold the key).
  3. No active read snapshot still requires visibility at or before the tombstone index (`rec.index <= oldest_snapshot_index`).
* **WAL Segment Rotation:** Tracks bytes written per segment and rotates deterministically (`wal-00000002.log`, etc.) once the byte threshold is reached, resetting segment byte accounting.

### 2. Concurrency & Cache-Line Isolation

* **Power-of-two masking:** Ring indices wrap via bitwise `& RING_MASK` (`RING_CAP - 1`) instead of modulo `%`.
* **False-sharing isolation:** `ProducerCtrl` and `ConsumerCtrl` are aligned (`alignas(64)`) with padding around atomic head/tail indices so producer and consumer updates do not ping-pong the same cache line.

---

## Mathematics & Invariants

### 1. Strict Majority Quorum (Split-Brain Guard)

For a cluster of size $N \ge 1$, a quorum $Q$ requires a strict majority:

$$Q = \left\lfloor \frac{N}{2} \right\rfloor + 1$$

Any two disjoint subsets $A, B \subseteq \text{Nodes}$ with $\vert{}A\vert{} \ge Q$ and $\vert{}B\vert{} \ge Q$ satisfy:

$$\vert{}A \cap B\vert{} = \vert{}A\vert{} + \vert{}B\vert{} - N \ge 2Q - N \ge 1$$

Thus two independent primaries cannot both commit under conflicting terms (e.g., for $N = 4$, $Q = 3$; $2/4$ acks is rejected).

### 2. Monotonic Version Ordering

A candidate record $(t', i')$ supersedes an existing record $(t, i)$ for key $k$ iff:

$$(t' > t) \;\lor\; (t' = t \land i' \ge i)$$

### 3. Tombstone GC Safety Predicate

Let $\tau(r) \in \{0, 1\}$ be the tombstone indicator, $B \in \{0, 1\}$ be `is_bottommost_level`, $idx(r)$ be the record index, and $S_{\min}$ be the oldest active snapshot index:

$$\text{GC\_OK}(r, B, S_{\min}) = (\tau(r) = 1) \land (B = 1) \land (idx(r) \le S_{\min})$$

### 4. Amplification & Segment Budget Bounds

* **Write Amplification:** Ratio of total bytes written to storage (WAL + flushes + compactions) to logical user bytes inserted.
* **WAL Rotation Trigger:** Given segment byte limit $L > 0$ (defaulting to `DEFAULT_MAX_SEGMENT_BYTES` if $0$) and cumulative segment bytes $W$:

$$\text{Rotate} \iff W \ge L \implies \text{id} \leftarrow \text{id} + 1,\; W \leftarrow 0$$

---

## Repository Layout

natska-kv-cloud/
├── CMakeLists.txt
├── Dockerfile
├── include/kv/engine.hpp
├── src/
│   ├── main.cpp
│   ├── net/raft_stub.cpp
│   └── storage/
│       ├── compactor.cpp
│       ├── memtable.cpp
│       └── wal.cpp
├── tests/bug_fixes_test.cpp
├── deploy/k8s/statefulset.yaml
└── .github/workflows/ci.yml
Build & Test Instructions
Prerequisites (Ubuntu 24.04 / Linux)
C++20 compiler (g++ 13+ with -Werror support), cmake, ninja-build (ctest ships with CMake)

Optional for crash/stack forensics: gdb

1. Release Build & Invariant Test Suite (Matches CI)
Bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
2. Run the Node Smoke Binary
Bash
./build/kv_node
3. Debug Build & Stack/Backtrace Verification
Bash
cmake -S . -B build-dbg -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build-dbg -j
gdb -batch -ex "run" -ex "bt" ./build-dbg/kv_bug_tests
ulimit -s
4. Container Build (Docker)
Bash
docker build -t natska-kv-cloud:local .
docker run --rm natska-kv-cloud:local
Known Limitations & Next Milestones
Single-process static ring: Moving WalEngine::ring_ off the stack into static storage fixes 8 MiB stack overflows, at the cost of sharing that buffer across WalEngine instances in the same process. For multi-instance isolation without heap allocation, switch to mmap anonymous mappings.

Persistence & Networking: raft_stub.cpp models quorum math rather than RPC transport; deploy/k8s/statefulset.yaml is a minimal starter manifest (add volumeClaimTemplates, readiness/liveness probes, and pod anti-affinity for production).

## Acronyms

| Acronym | Meaning in This Project |
| :--- | :--- |
| **BSS** | Block Started by Symbol — zero-initialized static memory segment (avoids 8 MiB stack frames and heap calls) |
| **CRC32** | 32-bit Cyclic Redundancy Check — per-record integrity guard against torn tails and bit-rot |
| **GC** | Garbage Collection — reclaiming obsolete records/tombstones once safe for all snapshots |
| **KV** | Key-Value — storage data model (`Record` keys, values, tombstones, and term/index versions) |
| **LSM** | Log-Structured Merge — append-first storage architecture (WAL + MemTable + compaction) |
| **MESI** | Modified, Exclusive, Shared, Invalid — CPU cache-coherency protocol prone to false sharing |
| **MIT** | Massachusetts Institute of Technology permissive open-source license |
| **SPSC** | Single-Producer Single-Consumer — lock-free ring queue model with isolated head/tail controls |
| **SSTable** | Sorted String Table — immutable on-disk segment format in leveled compaction |
| **WAL** | Write-Ahead Log — durable append-only record log flushed with `fdatasync` before state visibility |

## License

MIT License — see [LICENSE](LICENSE).

## Write-Ahead Log (WAL) & Crash Recovery

`natska-kv-cloud` uses an append-only Write-Ahead Log (WAL) to record every **write operation** (`PUT` or **tombstone** `DELETE`) before applying it to the in-memory `MemTable`. This keeps writes sequential on disk and gives local crash recovery a deterministic replay trail without flushing the entire keyspace on every request.
![WAL_replay_and_recovery_timeline](/jpeg/WAL_replay_and_recovery_timeline.jpeg)
![WAL_records_mutations_before_SSTable_flush](/jpeg/WAL_records_mutations_before_SSTable_flush.png)

### Change Record Format

Each **change record** appended to a WAL segment contains:

* **Operation tag:** `PUT` (insert/overwrite) or `DELETE` (tombstone marker).
* **Ordering metadata:** Monotonic sequence number or `(term, index)` for idempotent replay order.
* **Payload:** Key bytes and either value bytes (`PUT`) or a tombstone flag (`DELETE`).
* **Integrity trailer:** `CRC32` checksum covering the header and payload to detect torn writes or bit-rot.

### Write Path & Segment Rotation

1. Append the **change record** to the active WAL segment and enforce durability with `fdatasync` (or configured group-commit policy).
2. Apply the **write operation** to the `MemTable` in RAM.
3. Once the `MemTable` reaches its size threshold, flush a sorted, immutable `SSTable`, rotate to a new WAL segment, and retire older segments once all their records are safely persisted and checkpointed.

### Crash Recovery & Failure Scope

On startup, `kv_node` loads existing `SSTable` files and replays **change records** from retained WAL segments in sequence / `(term, index)` order:

* **Torn tail truncation:** If a power loss leaves a partial or `CRC32`-failing **change record** at the tail of the active segment, recovery truncates back to the last verified record boundary rather than replaying half-written state.
* **Local RAM / crash recovery:** Rebuilds un-flushed **write operations** from valid WAL segments on top of persisted `SSTable` files.
* **Full disk wipe or site loss:** A WAL alone does not hold the complete historical dataset after rotation and compaction. Rebuild wiped nodes from peer replicas under strict-majority quorum/snapshot transfer, or restore from an off-node snapshot and replay archived WAL segments for point-in-time recovery.

## Write-Ahead Log (WAL) & Crash Recovery

`natska-kv-cloud` uses an append-only Write-Ahead Log (WAL) to record every **write operation** (`PUT` or **tombstone** `DELETE`) before applying it to the in-memory `MemTable`. This keeps writes sequential on disk and gives local crash recovery a deterministic replay trail without flushing the entire keyspace on every request.

### Change Record Format

Each **change record** appended to a WAL segment contains:

* **Operation tag:** `PUT` (insert/overwrite) or `DELETE` (tombstone marker).
* **Ordering metadata:** Monotonic sequence number or `(term, index)` for idempotent replay order.
* **Payload:** Key bytes and either value bytes (`PUT`) or a tombstone flag (`DELETE`).
* **Integrity trailer:** `CRC32` checksum covering the header and payload to detect torn writes or bit-rot.

### Write Path & Segment Rotation

1. Append the **change record** to the active WAL segment and enforce durability with `fdatasync` (or configured group-commit policy).
2. Apply the **write operation** to the `MemTable` in RAM.
3. Once the `MemTable` reaches its size threshold, flush a sorted, immutable `SSTable`, rotate to a new WAL segment, and retire older segments once all their records are safely persisted and checkpointed.

### Crash Recovery & Failure Scope

On startup, `kv_node` loads existing `SSTable` files and replays **change records** from retained WAL segments in sequence / `(term, index)` order:

* **Torn tail truncation:** If a power loss leaves a partial or `CRC32`-failing **change record** at the tail of the active segment, recovery truncates back to the last verified record boundary rather than replaying half-written state.
* **Local RAM / crash recovery:** Rebuilds un-flushed **write operations** from valid WAL segments on top of persisted `SSTable` files.
* **Full disk wipe or site loss:** A WAL alone does not hold the complete historical dataset after rotation and compaction. Rebuild wiped nodes from peer replicas under strict-majority quorum/snapshot transfer, or restore from an off-node snapshot and replay archived WAL segments for point-in-time recovery.

## Write-Ahead Log (WAL) & Crash Recovery

`natska-kv-cloud` uses an append-only Write-Ahead Log (WAL) to record every **write operation** (`PUT` or **tombstone** `DELETE`) before applying it to the in-memory `MemTable`. This keeps writes sequential on disk and gives local crash recovery a deterministic replay trail without flushing the entire keyspace on every request.

### Change Record Format

Each **change record** appended to a WAL segment contains:

* **Operation tag:** `PUT` (insert/overwrite) or `DELETE` (tombstone marker).
* **Ordering metadata:** Monotonic sequence number or `(term, index)` for idempotent replay order.
* **Payload:** Key bytes and either value bytes (`PUT`) or a tombstone flag (`DELETE`).
* **Integrity trailer:** `CRC32` checksum covering the header and payload to detect torn writes or bit-rot.

### Write Path & Segment Rotation

1. Append the **change record** to the active WAL segment and enforce durability with `fdatasync` (or configured group-commit policy).
2. Apply the **write operation** to the `MemTable` in RAM.
3. Once the `MemTable` reaches its size threshold, flush a sorted, immutable `SSTable`, rotate to a new WAL segment, and retire older segments once all their records are safely persisted and checkpointed.

### Crash Recovery & Failure Scope

On startup, `kv_node` loads existing `SSTable` files and replays **change records** from retained WAL segments in sequence / `(term, index)` order:

* **Torn tail truncation:** If a power loss leaves a partial or `CRC32`-failing **change record** at the tail of the active segment, recovery truncates back to the last verified record boundary rather than replaying half-written state.
* **Local RAM / crash recovery:** Rebuilds un-flushed **write operations** from valid WAL segments on top of persisted `SSTable` files.
* **Full disk wipe or site loss:** A WAL alone does not hold the complete historical dataset after rotation and compaction. Rebuild wiped nodes from peer replicas under strict-majority quorum/snapshot transfer, or restore from an off-node snapshot and replay archived WAL segments for point-in-time recovery.
