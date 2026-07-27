# ratelimit — a distributed rate limiter backed by my own kvstore

Multiple limiter nodes enforce **one global limit** by coordinating through
[kvstore](../KV%20(redis)/) — my RESP2-compatible, single-threaded key-value
store — instead of Redis. Pluggable algorithms (token bucket, fixed window,
sliding-window log, sliding-window counter), a deliberately-broken naive
distributed backend whose race is *measured*, and the fix implemented as
atomic commands inside the database engine itself.

```
                 ALLOW alice            ┌────────────┐
   clients ────────────────────▶  ┌─────┤ limiterd 1 ├─────┐
                                  │     └────────────┘     │
   ALLOW <remaining>              │     ┌────────────┐     │   RESP2      ┌─────────┐
   DENY  <retry_after_ms>   ◀─────┼─────┤ limiterd 2 ├─────┼─────────────▶│ kvstore │
                                  │     └────────────┘     │  INCRBY /    └─────────┘
                                  │     ┌────────────┐     │  RATELIMIT    single-threaded
                                  └─────┤ limiterd 3 ├─────┘               ⇒ every command
                                        └────────────┘                       is atomic
```

## The story in three numbers

Same harness each time: concurrent limiter instances, one shared key, global
limit **100**, thousands of requests against a real kvstore.

| backend | how it coordinates | admitted / limit 100 |
|---|---|---|
| `kv-naive` | GET state, compute, SET state | **587 (+487%)** — lost-update race |
| `kv-incr` | `INCRBY` on a window-stamped key | **100 (exact)** |
| `kv-ratelimit` | one `RATELIMIT` engine command | **100 (exact)** |

The naive backend's read-modify-write spans two network round trips; two
nodes both GET count=99, both SET 100, and the limit leaks. The fix is
architectural: move the read-modify-write *into* kvstore, where the
single-threaded event loop runs every command to completion — atomicity with
zero locks. `tests/test_race_naive.cpp` keeps the broken version measured
forever; `tests/test_atomic.cpp` re-runs the identical harness and asserts
exact admission.

## Benchmarks (`make demo`: 1 kvstore + 3 limiterd + loadgen, 12 clients, in-container)

| backend / algorithm | decisions/s | p50 | p99 |
|---|---|---|---|
| memory (per-node limit only) | 566k | 7 µs | 76 µs |
| kv-naive token_bucket | 73k | 151 µs | 328 µs |
| kv-naive sliding_counter | 69k | 157 µs | 386 µs |
| kv-incr | 112k | 88 µs | 246 µs |
| kv-ratelimit | 118k | 86 µs | 257 µs |

The ordering is the architecture: naive pays two round trips and is wrong;
`kv-incr` pays one pipelined round trip (INCRBY + EXPIRE); `kv-ratelimit`
pays one command; memory pays no network but can only promise a per-node
limit.

## Algorithms

| algorithm | state per key | boundary behavior | when |
|---|---|---|---|
| token bucket | 2 ints (milli-tokens, last_ms) | bursts up to capacity, then smooth | default; bursty clients |
| fixed window | 2 ints (window, count) | **leaks 2× at boundaries** (tested!) | cheapest; tolerant use |
| sliding log | O(limit) timestamps | exact — never over-admits | strict limits, low volume |
| sliding counter | 3 ints (window, cur, prev) | approximate, closes the 2× leak | strict-ish at scale |

All four are `IRateLimiter` strategies over an injected `IStorage` + `Clock`;
a fifth algorithm is one new class plus one factory line.

## kvstore v1.1.0 additions (Phase 3)

- `INCR key` / `INCRBY key delta` — atomic counters; overflow is an error,
  TTL survives in-place mutation, AOF logs the normalized `SET`+`PEXPIREAT`.
- `RATELIMIT key limit window_ms` → `[allowed, remaining, retry_after_ms]` —
  a whole fixed-window check-and-increment as one first-class engine command
  (the "Lua script" equivalent). All time state lives on the *server's*
  clock: nodes never contribute a timestamp, so inter-node clock skew cannot
  misalign windows.
- `tests/test_ratelimit.cpp`: 60 checks, incl. 16 concurrent clients whose
  INCRs total exactly 8000 and whose RATELIMITs admit exactly 100.

## Failure modes (Phase 5)

- **fail-open / fail-closed** — a `--fail` flag, because the right answer
  differs per endpoint (public API: open, the limiter must never become the
  outage; login: closed, over-admission is attack surface).
- **local fallback** — `--fallback-nodes N`: on outage each node limits
  locally at limit/N; global admission approximates the limit when traffic
  is even (and is honestly approximate when it isn't).
- **bounded everything** — one `--kv-timeout-ms` covers connect, send, and
  recv (the connected-but-silent server is the case that hangs people);
  a circuit breaker (3 failures → 1s cooldown) keeps a dead kvstore from
  taxing every request; reconnection is lazy on the request path, so a
  kvstore restart heals unattended.

## Build & run

kvstore's event loop is epoll, so everything that forks a real server runs
in a Linux container (same `BUILD=build-linux` convention as kvstore):

```sh
make              # build/limiterd (native)
make test         # unit + integration tests (Linux)
make docker-test  # the same, from a mac
make demo         # 1 kvstore + 3 nodes + loadgen -> the tables above (Linux)
make docker-demo  # the same, from a mac
```

Try it by hand:

```sh
./build/limiterd --port 7400 --algorithm token_bucket --limit 5 &
printf 'ALLOW alice\n' | nc 127.0.0.1 7400     # ALLOW 4
```

`limiterd` flags: `--algorithm token_bucket|fixed_window|sliding_log|sliding_counter`,
`--backend memory|kv-naive|kv-incr|kv-ratelimit`, `--limit`, `--window-ms`,
`--refill-per-sec`, `--key user|ip|composite`, `--port`, `--kv-host`,
`--kv-port`, `--kv-timeout-ms`, `--fail open|closed`, `--fallback-nodes N`.

## Layout

```
src/limiter.h            IRateLimiter + Decision (allowed, remaining, retry-after)
src/storage.h            IStorage — atomic-ish update(key, fn); the load-bearing seam
src/{token_bucket,fixed_window,sliding_log,sliding_counter}.{h,cpp}
src/memory_storage.*     hash map + mutex (exact per-process limits)
src/kvstore_storage.*    naive GET/SET backend — the measured mistake, kept
src/kv_limiters.*        atomic backends over INCRBY / RATELIMIT
src/kv_client.*          RESP2 client: pipelining, timeouts, hostile-length caps
src/failover.*           fail-open/closed + fallback + circuit breaker (Decorator)
src/kv_backend.*         owns client+limiter per connection; lazy reconnect
src/factory.* config.*   flags -> object graph (Strategy + Factory)
src/limiterd.cpp         the TCP service (thread per connection, line protocol)
bench/loadgen.cpp        load generator: throughput, p50/p99, admitted-vs-limit
demo/demo.sh             the whole cluster + both experiment tables
tests/                   8 suites, 318 checks (see DECISIONS.md per phase)
```

Design rationale, phase by phase, with the measured numbers: [DECISIONS.md](DECISIONS.md).
