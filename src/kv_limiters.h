#pragma once

#include "clock.h"
#include "kv_client.h"
#include "limiter.h"

// The Phase 3 backends: the fix for the naive backend's lost-update race.
// Both deliberately BYPASS IStorage — that interface promises an atomic
// read-modify-write, and the honest way to keep the promise across nodes is
// to not do the read-modify-write client-side at all. The state transition
// moves INTO kvstore, where the single-threaded event loop runs each command
// to completion: atomicity by architecture, no locks anywhere.

// Option A — Redis parity (how real Redis rate limiting worked pre-Lua):
// INCRBY on a window-stamped key, "rl:{key}:{window_id}", plus a TTL for
// cleanup. The window id (now / window_ms) rides in the KEY, so increments
// from every node land on the same counter and the counter can never be
// "reset" by a stale write — old windows just age out via TTL.
//
// Two commands per decision (INCRBY + EXPIRE on first hit) — pipelined into
// ONE round trip. The residual honesty note: the window id comes from the
// NODE's clock, so skewed nodes could stamp different windows. Option B
// removes even that.
class KvIncrFixedWindowLimiter : public IRateLimiter {
public:
    KvIncrFixedWindowLimiter(KvClient& client, Clock& clock, long long limit,
                             long long window_ms)
        : client_(client), clock_(clock), limit_(limit), window_ms_(window_ms) {}

    Decision allow(const std::string& key) override;

private:
    KvClient& client_;
    Clock& clock_;
    long long limit_;
    long long window_ms_;
};

// Option B — the flex: one first-class engine command, RATELIMIT key limit
// window_ms, this kvstore's equivalent of "ship the logic as a Lua script".
// One round trip, and ALL time state lives on the server's clock (the first
// hit starts the window, the deny reads its TTL back as retry-after) —
// limiter nodes never contribute a timestamp, so inter-node clock skew
// cannot misalign windows at all.
class KvRatelimitLimiter : public IRateLimiter {
public:
    KvRatelimitLimiter(KvClient& client, long long limit, long long window_ms)
        : client_(client), limit_(limit), window_ms_(window_ms) {}

    Decision allow(const std::string& key) override;

private:
    KvClient& client_;
    long long limit_;
    long long window_ms_;
};
