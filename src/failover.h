#pragma once

#include <memory>

#include "clock.h"
#include "config.h"
#include "limiter.h"

// Phase 5: what a limiter node does when its backend is gone. A Decorator
// over any IRateLimiter — the algorithms stay pure; outage policy is a
// separate, composable concern.
//
// Policy ladder on backend failure (Decision.backend_ok == false):
//   1. If a local `fallback` limiter is provided, use it. limiterd builds it
//      at limit/N (N = --fallback-nodes): each node keeps limiting locally,
//      and if traffic spreads evenly across N nodes the GLOBAL admission
//      still approximates the configured limit. Approximate on purpose —
//      skewed traffic makes the effective global limit anywhere between
//      limit/N (all traffic on one node) and limit (perfectly even).
//   2. Otherwise fail OPEN (allow: availability over protection — never let
//      the limiter be the outage) or fail CLOSED (deny: protection over
//      availability — an unprotected backend is worse than rejected users).
//      Which is right depends on what's behind the limiter; that's why it's
//      config, not code.
//
// Circuit breaker: after `threshold` consecutive failures the backend is not
// even tried for `cooldown_ms` — without this, a dead backend taxes EVERY
// request with a full connect/receive timeout, which is exactly the "slow
// kvstore stalls the request path" failure Phase 5 exists to prevent. One
// trial request after the cooldown closes the breaker on success.
//
// NOT thread-safe, by design: limiterd builds one per connection (each
// connection owns its KvClient anyway), so the breaker state needs no lock.
class FailoverLimiter : public IRateLimiter {
public:
    FailoverLimiter(std::unique_ptr<IRateLimiter> inner, FailPolicy policy,
                    Clock& clock, std::unique_ptr<IRateLimiter> fallback = nullptr,
                    int threshold = 3, long long cooldown_ms = 1000)
        : inner_(std::move(inner)), fallback_(std::move(fallback)),
          policy_(policy), clock_(clock), threshold_(threshold),
          cooldown_ms_(cooldown_ms) {}

    Decision allow(const std::string& key) override;

private:
    Decision degraded_decision(const std::string& key);

    std::unique_ptr<IRateLimiter> inner_;
    std::unique_ptr<IRateLimiter> fallback_;  // nullptr = blanket open/closed
    FailPolicy policy_;
    Clock& clock_;
    int threshold_;
    long long cooldown_ms_;
    int consecutive_failures_ = 0;
    long long breaker_open_until_ = 0;  // 0 = breaker closed
};
