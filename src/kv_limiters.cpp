#include "kv_limiters.h"

Decision KvIncrFixedWindowLimiter::allow(const std::string& key) {
    long long now = clock_.now_ms();
    long long window_id = now / window_ms_;
    // The window id lives in the KEY: every node's INCRBY for this window
    // hits the same counter, and a new window is a new key — nothing ever
    // writes a stale total over a fresh one.
    std::string wkey = "rl:" + key + ":" + std::to_string(window_id);

    // INCRBY + EXPIRE pipelined into one round trip. The EXPIRE is sent
    // unconditionally (it costs nothing extra in the same batch) but only
    // matters once: it garbage-collects the window's key well after the
    // window can no longer admit anything. Correctness never depends on it —
    // the window id in the key is what ends the window.
    long long ttl_s = (2 * window_ms_ + 999) / 1000;
    if (ttl_s < 1) ttl_s = 1;
    std::vector<KvReply> replies;
    if (!client_.pipeline({{"INCRBY", wkey, "1"},
                           {"EXPIRE", wkey, std::to_string(ttl_s)}},
                          replies) ||
        replies[0].type != KvReply::Type::Integer) {
        return Decision{false, 0, 0, /*backend_ok=*/false};
    }

    long long count = replies[0].integer;  // OUR admission number, atomically
    Decision d;
    if (count <= limit_) {
        d.allowed = true;
        d.remaining = limit_ - count;
    } else {
        d.allowed = false;
        d.remaining = 0;
        d.retry_after_ms = (window_id + 1) * window_ms_ - now;  // window edge
    }
    return d;
}

Decision KvRatelimitLimiter::allow(const std::string& key) {
    // The whole decision is one server-side command; the client just
    // transcribes the [allowed, remaining, retry_after_ms] array.
    KvReply r;
    if (!client_.command({"RATELIMIT", "rl:" + key, std::to_string(limit_),
                          std::to_string(window_ms_)},
                         r) ||
        r.type != KvReply::Type::Array || r.elements.size() != 3) {
        return Decision{false, 0, 0, /*backend_ok=*/false};
    }
    Decision d;
    d.allowed = r.elements[0].integer == 1;
    d.remaining = r.elements[1].integer;
    d.retry_after_ms = r.elements[2].integer;
    return d;
}
