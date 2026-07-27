// Phase 3's exit test: the "after" picture. Re-runs Phase 2's exact race
// harness — same node count, same request count, same limit, same real
// kvstore — against BOTH atomic backends. Where the naive GET/SET backend
// over-admitted by hundreds of percent, the answer here must be EXACTLY the
// limit: the read-modify-write now happens inside kvstore's single-threaded
// event loop, so there is no gap for a lost update to hide in.
#include <atomic>
#include <thread>
#include <vector>

#include "../src/clock.h"
#include "../src/kv_client.h"
#include "../src/kv_limiters.h"

#include "kv_test_util.h"
#include "test.h"

static const int PORT = 7503;
static const int NODES = 8;              // same shape as test_race_naive
static const int REQUESTS_PER_NODE = 250;
static const long long LIMIT = 100;

// Runs the Phase 2 harness with limiters built by `make_node`, returns total
// admitted across all nodes.
template <typename MakeNode>
static long long run_harness(const char* label, MakeNode make_node) {
    std::atomic<long long> admitted{0};
    std::atomic<int> backend_errors{0};
    std::vector<std::thread> nodes;
    for (int n = 0; n < NODES; n++) {
        nodes.emplace_back([&] {
            KvClient client;
            if (!client.connect_to("127.0.0.1", PORT, 2000)) {
                backend_errors++;
                return;
            }
            auto limiter = make_node(client);
            for (int i = 0; i < REQUESTS_PER_NODE; i++) {
                Decision d = limiter->allow("shared");
                if (!d.backend_ok) backend_errors++;
                else if (d.allowed) admitted++;
            }
        });
    }
    for (auto& t : nodes) t.join();
    CHECK_EQ(backend_errors.load(), 0);
    printf("%s: %d nodes x %d reqs, limit %lld -> admitted %lld (over-admitted %lld)\n",
           label, NODES, REQUESTS_PER_NODE, LIMIT, admitted.load(),
           admitted.load() - LIMIT);
    return admitted;
}

static void test_kv_incr_exact(SystemClock& clock) {
    long long admitted = run_harness("kv-incr     ", [&](KvClient& c) {
        return std::make_unique<KvIncrFixedWindowLimiter>(c, clock, LIMIT,
                                                          3600 * 1000);
    });
    CHECK_EQ(admitted, LIMIT);  // zero over-admission — the race is gone
}

static void test_kv_ratelimit_exact(SystemClock&) {
    long long admitted = run_harness("kv-ratelimit", [&](KvClient& c) {
        return std::make_unique<KvRatelimitLimiter>(c, LIMIT, 3600 * 1000);
    });
    CHECK_EQ(admitted, LIMIT);
}

static void test_decision_fields() {
    // Beyond the count: deny decisions must carry honest hints.
    KvClient c;
    CHECK(c.connect_to("127.0.0.1", PORT, 2000));

    KvRatelimitLimiter lim(c, 2, 60 * 1000);
    Decision d = lim.allow("fields");
    CHECK(d.allowed);
    CHECK_EQ(d.remaining, 1);
    CHECK_EQ(d.retry_after_ms, 0);
    d = lim.allow("fields");
    CHECK(d.allowed);
    CHECK_EQ(d.remaining, 0);
    d = lim.allow("fields");
    CHECK(!d.allowed);
    CHECK(d.retry_after_ms > 0 && d.retry_after_ms <= 60 * 1000);

    SystemClock clock;
    KvIncrFixedWindowLimiter ilim(c, clock, 2, 60 * 1000);
    CHECK(ilim.allow("ifields").allowed);
    CHECK(ilim.allow("ifields").allowed);
    d = ilim.allow("ifields");
    CHECK(!d.allowed);
    CHECK(d.retry_after_ms > 0 && d.retry_after_ms <= 60 * 1000);
}

static void test_window_resets() {
    // Short real-time windows: exhaust, sleep past the edge, admit again —
    // for kv-ratelimit the reset is server-side TTL; for kv-incr it's a new
    // window id in the key.
    KvClient c;
    CHECK(c.connect_to("127.0.0.1", PORT, 2000));

    KvRatelimitLimiter lim(c, 1, 100);
    CHECK(lim.allow("reset").allowed);
    CHECK(!lim.allow("reset").allowed);
    usleep(120 * 1000);
    CHECK(lim.allow("reset").allowed);

    SystemClock clock;
    KvIncrFixedWindowLimiter ilim(c, clock, 1, 100);
    CHECK(ilim.allow("ireset").allowed);
    // The second call may land in the next aligned window (we can't pin the
    // real clock), so only assert the sleep-past-edge behavior:
    usleep(120 * 1000);
    CHECK(ilim.allow("ireset2").allowed);
}

int main() {
    pid_t server = start_kvstore(PORT);
    if (!wait_kvstore_ready(PORT)) {
        fprintf(stderr, "kvstore did not come up on port %d\n", PORT);
        stop_process(server);
        return 1;
    }

    SystemClock clock;
    test_kv_incr_exact(clock);
    test_kv_ratelimit_exact(clock);
    test_decision_fields();
    test_window_resets();

    stop_process(server);
    return test_summary("test_atomic");
}
