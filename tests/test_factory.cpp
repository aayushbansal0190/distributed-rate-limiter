// Config parsing + factory wiring + key extraction — the glue that turns
// flags into an object graph. Behavioral checks, not type checks: the
// factory's product is verified by how it LIMITS, the only thing callers
// can observe through the interface.
#include "../src/factory.h"
#include "../src/key_extractor.h"
#include "../src/memory_storage.h"

#include "fake_clock.h"
#include "test.h"

static bool parse(std::vector<const char*> argv, LimiterConfig& cfg,
                  std::string& err) {
    argv.insert(argv.begin(), "limiterd");
    return parse_limiter_config((int)argv.size(), (char* const*)argv.data(), cfg,
                                err);
}

static void test_config_parsing() {
    LimiterConfig cfg;
    std::string err;
    CHECK(parse({"--algorithm", "sliding_log", "--limit", "42", "--window-ms",
                 "5000", "--backend", "kv-naive", "--key", "composite", "--port",
                 "7411", "--kv-port", "6400", "--fail", "open",
                 "--fallback-nodes", "3"},
                cfg, err));
    CHECK(cfg.algorithm == Algorithm::SlidingLog);
    CHECK_EQ(cfg.limit, 42);
    CHECK_EQ(cfg.window_ms, 5000);
    CHECK(cfg.backend == Backend::KvNaive);
    CHECK(cfg.key_mode == KeyExtractor::Mode::Composite);
    CHECK_EQ(cfg.port, 7411);
    CHECK_EQ(cfg.kv_port, 6400);
    CHECK(cfg.fail_policy == FailPolicy::Open);
    CHECK_EQ(cfg.fallback_nodes, 3);

    // The token-bucket refill default resolves to --limit, in ANY flag order.
    LimiterConfig cfg2;
    CHECK(parse({"--limit", "30"}, cfg2, err));
    CHECK_EQ(cfg2.refill_per_sec, 30);
    LimiterConfig cfg3;
    CHECK(parse({"--refill-per-sec", "7", "--limit", "30"}, cfg3, err));
    CHECK_EQ(cfg3.refill_per_sec, 7);
}

static void test_config_rejections() {
    struct Case {
        std::vector<const char*> argv;
    } bad[] = {
        {{"--algorithm", "leaky_bucket"}},  // not implemented — must say so
        {{"--backend", "redis"}},
        {{"--limit", "0"}},
        {{"--limit", "ten"}},
        {{"--window-ms"}},                  // missing value
        {{"--port", "99999"}},
        {{"--frobnicate", "1"}},            // unknown flag
        {{"--fail", "maybe"}},
    };
    for (auto& c : bad) {
        LimiterConfig cfg;
        std::string err;
        CHECK(!parse(c.argv, cfg, err));
        CHECK(!err.empty());
    }
}

static void test_factory_builds_working_limiters() {
    // One probe per algorithm: configure a tiny limit and watch it enforce.
    struct Case {
        Algorithm algo;
        long long limit;
        int expect_admitted;
    } cases[] = {
        {Algorithm::FixedWindow, 3, 3},
        {Algorithm::SlidingLog, 3, 3},
        {Algorithm::SlidingCounter, 3, 3},
        {Algorithm::TokenBucket, 3, 3},
    };
    for (auto& c : cases) {
        LimiterConfig cfg;
        cfg.algorithm = c.algo;
        cfg.limit = c.limit;
        cfg.window_ms = 3600 * 1000;
        cfg.refill_per_sec = 0;  // token bucket: no refill, exact count
        InMemoryStorage st;
        FakeClock clk(0);
        auto lim = make_limiter(cfg, st, clk);
        CHECK(lim != nullptr);
        int admitted = 0;
        for (int i = 0; i < 10; i++) {
            if (lim->allow("k").allowed) admitted++;
        }
        CHECK_EQ(admitted, c.expect_admitted);
    }
}

static void test_key_extractor() {
    Request r{"alice", "10.0.0.7"};
    CHECK_EQ(KeyExtractor(KeyExtractor::Mode::PerUser).key(r), "u:alice");
    CHECK_EQ(KeyExtractor(KeyExtractor::Mode::PerIp).key(r), "ip:10.0.0.7");
    CHECK_EQ(KeyExtractor(KeyExtractor::Mode::Composite).key(r),
             "u:alice:ip:10.0.0.7");
}

int main() {
    test_config_parsing();
    test_config_rejections();
    test_factory_builds_working_limiters();
    test_key_extractor();
    return test_summary("test_factory");
}
