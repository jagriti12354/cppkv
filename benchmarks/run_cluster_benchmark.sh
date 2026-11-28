#!/usr/bin/env bash
# Measures (1) replication overhead on a single primary and (2) throughput
# through the routing proxy over 3 shards. Saves raw redis-benchmark output
# to benchmarks/cluster_results.txt. Run from the repo root after building:
#   cmake -B build && cmake --build build -j
#   ./benchmarks/run_cluster_benchmark.sh [BUILD_DIR]
#
# Same parameters as run_benchmark.sh: 100,000 requests, 50 clients, no
# pipelining. -r spreads keys over 100k random names so the proxy actually
# fans out across shards (without -r every request hits one key).
set -euo pipefail

BUILD_DIR="${1:-$(dirname "$0")/../build}"
SERVER="$BUILD_DIR/cppkv_server"
PROXY="$BUILD_DIR/cppkv_proxy"
P="${P:-1}"  # redis-benchmark -P (pipeline depth)
RESULTS="$(dirname "$0")/cluster_results$([[ $P == 1 ]] || echo "_P$P").txt"
N=100000
C=50
R=100000

for bin in "$SERVER" "$PROXY"; do
  [[ -x "$bin" ]] || { echo "$bin not built" >&2; exit 1; }
done
command -v redis-benchmark >/dev/null || {
  echo "redis-benchmark not found. Install with: sudo apt install -y redis-tools" >&2
  exit 1
}

PIDS=()
cleanup() { for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done; wait 2>/dev/null || true; }
trap cleanup EXIT

wait_port() {
  for _ in $(seq 1 50); do
    redis-cli -p "$1" PING >/dev/null 2>&1 && return 0
    sleep 0.1
  done
  echo "port $1 never came up" >&2; exit 1
}

start() {  # start <port> <binary> [args...]
  local port=$1; shift
  "$@" >/dev/null 2>&1 &
  PIDS+=($!)
  wait_port "$port"
}

TRIALS="${TRIALS:-3}"
SAMPLES="$(mktemp)"

replica_count() { redis-cli -p "$1" ROLE | sed -n 2p; }

# run <label> <port> <ports to FLUSHALL first...>
# Every run starts from an empty store, so each one does the same work
# (fresh inserts + hash-map growth); otherwise whichever config runs second
# only overwrites existing keys and looks faster.
run() {
  local label=$1 port=$2
  shift 2
  for p in "$@"; do redis-cli -p "$p" FLUSHALL >/dev/null; done
  local out
  out="$(redis-benchmark -p "$port" -t set,get -n "$N" -c "$C" -r "$R" -P "$P" -q 2>/dev/null \
    | tr '\r' '\n' | grep -E "requests per second")"
  echo "[$label]" | tee -a "$RESULTS"
  echo "$out" | tee -a "$RESULTS"
  echo "$out" | awk -v l="$label" '{sub(":", "", $1); print l "\t" $1 "\t" $2}' >> "$SAMPLES"
}

median() {  # median <label> <SET|GET>
  awk -F'\t' -v l="$1" -v t="$2" '$1 == l && $2 == t {print $3}' "$SAMPLES" | sort -n \
    | awk '{v[NR] = $1} END {print (NR % 2) ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2}'
}

: > "$RESULTS"
echo "redis-benchmark -n $N -c $C -r $R -P $P, $TRIALS trials, $(nproc) CPUs, $(uname -r)" \
  | tee -a "$RESULTS"

# Keep one CPU busy with an unrelated spinner for the whole run. On WSL2
# (and laptops generally) any second busy process keeps vCPUs out of deep
# idle states, which by itself speeds the server up ~20% -- including GET,
# which replication never touches. Without this, attaching a replica looks
# like it makes the primary *faster*. With the spinner in every config, the
# remaining difference is the cost of replication itself.
yes >/dev/null &
PIDS+=($!)

# 1. Replication overhead: the same primary with and without a replica,
#    alternating each trial so drift (thermal, WSL noise) hits both equally.
start 6390 "$SERVER" --port 6390
for t in $(seq 1 "$TRIALS"); do
  run "primary alone" 6390 6390

  "$SERVER" --port 6490 --replicaof 127.0.0.1:6390 >/dev/null 2>&1 &
  REPLICA_PID=$!
  PIDS+=("$REPLICA_PID")
  until [[ "$(replica_count 6390)" == "1" ]]; do sleep 0.1; done
  run "primary + 1 replica" 6390 6390
  # Sanity check: the replica ends up with the same keys as the primary
  # (async, so give it a moment to drain).
  sleep 0.5
  keys="$(seq -f "key:%012g" 0 999 | tr '\n' ' ')"
  # shellcheck disable=SC2086
  on_primary="$(redis-cli -p 6390 EXISTS $keys)"
  # shellcheck disable=SC2086
  on_replica="$(redis-cli -p 6490 EXISTS $keys)"
  echo "replica check: $on_primary/1000 probe keys on primary, $on_replica on replica" \
    | tee -a "$RESULTS"
  kill "$REPLICA_PID"
  wait "$REPLICA_PID" 2>/dev/null || true
  until [[ "$(replica_count 6390)" == "0" ]]; do sleep 0.1; done
done

# 2. Proxy over 3 shards, each a primary with one replica.
for i in 0 1 2; do
  start $((6391 + i)) "$SERVER" --port $((6391 + i))
  start $((6491 + i)) "$SERVER" --port $((6491 + i)) --replicaof 127.0.0.1:$((6391 + i))
done
start 7000 "$PROXY" --port 7000 --shard 127.0.0.1:6391 --shard 127.0.0.1:6392 --shard 127.0.0.1:6393
for t in $(seq 1 "$TRIALS"); do
  run "proxy -> 3 shards + replicas" 7000 6391 6392 6393
done

{
  echo
  echo "== median of $TRIALS trials (requests/sec) =="
  printf "%-32s %10s %10s\n" "config" "SET" "GET"
  for l in "primary alone" "primary + 1 replica" "proxy -> 3 shards + replicas"; do
    printf "%-32s %10.0f %10.0f\n" "$l" "$(median "$l" SET)" "$(median "$l" GET)"
  done
} | tee -a "$RESULTS"
rm -f "$SAMPLES"

echo "Results saved to $RESULTS"
