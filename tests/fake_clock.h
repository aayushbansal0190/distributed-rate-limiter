// The payoff of injecting Clock: tests place "now" exactly on a window
// boundary, one ms before a refill, or BACKWARD — no sleeping, no flakiness.
#pragma once

#include "../src/clock.h"

class FakeClock : public Clock {
public:
    explicit FakeClock(long long start_ms = 0) : t_(start_ms) {}
    long long now_ms() override { return t_; }
    void set(long long ms) { t_ = ms; }
    void advance(long long ms) { t_ += ms; }

private:
    long long t_;
};
