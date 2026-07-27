#pragma once

#include <string>

// The verdict for one request. More than a bool on purpose: DENY without
// retry_after forces clients to guess-and-hammer, and `remaining` is what an
// HTTP front end would surface as X-RateLimit-Remaining.
struct Decision {
    bool allowed = false;
    long long remaining = 0;        // requests left after this one (best effort)
    long long retry_after_ms = 0;   // when denied: how long until a retry can pass
    bool backend_ok = true;         // false = the decision is a POLICY fallback,
                                    // not a computed one (storage unreachable —
                                    // Phase 5's fail-open/fail-closed hook)
};

// The Strategy interface. Every algorithm — and every backend flavor of every
// algorithm — is just "a thing that decides allow(key)". Callers (the service
// loop, the tests, the load generator) never know which one they hold, which
// is exactly what lets a config flag swap token bucket for sliding window.
class IRateLimiter {
public:
    virtual ~IRateLimiter() = default;
    virtual Decision allow(const std::string& key) = 0;
};
