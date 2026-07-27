#include "config.h"

#include <cctype>
#include <climits>
#include <cstring>

// Same strict integer parse as everywhere else in the two repos.
static bool parse_ll(const std::string& s, long long& out) {
    if (s.empty()) return false;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') {
        neg = true;
        if (++i >= s.size()) return false;
    }
    long long v = 0;
    for (; i < s.size(); i++) {
        if (!isdigit((unsigned char)s[i])) return false;
        int d = s[i] - '0';
        if (v > (LLONG_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    out = neg ? -v : v;
    return true;
}

bool parse_algorithm(const std::string& s, Algorithm& out) {
    if (s == "token_bucket")    { out = Algorithm::TokenBucket;    return true; }
    if (s == "fixed_window")    { out = Algorithm::FixedWindow;    return true; }
    if (s == "sliding_log")     { out = Algorithm::SlidingLog;     return true; }
    if (s == "sliding_counter") { out = Algorithm::SlidingCounter; return true; }
    return false;
}

bool parse_backend(const std::string& s, Backend& out) {
    if (s == "memory")       { out = Backend::Memory;      return true; }
    if (s == "kv-naive")     { out = Backend::KvNaive;     return true; }
    if (s == "kv-incr")      { out = Backend::KvIncr;      return true; }
    if (s == "kv-ratelimit") { out = Backend::KvRatelimit; return true; }
    return false;
}

const char* algorithm_name(Algorithm a) {
    switch (a) {
        case Algorithm::TokenBucket:    return "token_bucket";
        case Algorithm::FixedWindow:    return "fixed_window";
        case Algorithm::SlidingLog:     return "sliding_log";
        case Algorithm::SlidingCounter: return "sliding_counter";
    }
    return "?";
}

const char* backend_name(Backend b) {
    switch (b) {
        case Backend::Memory:      return "memory";
        case Backend::KvNaive:     return "kv-naive";
        case Backend::KvIncr:      return "kv-incr";
        case Backend::KvRatelimit: return "kv-ratelimit";
    }
    return "?";
}

bool parse_limiter_config(int argc, char* const* argv, LimiterConfig& cfg,
                          std::string& err) {
    for (int i = 1; i < argc; i++) {
        std::string flag = argv[i];

        // Every flag takes a value; fetch it or die with a precise message.
        auto value = [&](std::string& out) -> bool {
            if (i + 1 >= argc) {
                err = "missing value for " + flag;
                return false;
            }
            out = argv[++i];
            return true;
        };
        std::string v;

        if (flag == "--algorithm") {
            if (!value(v)) return false;
            if (!parse_algorithm(v, cfg.algorithm)) {
                err = "unknown algorithm '" + v +
                      "' (token_bucket|fixed_window|sliding_log|sliding_counter)";
                return false;
            }
        } else if (flag == "--backend") {
            if (!value(v)) return false;
            if (!parse_backend(v, cfg.backend)) {
                err = "unknown backend '" + v +
                      "' (memory|kv-naive|kv-incr|kv-ratelimit)";
                return false;
            }
        } else if (flag == "--key") {
            if (!value(v)) return false;
            if (v == "user")           cfg.key_mode = KeyExtractor::Mode::PerUser;
            else if (v == "ip")        cfg.key_mode = KeyExtractor::Mode::PerIp;
            else if (v == "composite") cfg.key_mode = KeyExtractor::Mode::Composite;
            else { err = "unknown key mode '" + v + "' (user|ip|composite)"; return false; }
        } else if (flag == "--fail") {
            if (!value(v)) return false;
            if (v == "open")        cfg.fail_policy = FailPolicy::Open;
            else if (v == "closed") cfg.fail_policy = FailPolicy::Closed;
            else { err = "unknown fail policy '" + v + "' (open|closed)"; return false; }
        } else if (flag == "--kv-host") {
            if (!value(cfg.kv_host)) return false;
        } else if (flag == "--limit" || flag == "--window-ms" ||
                   flag == "--refill-per-sec" || flag == "--port" ||
                   flag == "--kv-port" || flag == "--kv-timeout-ms" ||
                   flag == "--fallback-nodes") {
            if (!value(v)) return false;
            long long n;
            if (!parse_ll(v, n)) {
                err = "bad number '" + v + "' for " + flag;
                return false;
            }
            if (flag == "--limit") {
                if (n < 1) { err = "--limit must be >= 1"; return false; }
                cfg.limit = n;
            } else if (flag == "--window-ms") {
                if (n < 1) { err = "--window-ms must be >= 1"; return false; }
                cfg.window_ms = n;
            } else if (flag == "--refill-per-sec") {
                if (n < 0) { err = "--refill-per-sec must be >= 0"; return false; }
                cfg.refill_per_sec = n;
            } else if (flag == "--port") {
                if (n < 1 || n > 65535) { err = "--port out of range"; return false; }
                cfg.port = (int)n;
            } else if (flag == "--kv-port") {
                if (n < 1 || n > 65535) { err = "--kv-port out of range"; return false; }
                cfg.kv_port = (int)n;
            } else if (flag == "--kv-timeout-ms") {
                if (n < 1) { err = "--kv-timeout-ms must be >= 1"; return false; }
                cfg.kv_timeout_ms = (int)n;
            } else {  // --fallback-nodes
                if (n < 0) { err = "--fallback-nodes must be >= 0"; return false; }
                cfg.fallback_nodes = (int)n;
            }
        } else {
            err = "unknown flag " + flag;
            return false;
        }
    }
    // Resolve the token-bucket default AFTER all flags are read: it depends
    // on --limit, which may appear in any order.
    if (cfg.refill_per_sec < 0) cfg.refill_per_sec = cfg.limit;
    return true;
}
