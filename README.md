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

```text
natska-kv-cloud/
├── CMakeLists.txt
├── Dockerfile
├── HDD_sim_test.sh
├── include/kv/engine.hpp
├── src/
│   ├── main.cpp
│   ├── net/raft_stub.cpp
│   └── storage/
│       ├── compactor.cpp
│       ├── memtable.cpp
│       └── wal.cpp
├── tests/
│   ├── bug_fixes_test.cpp
│   ├── wal_replay_test.cpp
│   ├── wal_gc_test.cpp
│   └── sstable_hdd_sim_test.cpp
├── deploy/k8s/statefulset.yaml
└── .github/workflows/ci.yml
```

## Build & Test Instructions

### Prerequisites

- Ubuntu 24.04 / Linux, C++20 compiler (`g++ 13+` with `-Werror`), `cmake`, `ninja-build` (`ctest` ships with CMake).
- Optional for crash/stack forensics: `gdb`.

### 1. Release Build & Invariant Test Suite (Matches CI)

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### 2. Run the Node Smoke Binary

```bash
./build/kv_node
```

### 3. Debug Build & Stack/Backtrace Verification

```bash
cmake -S . -B build-dbg -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build-dbg -j
gdb -batch -ex "run" -ex "bt" ./build-dbg/kv_bug_tests
ulimit -s
```

### 4. Container Build (Docker)

```bash
docker build -t natska-kv-cloud:local .
docker run --rm natska-kv-cloud:local
```

## Known Limitations & Next Milestones

- **Single-process static ring:** Moving `WalEngine::ring_` off the stack into static storage fixes 8 MiB stack overflows, at the cost of sharing that buffer across `WalEngine` instances in the same process. For multi-instance isolation without heap allocation, switch to `mmap` anonymous mappings.
- **Persistence & Networking:** `raft_stub.cpp` models quorum math rather than RPC transport; `deploy/k8s/statefulset.yaml` is a minimal starter manifest (add `volumeClaimTemplates`, readiness/liveness probes, and pod anti-affinity for production).
 (Ubuntu 24.04 / Linux)
C++20 compiler (g++ 13+ with -Werror support), cmake, ninja-build (ctest ships with CMake)

- Optional for crash/stack forensics: `gdb`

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



- **Persistence & Networking:** raft_stub.cpp models quorum math rather than RPC transport; deploy/k8s/statefulset.yaml is a minimal starter manifest (add volumeClaimTemplates, readiness/liveness probes, and pod anti-affinity for production).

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

## SSTable HDD Simulation Results

Simulated HDD behavior via a 1 GiB `ext4` loop + `dm-delay` target (`dm-0`, `sstable_hdd_sim`, `rotational=1`) compared against `/home/natska/natska-kv-cloud/build` on `/dev/sda2` (`ext4`, `mq-deadline`, `nr_requests=64`), measured with `./HDD_sim_test.sh` using **ceiling nearest-rank** `P50`/`P99` indexing and `Release` (`-O3 -DNDEBUG -Werror`) builds.

### Ceiling Nearest-Rank Runs (`tests/sstable_hdd_sim_test.cpp`)

| Run | Target | Flush min / avg / max (µs) | Read min / avg / max (µs) | Read P50 (µs) | Read P99 (µs) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `n=20` | `dm-0` (`sstable_hdd_sim`) | `111043 / 124574.8 / 161506` | `7337 / 8083.9 / 8905` | `7939` (10/20) | `8905` (20/20) |
| `n=20` | `sda2-ext4` | `30550 / 41580.8 / 49249` | `73 / 1909.8 / 18386` | `79` (10/20) | `18386` (20/20) |
| `n=30` | `dm-0` (`sstable_hdd_sim`) | `109124 / 133735.5 / 517250` | `7382 / 8259.3 / 9365` | `8570` (15/30) | `9365` (30/30) |
| `n=30` | `sda2-ext4` | `31618 / 40377.0 / 48869` | `67 / 1087.2 / 15992` | `70` (15/30) | `15992` (30/30) |

