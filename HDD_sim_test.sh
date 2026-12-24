#!/usr/bin/env bash
set -euo pipefail

SAMPLES="${1:-20}"
DM_PATH="${SST_DM_PATH:-/mnt/sstable_hdd_sim/sst_0001.bin}"
SDA_PATH="${SST_SDA_PATH:-/home/natska/natska-kv-cloud/build/sst_0001.bin}"
BIN="${SST_BIN:-./build/sstable_hdd_sim_test}"

if [ ! -x "$BIN" ]; then
  echo "ERROR: executable not found or not built: $BIN" >&2
  echo "Build first: cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j\"$(nproc)\"" >&2
  exit 1
fi

run_bench() {
  local label="$1"
  local path="$2"
  local n="$3"
  local tmp
  tmp=$(mktemp)

  mkdir -p "$(dirname "$path")"

  for _ in $(seq 1 "$n"); do
    SST_SIM_PATH="$path" "$BIN"
  done | awk -v label="$label" -v out="$tmp" '
    /flush=/ {
      match($0, /flush=([0-9]+) us, cold read=([0-9]+) us/, m)
      f = m[1] + 0; r = m[2] + 0
      fs += f; rs += r
      if (c == 0 || f < fmin) fmin = f; if (f > fmax) fmax = f
      if (c == 0 || r < rmin) rmin = r; if (r > rmax) rmax = r
      print r >> out
      c++
    }
    END {
      if (c > 0)
        printf "%-10s n=%-2d flush(min/avg/max)=%.0f/%.1f/%.0f us  read(min/avg/max)=%.0f/%.1f/%.0f us\n",
               label, c, fmin, fs/c, fmax, rmin, rs/c, rmax
    }'

  sort -n "$tmp" | awk -v label="$label" '
    function ceil_rank(n, p,    x, idx) {
      x = n * p
      idx = int(x)
      if (x > idx) idx++
      if (idx < 1) idx = 1
      if (idx > n) idx = n
      return idx
    }
    { a[NR] = $1 }
    END {
      if (NR > 0) {
        p50_idx = ceil_rank(NR, 0.50)
        p99_idx = ceil_rank(NR, 0.99)
        printf "  %-8s read P50=%.0f us (idx %d/%d)  P99=%.0f us (idx %d/%d)\n",
               label, a[p50_idx], p50_idx, NR, a[p99_idx], p99_idx, NR
      }
    }'

  rm -f "$tmp"
}

echo "=== SSTable HDD Sim Benchmark (n=${SAMPLES}, ceiling nearest-rank) ==="
run_bench "dm-0" "$DM_PATH" "$SAMPLES"
run_bench "sda2-ext4" "$SDA_PATH" "$SAMPLES"
