#include "failover.h"

Decision FailoverLimiter::allow(const std::string& key) {
    long long now = clock_.now_ms();
    if (breaker_open_until_ > now) {
        // Breaker open: don't even pay the timeout to ask a dead backend.
        return degraded_decision(key);
    }

    Decision d = inner_->allow(key);
    if (d.backend_ok) {
        consecutive_failures_ = 0;
        breaker_open_until_ = 0;
        return d;
    }

    if (++consecutive_failures_ >= threshold_) {
        breaker_open_until_ = now + cooldown_ms_;
    }
    return degraded_decision(key);
}

Decision FailoverLimiter::degraded_decision(const std::string& key) {
    Decision d;
    if (fallback_) {
        d = fallback_->allow(key);
    } else if (policy_ == FailPolicy::Open) {
        d.allowed = true;
        d.remaining = -1;  // unknown — we're not counting anything
    } else {
        d.allowed = false;
        d.retry_after_ms = cooldown_ms_;  // honest hint: when we'll try again
    }
    d.backend_ok = false;  // observable: this was policy, not arithmetic
    return d;
}