### Key Takeaways & Test Status

* **Median vs. tail:** `sda2-ext4` leads at `P50` (`70–79 µs` vs. `7,939–8,570 µs`), but repeated `O_TRUNC` + `fdatasync` runs still produce `15.9–18.4 ms` `P99` read spikes on `sda2-ext4` and a `517.2 ms` flush max on `dm-0`.
* **CTest suite:** `kv_bug_tests`, `wal_replay_test`, and `wal_gc_test` all pass (`100% tests passed, 0 tests failed out of 3`).

## Concurrency & P99 Discipline

- **No shared-mutex hot path:** Keep per-shard or SPSC ring isolation (`alignas(64)` / cache-line padding, static/preallocated buffers, no `malloc`/`new` on the fast path).
- **Bounded background concurrency:** Separate flush/compaction queues with explicit rate limits and backpressure so background threads can't blow up `P99`.
- **Deterministic tests:** Add one `CTest` (`sharded_worker_gc_test`) proving concurrent producers + background flush/GC watermark safety (no race, no premature WAL deletion).

## Invented Fault Harnesses (Results & Test Instructions)

$$
\mathbf{T}_{\text{fault}} = \sum_{k=1}^{4} \tau_k = 0.00 + 0.15 + 0.00 + 0.00 = 0.15\text{ s}, \quad \mathcal{R}_{\text{fault}} = \frac{4}{4} = 1.0\text{ pu}
$$

Pass rate: **100%** (4/4)

| Harness ($k$) | Status | $\tau_k$ (s) | $\tau_k / T_{\text{fault}}$ | Invariant / Injected Fault | Command |
| :--- | :---: | :---: | :---: | :--- | :--- |
| `resurrection_gc_test` | Passed | $0.00$ | 0.0% | Out-of-order flush watermark quarantine ($50 \to 40$) | `ctest --test-dir build -R resurrection_gc_test --output-on-failure` |
| `torn_extent_storm_test` | Passed | $0.15$ | 100.0% | Mid-header bit-flip + `fdatasync` + exact `fstat` truncation | `ctest --test-dir build -R torn_extent_storm_test --output-on-failure` |
| `noisy_neighbor_shard_test` | Passed | $0.00$ | 0.0% | Isolated `std::atomic` SPSC shards (`alignas(64)`), backpressure, $P_{99}$ | `ctest --test-dir build -R noisy_neighbor_shard_test --output-on-failure` |
| `abi_drift_guard_test` | Passed | $0.00$ | 0.0% | `standard_layout`, `sizeof == 24`, `offsetof`, v2 canary rejection | `ctest --test-dir build -R abi_drift_guard_test --output-on-failure` |

![Invented_Faults](/jpeg/Invented_Faults.png)

### Per-Test Instructions

- **`resurrection_gc_test` (`0.00 s`):** Build with `cmake --build build --target resurrection_gc_test -j"$(nproc)"` and run `ctest --test-dir build -R resurrection_gc_test --output-on-failure`. Injects a regressed watermark (`50` then `40`) and asserts segments above `durable_flushed_seq` are quarantined rather than deleted.
- **`torn_extent_storm_test` (`0.15 s`):** Build with `cmake --build build --target torn_extent_storm_test -j"$(nproc)"` and run `ctest --test-dir build -R torn_extent_storm_test --output-on-failure`. Writes framed records with `fdatasync`, flips a bit inside frame 2's `seq` field in `/tmp/natska_torn_extent_storm.bin`, and verifies the scanner halts at `seq == 101` and truncates to `2 * sizeof(Frame)`.
- **`noisy_neighbor_shard_test` (`0.00 s`):** Build with `cmake --build build --target noisy_neighbor_shard_test -j"$(nproc)"` and run `ctest --test-dir build -R noisy_neighbor_shard_test --output-on-failure`. Floods bounded shard 0 to trigger backpressure drops while asserting shard 1 drains all pushed items and reports ceiling nearest-rank `P99` in microseconds.
- **`abi_drift_guard_test` (`0.00 s`):** Build with `cmake --build build --target abi_drift_guard_test -j"$(nproc)"` and run `ctest --test-dir build -R abi_drift_guard_test --output-on-failure`. Enforces `WireHeaderV1` layout/size/offset `static_assert`s under `-O3 -DNDEBUG -Werror` and verifies the version canary rejects `version == 2`.

