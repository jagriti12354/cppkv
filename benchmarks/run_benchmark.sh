#!/usr/bin/env bash
# Starts cppkv_server and runs redis-benchmark against it, saving raw output
# to benchmarks/results.txt. Run from the repo root after building:
#   cmake -B build && cmake --build build -j
#   ./benchmarks/run_benchmark.sh
set -euo pipefail

PORT=6380
SERVER_BIN="$(dirname "$0")/../build/cppkv_server"
RESULTS_FILE="$(dirname "$0")/results.txt"

if [[ ! -x "$SERVER_BIN" ]]; then
  echo "cppkv_server not built. Run: cmake -B build && cmake --build build -j" >&2
  exit 1
fi

if ! command -v redis-benchmark >/dev/null; then
  echo "redis-benchmark not found. Install with: sudo apt install -y redis-tools" >&2
  exit 1
fi

"$SERVER_BIN" --port "$PORT" &
SERVER_PID=$!
trap 'kill "$SERVER_PID" 2>/dev/null || true' EXIT

# Give the server a moment to bind the listening socket.
for _ in $(seq 1 20); do
  if redis-cli -p "$PORT" PING >/dev/null 2>&1; then
    break
  fi
  sleep 0.1
done

echo "Running redis-benchmark against cppkv_server on port $PORT..."
redis-benchmark -p "$PORT" -t ping,set,get,zadd -n 100000 -q | tee "$RESULTS_FILE"

echo "Results saved to $RESULTS_FILE"
