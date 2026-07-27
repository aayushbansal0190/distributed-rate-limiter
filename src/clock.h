#pragma once

// Time as an INTERFACE, where kvstore used a free now_ms() function — the
// deliberate difference, not an accident: every rate-limit decision is a pure
// function of (stored state, now), so injecting the clock lets tests place
// "now" exactly on a window boundary or one millisecond before a refill
// without sleeping. The service injects SystemClock; tests inject a fake.
class Clock {
public:
    virtual ~Clock() = default;
    virtual long long now_ms() = 0;  // wall-clock ms since the Unix epoch
};

// CLOCK_REALTIME, matching kvstore's choice: state that crosses the wire to
// kvstore (window ids, deadlines) must mean the same instant on every node,
// which a per-process monotonic clock cannot promise.
class SystemClock : public Clock {
public:
    long long now_ms() override;
};