## Summary by Pillar

$$\mathbf{T}_{\text{suite}} = \sum_{i=1}^{4} \mathbf{t}_i = 2.08 + 0.04 + 0.45 + 0.30 = 2.87\text{ s}, \quad \frac{N_{\text{pass}}}{N_{\text{total}}} = \frac{4 + 2 + 3 + 4}{13} = 1.0\text{ pu}$$ (100%)

| Pillar ($i$) | Targets ($n_i$) | Pass Ratio ($p_i / n_i$) | $\sum t_i$ (s) | Share of Wall Time ($\sum t_i / T_{\text{suite}}$) | Verified Targets |
| :--- | :---: | :---: | :---: | :---: | :--- |
| 1. Core KV & Durability | $4$ | 4/4 (100%) | $2.08$ | 72.5% | `kv_bug_tests` (0.04), `wal_replay_test` (1.92), `wal_gc_test` (0.03), `durability_recovery_test` (0.09) |
| 2. Concurrency & Backpressure | $2$ | 2/2 (100%) | $0.04$ | 1.4% | `sharded_worker_gc_test` (0.02), `cache_concurrency_test` (0.02) |
| 3. Storage Physics & Diagnostics | $3$ | 3/3 (100%) | $0.45$ | 15.7% | `sstable_hdd_sim_test` (0.19), `storage_physics_tail_test` (0.25), `systems_diagnostics_test` (0.01) |
| 4. Invented Fault Harnesses | $4$ | 4/4 (100%) | $0.30$ | 10.5% | `resurrection_gc_test` (0.00), `torn_extent_storm_test` (0.15), `noisy_neighbor_shard_test` (0.00), `abi_drift_guard_test` (0.00) |
| **Total ($\sum$)** | **$13$** | **13/13 (100%)** | **$2.87$** | **1.0 pu (100%)** | Release `-O3 -DNDEBUG -Werror` (`2.87s` total) |


## CTest Suite Results

Latest full suite run (`Release -O3 -DNDEBUG -Werror`, working tree): **13/13 passed (100%)**, total wall time `2.87 sec`.

Release (`-O3 -DNDEBUG -Werror`) test suite status after adding the sharded SPSC flush/compaction worker test and making `sstable_hdd_sim_test` self-contained via `/tmp/natska_sst_0001.bin` (with `SST_SIM_PATH` override):

