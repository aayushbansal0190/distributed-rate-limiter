// Edge-behavior suites for all four algorithms against InMemoryStorage with
// a fake clock: window boundaries (fixed window's famous 2x leak — shown on
// purpose, then shown FIXED by both sliding variants), refill precision,
// retry-after honesty, clock jumps, and garbage-state self-healing.
#include "../src/fixed_window.h"
#include "../src/memory_storage.h"
#include "../src/sliding_counter.h"
#include "../src/sliding_log.h"
#include "../src/token_bucket.h"

#include "fake_clock.h"
#include "test.h"

// ---- fixed window ------------------------------------------------------

static void test_fixed_window_basics() {
    InMemoryStorage st;
    FakeClock clk(0);
    FixedWindowLimiter lim(st, clk, 3, 1000);

    // Exactly `limit` in one window, remaining counts down.
    Decision d = lim.allow("k");
    CHECK(d.allowed);
    CHECK_EQ(d.remaining, 2);
    CHECK(lim.allow("k").allowed);
    d = lim.allow("k");
    CHECK(d.allowed);
    CHECK_EQ(d.remaining, 0);

    // 4th is denied, and retry-after points at the window edge exactly.
    clk.set(400);
    d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK_EQ(d.retry_after_ms, 600);

    // Crossing the edge resets the counter.
    clk.set(1000);
    d = lim.allow("k");
    CHECK(d.allowed);
    CHECK_EQ(d.remaining, 2);

    // Keys are independent buckets.
    CHECK(lim.allow("other").allowed);
}

static void test_fixed_window_boundary_leak() {
    // THE flaw this algorithm is famous for, demonstrated as a passing test:
    // limit 10/s, yet 20 requests land inside the 200ms span [900, 1100) —
    // 2x the limit in far less than a window. The two sliding algorithms
    // below get this exact scenario and refuse it.
    InMemoryStorage st;
    FakeClock clk(900);
    FixedWindowLimiter lim(st, clk, 10, 1000);

    int admitted = 0;
    for (int i = 0; i < 10; i++) {  // burst at the end of window [0, 1000)
        if (lim.allow("k").allowed) admitted++;
    }
    clk.set(1000);
    for (int i = 0; i < 10; i++) {  // burst at the start of window [1000, 2000)
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 20);  // 2x leak: real, measured, documented
}

static void test_fixed_window_garbage_state_heals() {
    InMemoryStorage st;
    FakeClock clk(0);
    // A hand-SET corrupt value must read as "no state", not crash or admit
    // infinitely.
    st.update("k", [](const std::string&, bool) { return "not a counter"; });
    FixedWindowLimiter lim(st, clk, 2, 1000);
    CHECK(lim.allow("k").allowed);
    CHECK(lim.allow("k").allowed);
    CHECK(!lim.allow("k").allowed);
}

// ---- token bucket ------------------------------------------------------

static void test_token_bucket_burst_then_refill() {
    InMemoryStorage st;
    FakeClock clk(0);
    TokenBucketLimiter lim(st, clk, 5, 1);  // 5-token bucket, 1 token/sec

    // Full bucket: burst of exactly `capacity`.
    for (int i = 0; i < 5; i++) CHECK(lim.allow("k").allowed);
    Decision d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK_EQ(d.retry_after_ms, 1000);  // empty bucket, 1 token/s: exactly 1s away

    // 999ms is not enough — retry-after must round UP, never promise early.
    clk.set(999);
    d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK_EQ(d.retry_after_ms, 1);
    clk.set(1000);
    CHECK(lim.allow("k").allowed);
}

static void test_token_bucket_refill_precision() {
    InMemoryStorage st;
    FakeClock clk(0);
    TokenBucketLimiter lim(st, clk, 10, 10);  // 10/s = 1 token per 100ms

    for (int i = 0; i < 10; i++) CHECK(lim.allow("k").allowed);
    CHECK(!lim.allow("k").allowed);

    // 100ms mints exactly ONE token — integer milli-token math, no drift.
    clk.advance(100);
    CHECK(lim.allow("k").allowed);
    CHECK(!lim.allow("k").allowed);

    // 90ms mints none; the missing 10ms is honored precisely.
    clk.advance(90);
    Decision d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK_EQ(d.retry_after_ms, 10);
}

static void test_token_bucket_never_overfills() {
    InMemoryStorage st;
    FakeClock clk(0);
    TokenBucketLimiter lim(st, clk, 3, 100);

    CHECK(lim.allow("k").allowed);  // touch the key so refill has a base
    clk.advance(3600 * 1000);       // an hour idle at 100 tokens/s...
    int admitted = 0;
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 3);  // ...still capped at capacity, not 360k tokens
}

