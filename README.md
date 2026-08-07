# cppkv

[![CI](https://github.com/jagriti12354/cppkv/actions/workflows/ci.yml/badge.svg)](https://github.com/jagriti12354/cppkv/actions/workflows/ci.yml)

A Redis-style in-memory key-value store written from scratch in C++20: a
single-threaded `epoll` reactor, a real RESP protocol parser (the same wire
format `redis-cli` and `redis-benchmark` speak), a hand-written skip list
backing sorted sets, and a bloom filter used as a fast-negative-check layer
in front of the primary hash map.

## Architecture

```
              ┌───────────────────────────┐
 TCP clients →│   EventLoop (epoll, LT)   │  single-threaded reactor
              │  accept / read / write    │
              └─────────────┬─────────────┘
                             │ raw bytes per connection
              ┌─────────────▼─────────────┐
              │      RespParser            │  incremental: partial reads,
              │  (multibulk + inline)      │  pipelining, RESP framing
              └─────────────┬─────────────┘
                             │ parsed command (vector<string>)
              ┌─────────────▼─────────────┐
              │         KVStore            │  command dispatch
              │  ┌───────────┬──────────┐ │
              │  │unordered_ │BloomFilter│ │  GET/EXISTS fast-negative
              │  │map<str,   │(fast miss)│ │  check before hash lookup
              │  │str>       └──────────┘ │
              │  └───────────┘             │
              │  ┌────────────────────┐   │
              │  │ SkipList<ZSetMember>│  │  ZADD/ZRANGE/ZSCORE —
              │  │ per zset key        │  │  mirrors how real Redis
              │  └────────────────────┘   │  backs ZSETs with a skip list
              └─────────────┬─────────────┘
                             │ RESP-encoded reply
              ┌─────────────▼─────────────┐
              │       RespWriter           │
              └───────────────────────────┘
```

`cppkv_core` (the store + protocol layers) is a networking-free static
library with no socket code in it at all, so it's fully unit-testable
without spinning up a server — `event_loop`/`connection` are the only
pieces that touch sockets, and those are verified with `redis-cli` and
`redis-benchmark` against the live server instead.

### Commands implemented

- Core KV: `PING`, `SET` (with optional `EX seconds`), `GET`, `DEL`,
  `EXISTS`, `EXPIRE`, `TTL` — backed by `std::unordered_map`, with lazy
  expiry on access plus a periodic active-expiry sweep driven off the
  event loop's `epoll_wait` timeout.
- Sorted sets: `ZADD`, `ZRANGE [WITHSCORES]`, `ZSCORE` — backed by a
  hand-written templated skip list (`src/store/skip_list.h`), ordered by
  `(score, member)`.
- Bloom filter (`src/store/bloom_filter.h`) sits in front of `GET`/`EXISTS`:
  a "definitely not present" answer skips the hash lookup entirely. Since
  hash map lookups are already O(1), this is a demonstrated technique more
  than a critical performance win — documented here rather than oversold.

### Known simplifications vs. real Redis

- String keys and sorted-set keys live in separate namespaces rather than
  a single type-checked keyspace.
- Single-threaded reactor only — no thread-per-core scaling (noted as
  future work, not implemented, to keep scope tight).
- RESP2 only (no RESP3), and inline commands are whitespace-split with no
  quoting support.

## Building

Requires a C++20 compiler and CMake ≥ 3.16. Tested with GCC 13.3 on Ubuntu
24.04 (WSL). Unit tests use GoogleTest, fetched automatically via
`FetchContent`.

```bash
cmake -B build
cmake --build build -j
```

Run the unit tests:

```bash
./build/cppkv_tests
# or: cd build && ctest
```

Run the server (default port 6380, override with `--port`):

```bash
./build/cppkv_server --port 6380
```

Talk to it with a real Redis client:

```bash
redis-cli -p 6380 SET foo bar
redis-cli -p 6380 GET foo
redis-cli -p 6380 ZADD leaderboard 100 alice 200 bob
redis-cli -p 6380 ZRANGE leaderboard 0 -1 WITHSCORES
```

## Benchmark

`epoll` requires Linux, so this was built and benchmarked inside WSL2
Ubuntu 24.04 (not bare-metal Linux — WSL2's virtualized network stack adds
overhead vs. a native loopback, so these numbers are conservative, not a
ceiling). Measured with the real `redis-benchmark` tool against a running
`cppkv_server` instance, single-threaded, default 50 concurrent clients,
100,000 requests per test:

```bash
redis-benchmark -p 6380 -t ping,set,get,zadd -n 100000 -q
```

| Command       | Requests/sec | p50 latency |
|---------------|-------------:|------------:|
| PING (inline) |      31,980  |   0.687 ms  |
| PING (mbulk)  |      33,750  |   0.663 ms  |
| SET           |      31,377  |   0.727 ms  |
| GET           |      23,730  |   0.927 ms  |
| ZADD          |      31,646  |   0.727 ms  |

Raw output: [`benchmarks/results.txt`](benchmarks/results.txt). Reproduce
with [`benchmarks/run_benchmark.sh`](benchmarks/run_benchmark.sh) after
building.

## Layout

```
src/
  store/    skip_list.h, bloom_filter.h (header-only), kv_store.{h,cpp}
  protocol/ resp_parser.{h,cpp}, resp_writer.{h,cpp}
  server/   event_loop.{h,cpp} (epoll reactor), connection.{h,cpp}
  main.cpp
tests/      GoogleTest suite — skip list, bloom filter, RESP parser, KVStore
benchmarks/ run_benchmark.sh, results.txt
```
