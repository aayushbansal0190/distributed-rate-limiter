#pragma once

#include "clock.h"
#include "limiter.h"
#include "storage.h"

// Sliding window COUNTER (Cloudflare's approximation): keep only two fixed-
// window counters — current and previous — and estimate the trailing
// window's count as
//
//     prev_count * (fraction of the trailing window still overlapping the
//                   previous fixed window) + cur_count
//
// i.e. assume the previous window's requests arrived uniformly. Two-ish
// numbers of state (vs the log's O(limit)) and the fixed window's 2x
// boundary burst collapses to at most a small approximation error — the
// estimate is exact when traffic really is uniform, and errs toward
// STRICTER at a boundary following a late burst (the uniform assumption
// spreads that burst backward into the overlap). State:
// "window_start cur_count prev_count".
class SlidingWindowCounterLimiter : public IRateLimiter {
public:
    SlidingWindowCounterLimiter(IStorage& storage, Clock& clock, long long limit,
                                long long window_ms);

    Decision allow(const std::string& key) override;

private:
    IStorage& storage_;
    Clock& clock_;
    long long limit_;
    long long window_ms_;
};
