#pragma once

#include <string>

#include "key_extractor.h"

// Everything a limiter node is, in one struct — the factory turns this into
// an object graph. Parsed from command-line flags, hand-rolled like
// kvstore's config (same reasoning: a dozen flags don't justify getopt's
// global state, and this stays trivially unit-testable).

enum class Algorithm { TokenBucket, FixedWindow, SlidingLog, SlidingCounter };

// Where limiter state lives — the axis this project exists to explore.
enum class Backend {
    Memory,       // per-node hash map + mutex (Phase 1: exact, but per-node)
    KvNaive,      // kvstore via GET/compute/SET (Phase 2: races, on purpose)
    KvIncr,       // kvstore INCRBY + TTL (Phase 3: atomic, Redis-parity)
    KvRatelimit,  // kvstore RATELIMIT command (Phase 3: atomic, one round trip)
};

// What to do when the backend is unreachable (Phase 5).
enum class FailPolicy { Open, Closed };

struct LimiterConfig {
    Algorithm algorithm = Algorithm::TokenBucket;
    long long limit = 100;          // capacity (token bucket) / per-window cap (others)
    long long window_ms = 1000;
    long long refill_per_sec = -1;  // token bucket only; -1 = default to `limit`
                                    // per second (bucket refills in ~1s)
    KeyExtractor::Mode key_mode = KeyExtractor::Mode::PerUser;
    Backend backend = Backend::Memory;

    int port = 7400;                // limiterd's own listen port
    std::string kv_host = "127.0.0.1";
    int kv_port = 6379;
    int kv_timeout_ms = 250;        // bounds connect and every round trip

    FailPolicy fail_policy = FailPolicy::Closed;
    int fallback_nodes = 0;         // >0: on outage, degrade to a LOCAL limiter
                                    // at limit/fallback_nodes instead of a
                                    // blanket allow/deny (Phase 5)
};

// False + err on unknown flag, missing value, or nonsense value — a typo
// kills the server at startup, not at first request.
bool parse_limiter_config(int argc, char* const* argv, LimiterConfig& cfg,
                          std::string& err);

// String <-> enum helpers, shared by the flag parser and the demo/loadgen
// output paths.
bool parse_algorithm(const std::string& s, Algorithm& out);
bool parse_backend(const std::string& s, Backend& out);
const char* algorithm_name(Algorithm a);
const char* backend_name(Backend b);
