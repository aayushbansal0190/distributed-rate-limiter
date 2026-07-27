// Phase 5: what a limiter node does when kvstore is slow, dead, or back.
//   - fail-open vs fail-closed as config, not code
//   - local fallback at limit/N instead of a blanket answer
//   - circuit breaker: a dead backend stops taxing every request
//   - KvClient timeouts: a silent-but-connected server can't stall a call
//   - reconnection: a kvstore restart heals without operator action
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "../src/failover.h"
#include "../src/fixed_window.h"
#include "../src/kv_backend.h"
#include "../src/kv_client.h"
#include "../src/memory_storage.h"

#include "fake_clock.h"
#include "kv_test_util.h"
#include "test.h"

static const int DEAD_PORT = 7599;      // nothing ever listens here
static const int SILENT_PORT = 7598;    // accepts, then says nothing
static const int RESTART_PORT = 7504;   // kvstore appears here mid-test

static LimiterConfig kv_cfg(int port) {
    LimiterConfig cfg;
    cfg.backend = Backend::KvRatelimit;
    cfg.limit = 10;
    cfg.window_ms = 3600 * 1000;
    cfg.kv_port = port;
    cfg.kv_timeout_ms = 200;
    return cfg;
}

static void test_fail_closed_and_open() {
    FakeClock clk(0);
    {
        auto backend = std::make_unique<KvBackendLimiter>(kv_cfg(DEAD_PORT), clk);
        FailoverLimiter lim(std::move(backend), FailPolicy::Closed, clk);
        Decision d = lim.allow("k");
        CHECK(!d.allowed);       // protection over availability
        CHECK(!d.backend_ok);    // and the decision is marked as policy
        CHECK(d.retry_after_ms > 0);
    }
    {
        auto backend = std::make_unique<KvBackendLimiter>(kv_cfg(DEAD_PORT), clk);
        FailoverLimiter lim(std::move(backend), FailPolicy::Open, clk);
        Decision d = lim.allow("k");
        CHECK(d.allowed);        // availability over protection
        CHECK(!d.backend_ok);
    }
}

static void test_local_fallback_limits() {
    // Backend dead, fallback configured at limit/N (10/2 = 5): the node
    // keeps LIMITING — approximately, locally — instead of answering
    // everything the same way.
    FakeClock clk(0);
    InMemoryStorage local;
    auto backend = std::make_unique<KvBackendLimiter>(kv_cfg(DEAD_PORT), clk);
    auto fallback = std::make_unique<FixedWindowLimiter>(local, clk, 5, 3600 * 1000);
    FailoverLimiter lim(std::move(backend), FailPolicy::Closed, clk,
                        std::move(fallback));

    int admitted = 0;
    for (int i = 0; i < 20; i++) {
        Decision d = lim.allow("k");
        CHECK(!d.backend_ok);  // every one of these was degraded mode
        if (d.allowed) admitted++;
    }
    CHECK_EQ(admitted, 5);  // exactly limit/N, enforced by the local window
}

// Counting stub: lets the breaker test observe exactly when the inner
// backend is consulted, and flip it between dead and healthy.
struct StubBackend : IRateLimiter {
    int calls = 0;
    bool healthy = false;
    Decision allow(const std::string&) override {
        calls++;
        Decision d;
        d.allowed = healthy;
        d.backend_ok = healthy;
        return d;
    }
};

static void test_circuit_breaker() {
    FakeClock clk(1000);
    auto stub_owner = std::make_unique<StubBackend>();
    StubBackend* stub = stub_owner.get();
    FailoverLimiter lim(std::move(stub_owner), FailPolicy::Closed, clk,
                        /*fallback=*/nullptr, /*threshold=*/3,
                        /*cooldown_ms=*/1000);

    // Three consecutive failures trip the breaker...
    for (int i = 0; i < 3; i++) CHECK(!lim.allow("k").allowed);
    CHECK_EQ(stub->calls, 3);

    // ...after which the backend is NOT consulted (no timeout tax).
    for (int i = 0; i < 5; i++) CHECK(!lim.allow("k").allowed);
    CHECK_EQ(stub->calls, 3);

    // Cooldown elapses: exactly one trial request goes through; it fails,
    // so the breaker re-opens for another cooldown.
    clk.advance(1001);
    lim.allow("k");
    CHECK_EQ(stub->calls, 4);
    lim.allow("k");
    CHECK_EQ(stub->calls, 4);

    // Backend recovers: next trial succeeds and the breaker CLOSES — every
    // call reaches the backend again.
    stub->healthy = true;
    clk.advance(1001);
    Decision d = lim.allow("k");
    CHECK(d.allowed);
    CHECK(d.backend_ok);
    CHECK_EQ(stub->calls, 5);
    lim.allow("k");
    lim.allow("k");
    CHECK_EQ(stub->calls, 7);
}

static void test_timeout_bounds_silent_server() {
    // A server that ACCEPTS but never replies is the nasty case: connect
    // succeeds, so only SO_RCVTIMEO stands between us and a forever-blocked
    // recv. The call must fail in roughly kv_timeout_ms, not hang.
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen_fd >= 0);
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)SILENT_PORT);
    CHECK(bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) == 0);
    CHECK(listen(listen_fd, 8) == 0);
    std::atomic<bool> stop{false};
    std::thread blackhole([&] {  // accept and hold connections, saying nothing
        while (!stop) {
            int fd = accept(listen_fd, nullptr, nullptr);
            if (fd < 0) break;
        }
    });

    KvClient c;
    CHECK(c.connect_to("127.0.0.1", SILENT_PORT, 200));
    auto t0 = std::chrono::steady_clock::now();
    KvReply r;
    CHECK(!c.command({"PING"}, r));  // must time out, not hang
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0)
                  .count();
    CHECK(ms >= 150 && ms < 2000);  // ~the configured 200ms, with slack
    CHECK(!c.connected());          // timed-out connection was closed

    stop = true;
    shutdown(listen_fd, SHUT_RDWR);
    close(listen_fd);
    blackhole.join();
}

static void test_reconnects_after_restart() {
    // kvstore is DOWN, comes up later: KvBackendLimiter must fail cleanly
    // first, then heal on its own — no operator, no process restart.
    FakeClock clk(0);
    KvBackendLimiter lim(kv_cfg(RESTART_PORT), clk);
    CHECK(!lim.allow("k").backend_ok);  // nothing listening yet

    pid_t server = start_kvstore(RESTART_PORT);
    if (!wait_kvstore_ready(RESTART_PORT)) {
        fprintf(stderr, "kvstore did not come up on port %d\n", RESTART_PORT);
        stop_process(server);
        g_checks_failed++;
        return;
    }
    Decision d = lim.allow("k");
    CHECK(d.backend_ok);  // reconnected and computed a real decision
    CHECK(d.allowed);
    stop_process(server);

    // And back down again: the same object degrades cleanly once more.
    CHECK(!lim.allow("k").backend_ok);
}

int main() {
    test_fail_closed_and_open();
    test_local_fallback_limits();
    test_circuit_breaker();
    test_timeout_bounds_silent_server();
    test_reconnects_after_restart();
    return test_summary("test_failure");
}
