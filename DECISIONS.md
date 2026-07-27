# DECISIONS

One paragraph per phase, written when the phase's tests went green.

## Phase 0 — delivery form + RESP2 client

The limiter ships as a **standalone TCP service** (`limiterd`) rather than a
library: a library would be simpler, but a service is what makes "distributed"
demonstrable — N limiterd processes enforcing one global limit through one
kvstore. The client (`KvClient`) is the mirror image of kvstore's server-side
protocol code: the server parses commands and serializes replies, the client
serializes commands and parses replies, and the reply parser reuses the same
contracts that made the server parser testable — stateless three-way
Complete/Incomplete/Error results, absolute-index cursors for pipelining, and
hard caps on hostile length prefixes. The RESP constants are copied, not
`#include`d from the kvstore tree, so this repo stands alone; the price is a
two-line duplication, and byte-exact encoder tests pin the two implementations
to the same wire format. Because kvstore's event loop is epoll, everything
that forks a real server runs in a Linux container (`make docker-test`),
mirroring kvstore's own `BUILD=build-linux` convention. One departure from
kvstore: transport failures close the connection immediately — after a framing
error or timeout the stream position is unknowable, so reconnect is the only
honest recovery for a client (a server can just drop the peer).

## Phase 1 — single-node limiter LLD

Two interfaces carry the whole design. `IRateLimiter` is the Strategy seam
(four algorithms, one `allow(key)` contract; the factory is the only file
that knows the concrete types, so a fifth algorithm is one class plus one
factory line). `IStorage` is the more opinionated call: its core operation is
`update(key, fn)` — an atomic read-modify-write — because every algorithm's
hot path has exactly that shape, and making atomicity the INTERFACE's promise
sets up the entire distributed story: `InMemoryStorage` keeps the promise
with a mutex (exact limits under 8 threads, proven in `test_threaded`), while
Phase 2's naive kvstore backend will silently break it across nodes. Time is
injected (`Clock`) so tests can sit on a window boundary without sleeping;
all state arithmetic is integer milli-units (milli-tokens, milli-counts)
because floats drift and serialize ambiguously; corrupt stored state parses
as "absent" and self-heals rather than crashing or admitting forever. The
edge suite pins the famous behaviors as passing tests: fixed window admits
2x at a boundary (documented leak), sliding log refuses the same scenario
exactly, sliding counter refuses it approximately with O(1) state, token
bucket refills with millisecond precision and survives the wall clock
jumping backward.

## Phase 2 — the naive kvstore backend, broken on purpose

`KvstoreStorage` implements `IStorage::update` the obvious way — GET, compute,
SET — and the whole point of the phase is that the obvious way is wrong:
between the two round trips another node can GET the same stale count, and
both SETs land, one silently erasing the other. `test_race_naive` reproduces
this against a real kvstore and keeps the measurement in the suite forever:
**8 limiter instances x 250 requests against a limit of 100 admitted 479
requests — +379% over-admission** (loopback, in-container; the leak scales
with concurrency x round-trip time, since every RTT-wide GET→SET gap is a
window for a lost update). The test asserts the leak EXISTS (`admitted >
limit`) rather than asserting correctness, so the broken approach stays
documented as a passing test — if it ever fails, the naive path accidentally
became atomic, which would be its own surprise. Concurrency comes from
threads each owning a private connection rather than separate processes; to
the single-threaded kvstore a connection is a connection, and the demo script
later shows the same leak across real limiterd processes.

## Phase 3 — atomicity moves into the engine (kvstore v1.1.0)

The fix is architectural, not defensive: stop doing the read-modify-write on
the client at all. kvstore's event loop is single-threaded, so every command
already runs to completion before the next is touched — the primitive was
free, kvstore just didn't expose the right commands. Option A adds
`INCR`/`INCRBY` (Redis parity, pre-Lua style): the window id rides in the KEY
(`rl:key:now/window`), every node's increment lands on the same counter, and
the INCRBY reply IS the caller's admission number — decided atomically
server-side. TTL is cleanup only; correctness comes from the key. Option B
adds `RATELIMIT key limit window_ms`, this engine's answer to "ship the logic
as a Lua script" but as a first-class command: check-and-increment plus
window bookkeeping in one round trip, replying `[allowed, remaining,
retry_after_ms]`. B also kills the last clock dependency — the first hit
starts the window on the SERVER's clock and the deny path reads the TTL back
as retry-after, so limiter nodes never contribute a timestamp and inter-node
skew cannot misalign windows (option A still stamps windows with the node
clock). Engine details that mattered: in-place mutations preserve TTL via a
helper that logs the AOF-normalized form (SET + absolute PEXPIREAT), INCR
overflow is an error rather than a wrap (a negative counter would wave
everything through), and the window reset is ordinary lazy-expiry — no
bespoke reset path to get wrong. Numbers: the Phase 2 harness (8 nodes x 250
requests, limit 100) goes from **479 admitted (+379%) on the naive path to
exactly 100 on both atomic paths**; kvstore's suite gains `test_ratelimit`
(60 checks), including 16 concurrent clients whose INCRs land at exactly
8000 and whose RATELIMIT calls admit exactly 100.

## Phase 4 — the service, and the numbers

`limiterd` is thread-per-connection with blocking I/O — the deliberate
opposite of kvstore's single-threaded epoll loop, because the two programs
have opposite shapes: the kvstore hot path is CPU-light fan-in from many
sockets (an event loop's home turf), while a limiter decision blocks on one
kvstore round trip, which an event loop would only complicate. Each
connection owns its entire stack (KvClient included), so threads share
nothing except the mutex-guarded local storage that the memory backend and
the Phase 5 fallback use on purpose. The wire protocol is one line each way
(`ALLOW <user> [ip]` -> `ALLOW <remaining>` | `DENY <retry_after_ms>`) —
demoable with netcat. `make demo` numbers (3 limiterd processes + 1 kvstore +
loadgen, 12 clients, in-container on a mac): correctness — global limit 100,
6000 requests: **kv-naive admitted 587 (+487%), kv-incr and kv-ratelimit
exactly 100**; throughput — **memory 566k decisions/s (p50 7us), kv-ratelimit
118k/s (p50 86us, p99 257us), kv-incr 112k/s, kv-naive ~70k/s**. The ordering
tells the architecture story: naive pays two kvstore round trips
(GET+SET) and is also wrong; kv-incr pays one pipelined round trip; kv-
ratelimit pays one command; memory pays no network at all but enforces only a
per-node limit.

## Phase 5 — failure modes

Outage policy is a Decorator (`FailoverLimiter`) around any limiter, not code
inside the algorithms — the algorithms stay pure arithmetic. The ladder on
backend failure: a configured local fallback limiter at limit/N (each node
keeps limiting; if traffic is even across N nodes the global admission
approximates the configured limit — approximate on purpose, anywhere between
limit/N and limit under skew), else fail-open (availability over protection —
right for most public APIs, where the limiter must never become the outage),
else fail-closed (protection over availability — right for login endpoints
and anything where over-admission is an attack surface). That the answer
differs per endpoint is exactly why it's a flag and not a constant. Two
mechanical pieces make the policy affordable: KvClient bounds connect AND
every send/recv with one timeout (a connected-but-silent server is the case
that catches people — SO_RCVTIMEO, verified against a real blackhole
listener), and a circuit breaker (3 consecutive failures -> skip the backend
for 1s, one trial after cooldown) so a dead kvstore costs three timeouts
total, not one per request. Reconnection is lazy, on the request path
(`KvBackendLimiter`): a kvstore restart heals with no operator action, which
the suite proves by killing and restarting a real server around a live
limiter object.
