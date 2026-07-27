// The thread-safety proof: N threads hammer ONE key through ONE limiter and
// the admission count must be EXACT — not "about the limit", exactly it.
// This is what InMemoryStorage's under-the-mutex read-modify-write buys, and
// it's the single-process guarantee that Phase 2 shows BREAKING the moment
// the same read-modify-write spans a network.
#include <atomic>
#include <thread>
#include <vector>

#include "../src/fixed_window.h"
#include "../src/memory_storage.h"
#include "../src/sliding_log.h"
#include "../src/token_bucket.h"

#include "fake_clock.h"
#include "test.h"

static const int THREADS = 8;
static const int TRIES_PER_THREAD = 500;

// Runs THREADS x TRIES_PER_THREAD allow() calls against `lim` on `key`,
// returns the total admitted.
static long long hammer(IRateLimiter& lim, const std::string& key) {
    std::atomic<long long> admitted{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; t++) {
        threads.emplace_back([&] {
            for (int i = 0; i < TRIES_PER_THREAD; i++) {
                if (lim.allow(key).allowed) admitted++;
            }
        });
    }
    for (auto& th : threads) th.join();
    return admitted;
}

int main() {
    // Each case pins time still (fake clock / zero refill) so the only
    // variable is interleaving — any lost update shows up as a wrong count.
    {
        InMemoryStorage st;
        FakeClock clk(0);
        FixedWindowLimiter lim(st, clk, 100, 3600 * 1000);
        CHECK_EQ(hammer(lim, "k"), 100);
    }
    {
        InMemoryStorage st;
        FakeClock clk(0);
        TokenBucketLimiter lim(st, clk, 100, 0);  // no refill: exactly capacity
        CHECK_EQ(hammer(lim, "k"), 100);
    }
    {
        InMemoryStorage st;
        FakeClock clk(0);
        SlidingWindowLogLimiter lim(st, clk, 50, 3600 * 1000);
        CHECK_EQ(hammer(lim, "k"), 50);
    }
    {
        // Two keys through one limiter concurrently: budgets never bleed
        // into each other.
        InMemoryStorage st;
        FakeClock clk(0);
        FixedWindowLimiter lim(st, clk, 100, 3600 * 1000);
        std::atomic<long long> a{0}, b{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < THREADS; t++) {
            threads.emplace_back([&, t] {
                const std::string key = (t % 2 == 0) ? "alice" : "bob";
                std::atomic<long long>& counter = (t % 2 == 0) ? a : b;
                for (int i = 0; i < TRIES_PER_THREAD; i++) {
                    if (lim.allow(key).allowed) counter++;
                }
            });
        }
        for (auto& th : threads) th.join();
        CHECK_EQ(a.load(), 100);
        CHECK_EQ(b.load(), 100);
    }
    return test_summary("test_threaded");
}