| Test Target | Status | Time (sec) | Notes |
| :--- | :--- | :--- | :--- |
| `kv_bug_tests` | Passed | `0.04` | Core KV invariants & regression checks |
| `wal_replay_test` | Passed | `1.92` | `CRC32` framing, torn-tail truncation, monotonic replay |
| `wal_gc_test` | Passed | `0.03` | Rotation & `durable_flushed_seq` watermark GC guards |
| `sstable_hdd_sim_test` | Passed | `0.19` | Self-contained fallback path (`/tmp/natska_sst_0001.bin`, `SST_SIM_PATH`) |
| `sharded_worker_gc_test` | Passed | `0.02` | Static SPSC rings (`alignas(64)`, 124B pad, `& MASK`), backpressure, monotonic GC |
| `cache_concurrency_test` | Passed | `0.02` | SPSC isolation (`alignas(64)`, 124B pad, `& MASK`), `NDEBUG` safety |
| `durability_recovery_test` | Passed | `0.09` | `CRC32` replay, torn-tail truncation, WAL GC watermark |
| `storage_physics_tail_test` | Passed | `0.25` | `pwrite`/`fdatasync` ceiling nearest-rank `P50`/`P99` tail test |
| `systems_diagnostics_test` | Passed | `0.01` | Bounded fault telemetry ring & non-blocking drop guard |
| `resurrection_gc_test` | Passed | `0.00` | Out-of-order flush watermark quarantine & resurrection guard |
| `torn_extent_storm_test` | Passed | `0.15` | Pre-CRC framing hash, mid-header bit-flip halt, exact `fstat` post-truncate |
| `noisy_neighbor_shard_test` | Passed | `0.00` | `std::atomic` SPSC isolation (`alignas(64)`), hot-shard backpressure, cold-shard `P99` |
| `abi_drift_guard_test` | Passed | `0.00` | `standard_layout`, `sizeof == 24`, `offsetof` locks, version-gated canary |

![kv_bug_tests](/jpeg/kv_bug_tests.png)


Verification matrix mapping private-cloud C++ storage, concurrency, and I/O tail-latency failure modes to deterministic `CTest` targets and benchmark harnesses in `natska-kv-cloud`:

| B | I | N | G | O |
| :--- | :--- | :--- | :--- | :--- |
| **False sharing** (`MESI` ping-pong) | **Torn WAL tail** (`CRC32` mismatch) | **P99 ≠ P50** (tail jitter) | **Write amplification** (`WAF > 1`) | **Compaction stall** (L0 backlog) |
| **`fdatasync` storm** (group commit) | **Tombstone leak** (un-GC'd deletes) | **Stack overflow** (8 MiB ring) | **Lock contention** (mutex hot path) | **Premature WAL GC** (lost flush) |
| **Page-cache lie** (`O_DIRECT` check) | **Metadata jitter** (`O_TRUNC` / journal) | **FREE: Invariant > Peak MB/s** | **Backpressure** (bounded queues) | **Quorum / split-brain** (`(term, index)`) |
| **Short write / `EINTR`** (`pwrite` loop) | **Read amplification** (cold block seeks) | **Heap churn** (`malloc` on fast path) | **Silent `NDEBUG` bug** (`assert` drop) | **Clock/queue skew** (`mq-deadline`) |
| **Segment rotation** (manifest fence) | **Cache-line pad** (`alignas(64)`) | **Watchdog / panic** (kernel telemetry) | **Bitmask wrap** (`& MASK`, no `%`) | **Replay order** (idempotent log) |

## C++ Storage & Infra Bingo Card (5×5)\n\n"
    "Custom bottleneck and tail-latency checklist created for `natska-kv-cloud` "
    "(2026-12-24, generated with Gemini) to map real private-cloud storage/database "
    "failure modes to deterministic C++20 tests and measurements:
![Storage_InfraBingoCard](/jpeg/C++Storage_InfraBingoCard(5×5).png)
## Memory-Ordering Boundary (x86-64 TSO vs. Explicit Atomics)

- **Hardware TSO (single-host hot path):** Experimental blind-sync SPSC ideas rely on x86-64 Total Store Order store ordering, cache-line isolation (`alignas(64)`, 124B padding), static power-of-two `& MASK` rings, and zero hot-path heap allocations.
- **Explicit atomic ordering (default/verified path):** `natska-kv-cloud` tests use `std::atomic` `acquire`/`release` handoffs (and avoid `atomic_ref` UB on shared ring indices) so compiler reordering and cross-thread visibility remain well-defined under `-O3 -DNDEBUG -Werror` and ThreadSanitizer.
- **Distributed ordering (separate concern):** Hardware TSO is not a distributed Timestamp Oracle (TSO); cross-node durability and recovery stay anchored to monotonic `seq`, `CRC32` framing, `fdatasync`, and `durable_flushed_seq` GC watermarks.
