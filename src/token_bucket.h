#pragma once

#include "clock.h"
#include "limiter.h"
#include "storage.h"

// Token bucket: a bucket of `capacity` tokens, refilled continuously at
// `refill_per_sec`; each request spends one token. Allows bursts up to
// `capacity`, then smooths to the refill rate — the classic "bursty but
// bounded" shape (fixed window allows bursts too, but 2x ones, at the
// boundary, by accident).
//
// LAZY refill: no timers, no background thread. Tokens owed since last
// access are computed ON access from (now - last_ms) — state is two numbers
// and the bucket costs nothing while idle. State: "milli_tokens last_ms".
// Milli-tokens (integer thousandths) instead of a double: refill for 100ms
// at 3/s is exactly 300 milli-tokens, where floats would accumulate drift
// and serialize ambiguously.
class TokenBucketLimiter : public IRateLimiter {
public:
    // refill_per_sec == 0 is legal: a bucket that never refills (used by
    // tests to get exact admission counts with no time dependence).
    TokenBucketLimiter(IStorage& storage, Clock& clock, long long capacity,
                       long long refill_per_sec);

    Decision allow(const std::string& key) override;

private:
    IStorage& storage_;
    Clock& clock_;
    long long capacity_;
    long long refill_per_sec_;
};
