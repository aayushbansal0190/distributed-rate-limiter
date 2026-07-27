#pragma once

#include "clock.h"
#include "limiter.h"
#include "storage.h"

// Sliding window LOG: keep the timestamp of every admitted request, admit a
// new one iff fewer than `limit` timestamps fall inside the trailing
// window_ms. This is the EXACT algorithm — no boundary leak, no
// approximation: at no instant do more than `limit` admissions exist in any
// window_ms-long span. The price is memory: O(limit) timestamps per key
// where the others store two or three numbers. That trade — exactness for
// O(limit) state — is the whole reason SlidingWindowCounter exists.
// State: the admitted timestamps themselves, ascending, space-separated.
class SlidingWindowLogLimiter : public IRateLimiter {
public:
    SlidingWindowLogLimiter(IStorage& storage, Clock& clock, long long limit,
                            long long window_ms);

    Decision allow(const std::string& key) override;

private:
    IStorage& storage_;
    Clock& clock_;
    long long limit_;
    long long window_ms_;
};
