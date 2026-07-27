// Phase 2's exit test — and deliberately NOT a test of correct behavior.
//
// This test DOCUMENTS the lost-update race in the naive GET/compute/SET
// backend by reproducing it against a real kvstore and asserting that the
// limit LEAKS. It is the "before" measurement that Phase 3's atomic
// commands must drive to zero (test_atomic re-runs this exact harness and
// asserts exactness). If this test ever FAILS, the naive path accidentally
// became atomic — which would be its own surprise worth investigating.
//
// The setup mirrors production shape: several limiter instances, each with
// its OWN connection to one shared kvstore, all enforcing one global limit
// on one key. Concurrency comes from threads here (fast, reliable to
// reproduce); the demo script shows the same leak across separate limiterd
// PROCESSES — the kvstore can't tell the difference, a connection is a
// connection.
#include <atomic>
#include <thread>
#include <vector>

#include "../src/clock.h"
#include "../src/fixed_window.h"
#include "../src/kv_client.h"
#include "../src/kvstore_storage.h"

#include "kv_test_util.h"
#include "test.h"

static const int PORT = 7502;
static const int NODES = 8;              // concurrent limiter instances
static const int REQUESTS_PER_NODE = 250;
static const long long LIMIT = 100;

int main() {
    pid_t server = start_kvstore(PORT);
    if (!wait_kvstore_ready(PORT)) {
        fprintf(stderr, "kvstore did not come up on port %d\n", PORT);
        stop_process(server);
        return 1;
    }

    // One hour-long window: every request lands in the same window, so with
    // a CORRECT backend exactly LIMIT of them would be admitted.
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
            KvstoreStorage storage(client);
            SystemClock clock;
            FixedWindowLimiter limiter(storage, clock, LIMIT, 3600 * 1000);
            for (int i = 0; i < REQUESTS_PER_NODE; i++) {
                Decision d = limiter.allow("shared");
                if (!d.backend_ok) backend_errors++;
                else if (d.allowed) admitted++;
            }
        });
    }
    for (auto& t : nodes) t.join();
    stop_process(server);

    const long long total = (long long)NODES * REQUESTS_PER_NODE;
    const long long over = admitted - LIMIT;
    printf("naive backend: %d nodes x %d reqs, limit %lld -> admitted %lld "
           "(over-admitted %lld, +%.1f%%)\n",
           NODES, REQUESTS_PER_NODE, LIMIT, admitted.load(), over,
           100.0 * (double)over / (double)LIMIT);

    CHECK_EQ(backend_errors.load(), 0);
    // The race is REAL: the global limit must leak under concurrency...
    CHECK(admitted > LIMIT);
    // ...while the limiter still mostly limits (the leak is a window, not a
    // floodgate) — over-admission, not free-for-all.
    CHECK(admitted < total / 2);
    return test_summary("test_race_naive (documents the naive GET/SET race)");
}
