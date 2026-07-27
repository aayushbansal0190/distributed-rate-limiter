#pragma once

#include "clock.h"
#include "limiter.h"
#include "storage.h"

// Fixed window: count requests in [window_start, window_start + window_ms);
// the counter resets when the clock crosses into the next window. Cheapest
// possible state (two numbers) and the famous flaw: a client can spend the
// full limit in the last instant of one window and again in the first
// instant of the next — 2x the limit inside one window-length span. The
// Phase 1 test suite demonstrates that leak on purpose; the sliding-window
// algorithms exist to close it.
//
// Windows are ALIGNED (start = now - now % window_ms), not per-key rolling:
// alignment makes window identity a pure function of the clock, which is
// what lets distributed nodes agree on "which window is this" without
// coordinating (Phase 3 builds its kvstore keys from exactly this identity).
// State: "window_start count".
class FixedWindowLimiter : public IRateLimiter {
public:
    FixedWindowLimiter(IStorage& storage, Clock& clock, long long limit,
                       long long window_ms);

    Decision allow(const std::string& key) override;

private:
    IStorage& storage_;
    Clock& clock_;
    long long limit_;
    long long window_ms_;
};