static void test_token_bucket_clock_backwards() {
    InMemoryStorage st;
    FakeClock clk(10000);
    TokenBucketLimiter lim(st, clk, 2, 1);

    CHECK(lim.allow("k").allowed);
    clk.set(5000);  // NTP yanks the wall clock back 5s
    // No negative refill, no crash — the bucket just holds still.
    CHECK(lim.allow("k").allowed);
    CHECK(!lim.allow("k").allowed);
}

static void test_token_bucket_zero_refill() {
    InMemoryStorage st;
    FakeClock clk(0);
    TokenBucketLimiter lim(st, clk, 4, 0);  // never refills

    int admitted = 0;
    for (int i = 0; i < 100; i++) {
        clk.advance(1000);
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 4);
    CHECK_EQ(lim.allow("k").retry_after_ms, -1);  // "never" — no honest hint exists
}

// ---- sliding window log ------------------------------------------------

static void test_sliding_log_exactness() {
    InMemoryStorage st;
    FakeClock clk(0);
    SlidingWindowLogLimiter lim(st, clk, 3, 1000);

    clk.set(0);
    CHECK(lim.allow("k").allowed);
    clk.set(100);
    CHECK(lim.allow("k").allowed);
    clk.set(200);
    CHECK(lim.allow("k").allowed);

    // Full: deny, and retry-after names the instant the OLDEST entry expires.
    clk.set(300);
    Decision d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK_EQ(d.retry_after_ms, 700);  // t=0 entry dies at t=1000

    // Window is half-open: at exactly t=1000 the t=0 entry is out.
    clk.set(1000);
    CHECK(lim.allow("k").allowed);
    // But t=100 and t=200 are still in — only one slot opened.
    CHECK(!lim.allow("k").allowed);
}

static void test_sliding_log_closes_boundary_leak() {
    // The EXACT scenario fixed window leaked 2x on — same numbers.
    InMemoryStorage st;
    FakeClock clk(900);
    SlidingWindowLogLimiter lim(st, clk, 10, 1000);

    int admitted = 0;
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    clk.set(1000);
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 10);  // no window in time ever saw more than `limit`
}

// ---- sliding window counter --------------------------------------------

static void test_sliding_counter_dampens_boundary() {
    // Same boundary-burst scenario once more: the approximation also refuses
    // the second burst, because at t=1000 the previous window still carries
    // full weight (10 * 1.0 + 0 = 10 >= limit).
    InMemoryStorage st;
    FakeClock clk(900);
    SlidingWindowCounterLimiter lim(st, clk, 10, 1000);

    int admitted = 0;
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    clk.set(1000);
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 10);
}

static void test_sliding_counter_decay() {
    InMemoryStorage st;
    FakeClock clk(0);
    SlidingWindowCounterLimiter lim(st, clk, 10, 1000);

    // Fill window [0, 1000) to its limit.
    for (int i = 0; i < 10; i++) {
        clk.set(i * 100);  // uniform arrivals — the estimate's home turf
        CHECK(lim.allow("k").allowed);
    }

    // Halfway through the next window the previous one weighs 1/2: estimate
    // 10*0.5 + 0 = 5, so exactly 5 more fit.
    clk.set(1500);
    int admitted = 0;
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 5);

    // Deny's retry hint is sane: positive, no farther than the window edge.
    Decision d = lim.allow("k");
    CHECK(!d.allowed);
    CHECK(d.retry_after_ms > 0 && d.retry_after_ms <= 1000);
}

static void test_sliding_counter_stale_windows_reset() {
    InMemoryStorage st;
    FakeClock clk(0);
    SlidingWindowCounterLimiter lim(st, clk, 5, 1000);

    for (int i = 0; i < 5; i++) CHECK(lim.allow("k").allowed);
    CHECK(!lim.allow("k").allowed);

    // Two-plus windows of silence: both counters are stale, full limit again.
    clk.set(2500);
    int admitted = 0;
    for (int i = 0; i < 10; i++) {
        if (lim.allow("k").allowed) admitted++;
    }
    CHECK_EQ(admitted, 5);
}

int main() {
    test_fixed_window_basics();
    test_fixed_window_boundary_leak();
    test_fixed_window_garbage_state_heals();
    test_token_bucket_burst_then_refill();
    test_token_bucket_refill_precision();
    test_token_bucket_never_overfills();
    test_token_bucket_clock_backwards();
    test_token_bucket_zero_refill();
    test_sliding_log_exactness();
    test_sliding_log_closes_boundary_leak();
    test_sliding_counter_dampens_boundary();
    test_sliding_counter_decay();
    test_sliding_counter_stale_windows_reset();
    return test_summary("test_algorithms");
}
