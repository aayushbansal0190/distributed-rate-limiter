#include "factory.h"

#include "fixed_window.h"
#include "sliding_counter.h"
#include "sliding_log.h"
#include "token_bucket.h"

std::unique_ptr<IRateLimiter> make_limiter(const LimiterConfig& cfg,
                                           IStorage& storage, Clock& clock) {
    switch (cfg.algorithm) {
        case Algorithm::TokenBucket:
            return std::make_unique<TokenBucketLimiter>(
                storage, clock, cfg.limit,
                cfg.refill_per_sec >= 0 ? cfg.refill_per_sec : cfg.limit);
        case Algorithm::FixedWindow:
            return std::make_unique<FixedWindowLimiter>(storage, clock, cfg.limit,
                                                        cfg.window_ms);
        case Algorithm::SlidingLog:
            return std::make_unique<SlidingWindowLogLimiter>(storage, clock,
                                                             cfg.limit, cfg.window_ms);
        case Algorithm::SlidingCounter:
            return std::make_unique<SlidingWindowCounterLimiter>(
                storage, clock, cfg.limit, cfg.window_ms);
    }
    return nullptr;  // unreachable: the enum is exhaustive
}
