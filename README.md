# cppkv

[![CI](https://github.com/jagriti12354/cppkv/actions/workflows/ci.yml/badge.svg)](https://github.com/jagriti12354/cppkv/actions/workflows/ci.yml)

A Redis-style in-memory key-value store written from scratch in C++20: a
single-threaded `epoll` reactor, a real RESP protocol parser (the same wire
format `redis-cli` and `redis-benchmark` speak), a hand-written skip list
backing sorted sets, and a bloom filter used as a fast-negative-check layer
in front of the primary hash map. Nodes scale out behind a routing proxy
that shards keys with consistent hashing, and each node can stream its
writes to a replica (see [Distributed mode](#distributed-mode-sharding--replication)).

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
  expiry on access plus an active-expiry sweep the event loop runs once a
  second (on a clock, so it also runs under sustained load).
- `FLUSHALL`; replication and introspection: `SYNC`, `ROLE`.
- Sorted sets: `ZADD`, `ZRANGE [WITHSCORES]`, `ZSCORE` — backed by a
  hand-written templated skip list (`src/store/skip_list.h`), ordered by
  `(score, member)`.
- Bloom filter (`src/store/bloom_filter.h`) sits in front of `GET`/`EXISTS`:
  a "definitely not present" answer skips the hash lookup entirely. Since
  hash map lookups are already O(1), this is a demonstrated technique more
  than a critical performance win — documented here rather than oversold.

## Distributed mode: sharding + replication

A single cppkv node is one thread. To scale out, data is split across
several nodes (sharding), and each node can have a copy (replication).

```
                      clients (redis-cli, redis-benchmark, ...)
                                     │ RESP
                         ┌───────────▼───────────┐
                         │      cppkv_proxy      │  consistent-hash ring
                         │ hash(key) → shard     │  160 vnodes per shard
                         └──┬────────┬────────┬──┘
              one pipelined │        │        │ TCP conn per shard
                    ┌───────▼──┐ ┌───▼──────┐ ┌▼─────────┐
                    │ primary A│ │ primary B│ │ primary C│  cppkv_server
                    └────┬─────┘ └────┬─────┘ └────┬─────┘
           SYNC + async  │            │            │
           write stream  ▼            ▼            ▼
                    ┌──────────┐ ┌──────────┐ ┌──────────┐
                    │ replica A│ │ replica B│ │ replica C│  --replicaof
                    └──────────┘ └──────────┘ └──────────┘
```

### Consistent hashing (`src/cluster/hash_ring.{h,cpp}`)

- Each shard is placed on a 64-bit ring at 160 points ("virtual nodes",
  hash of `"host:port#i"`). A key belongs to the first point at or after
  `hash(key)`, wrapping around: a `std::map` + `lower_bound`, O(log V).
- With `hash(key) % N`, adding a 4th shard remaps ~75% of keys. On the
  ring only the keys on arcs the new shard takes over move: ~1/N. The
  unit tests check both properties (moved fraction and that moved keys
  only go *to* the new node), plus even spread across shards.
- Hash is FNV-1a + MurmurHash3's 64-bit finalizer: stable across
  processes and machines (`std::hash` is not guaranteed to be), so any
  proxy instance routes a key to the same shard.

### Routing proxy (`src/proxy/proxy.{h,cpp}`)

- Same single-threaded epoll design as the server. Clients connect to the
  proxy as if it were one Redis.
- One shared, pipelined connection per shard (twemproxy-style). Each shard
  keeps a FIFO of who is waiting for its next reply; TCP ordering plus a
  single-threaded shard means replies come back in send order.
- Each client keeps a FIFO of reply slots. A client may pipeline commands
  to different shards that answer out of order; a reply is released only
  once all earlier slots are filled, so clients always see in-order
  replies. Replies are framed (not decoded) by `RespReplyParser`.
- Multi-key `DEL`/`EXISTS` are allowed only when every key is on the same
  shard, otherwise `-CROSSSLOT` (the Redis Cluster rule).
- `PING` is answered by the proxy; `SHARDOF key` shows which shard owns a
  key. A shard that is down returns an error instead of hanging, and is
  reconnected on the next request.

### Primary → replica replication (`src/server/event_loop.cpp`)

1. Replica starts with `--replicaof HOST:PORT`, connects, sends `SYNC`.
2. **Full sync:** the primary sends the whole dataset as commands
   (`KVStore::snapshot()`: `FLUSHALL`, then `SET ... [EX n]` / `ZADD`).
3. **Command propagation:** from then on every *successful* write
   (`SET`, `DEL`, `EXPIRE`, `ZADD`, `FLUSHALL`) is appended to each
   replica's output buffer. Snapshot and stream share one ordered TCP
   connection, so nothing is applied out of order.
4. **Asynchronous:** the primary replies to the client without waiting for
   the replica (like Redis by default). Fast, but a write acknowledged just
   before the primary crashes can be lost.
5. Replicas serve reads, reject writes with `-READONLY`, and on link loss
   reconnect every second and redo the full sync.

`ROLE` shows a node's role (primary + replica count, or replica + link
state). Output to clients and replicas is buffered and flushed once per
event-loop iteration, so a burst of commands costs one `write()` per
connection, not one per command.

### Running a cluster

```bash
# 3 primaries, each with a replica
for i in 0 1 2; do
  ./build/cppkv_server --port $((6380+i)) &
  ./build/cppkv_server --port $((6480+i)) --replicaof 127.0.0.1:$((6380+i)) &
done
./build/cppkv_proxy --port 7000 \
  --shard 127.0.0.1:6380 --shard 127.0.0.1:6381 --shard 127.0.0.1:6382 &

redis-cli -p 7000 SET user:42 alice
redis-cli -p 7000 SHARDOF user:42     # e.g. 127.0.0.1:6381
redis-cli -p 6481 GET user:42         # read it from that shard's replica
```

End-to-end tests (real processes over TCP: routing, in-order pipelining
across shards, CROSSSLOT, replication, read-only replicas, full sync of a
late replica, resync after a primary restart, proxy behaviour when a
shard is down):

```bash
python3 tests/integration/test_cluster.py build
```

### Known simplifications vs. real Redis

- String keys and sorted-set keys live in separate namespaces rather than
  a single type-checked keyspace.
- Single-threaded reactor only — no thread-per-core scaling; scale-out is
  by adding shards behind the proxy.
- RESP2 only (no RESP3), and inline commands are whitespace-split with no
  quoting support.
- No automatic failover: if a primary dies its replica keeps the data and
  serves reads, but nothing promotes it (Redis uses Sentinel for this).
- The shard list is static; adding a shard re-routes ~1/N of keys but
  doesn't migrate their data.
- Replication always does a full sync on (re)connect — no replication
  backlog / partial resync (`PSYNC`) — and replicas expire keys on their
  own clock instead of waiting for the primary's `DEL`.
- No output-buffer limit: a replica that stops reading makes the
  primary's buffer for it grow without bound.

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

### Cluster benchmark

[`benchmarks/run_cluster_benchmark.sh`](benchmarks/run_cluster_benchmark.sh)
measures replication overhead (the same primary with and without one
replica attached, alternating each trial) and throughput through the proxy
over 3 shards, each with a replica. Same 100,000 requests / 50 clients,
plus `-r 100000` so keys spread across shards. Every run starts from
`FLUSHALL`. Medians of 5 trials, WSL2, 8 vCPUs.

**Without pipelining** (`P=1`, the default, same as the single-node table
above) — [`cluster_results.txt`](benchmarks/cluster_results.txt):

| Config                         |    SET/s |    GET/s | p50 (SET) |
|--------------------------------|---------:|---------:|----------:|
| primary alone                  |   57,110 |   57,837 |  0.45 ms  |
| primary + 1 replica            |   59,488 |   53,533 |  0.41 ms  |
| proxy → 3 shards (+ replicas)  |   59,559 |   59,172 |  0.67 ms  |

**With pipelining** (`P=16 ./benchmarks/run_cluster_benchmark.sh`) —
[`cluster_results_P16.txt`](benchmarks/cluster_results_P16.txt):

| Config                         |    SET/s |    GET/s |
|--------------------------------|---------:|---------:|
| primary alone                  |  787,402 |  892,857 |
| primary + 1 replica            |  714,286 |  826,446 |
| proxy → 3 shards (+ replicas)  |  502,513 |  595,238 |

What the numbers say:

- **Without pipelining the server is not the bottleneck.** Each of the 50
  clients waits for a reply before sending again, so throughput is set by
  round-trip latency over WSL2's loopback, not by server CPU. Replication
  cost disappears into the noise here.
- **Measurement trap found on the way:** the first runs showed the primary
  getting ~25% *faster* with a replica attached, GET included (which never
  replicates). An unrelated `yes > /dev/null` gave the same speedup: any
  second busy process keeps WSL2's vCPUs out of deep idle states. The
  script now runs such a spinner in every config, and these numbers are
  with it. (That's also why these single-node numbers are higher than the
  31K/23K in the table above, which ran without one.)
- **Saturated (P=16), replication costs ~9% of SET throughput** (787K →
  714K). It's small because propagation is a buffer append per write, and
  the replica's socket is flushed once per event-loop iteration rather than
  once per command. GET also dropped ~7% with no replication work on GETs,
  so part of that gap is the replica process competing for the machine.
- **The proxy adds latency, not throughput, on one machine.** Without
  pipelining it adds ~0.2 ms p50 (an extra hop). Saturated, the single
  proxy thread is the cap (~500K/s): it parses, re-encodes and frames every
  request and reply, about twice the per-request work of a shard. With all
  shards on the same box there is no extra hardware to scale onto; real
  scale-out needs shards on separate machines and either several proxies
  or client-side routing (how Redis Cluster avoids a proxy).

## Layout

```
src/
  store/    skip_list.h, bloom_filter.h (header-only), kv_store.{h,cpp}
  protocol/ resp_parser.{h,cpp}, resp_reply_parser.{h,cpp}, resp_writer.{h,cpp}
  cluster/  hash_ring.{h,cpp} (consistent hashing)
  server/   event_loop.{h,cpp} (epoll reactor + replication), connection.{h,cpp},
            net_util.{h,cpp}
  proxy/    proxy.{h,cpp} (routing proxy)
  main.cpp, proxy_main.cpp
tests/      GoogleTest suite — skip list, bloom filter, RESP parsers, KVStore,
            hash ring; integration/test_cluster.py (multi-process, end to end)
benchmarks/ run_benchmark.sh, results.txt, run_cluster_benchmark.sh
```
