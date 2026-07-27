#include "kv_backend.h"

#include "factory.h"
#include "kv_limiters.h"

bool KvBackendLimiter::ensure_connected() {
    if (kv_.connected()) return true;
    if (!kv_.connect_to(cfg_.kv_host, cfg_.kv_port, cfg_.kv_timeout_ms)) {
        return false;
    }
    // (Re)build the limiter against the fresh connection. Limiter state
    // lives in kvstore, not in these objects, so rebuilding loses nothing.
    switch (cfg_.backend) {
        case Backend::KvNaive:
            // Any of the four algorithms, computing client-side over
            // GET/SET state — the racy path, kept selectable on purpose.
            storage_ = std::make_unique<KvstoreStorage>(kv_);
            inner_ = make_limiter(cfg_, *storage_, clock_);
            break;
        case Backend::KvIncr:
            // Fixed-window semantics regardless of --algorithm: the atomic
            // primitive (INCRBY on a window-stamped key) IS the algorithm.
            inner_ = std::make_unique<KvIncrFixedWindowLimiter>(
                kv_, clock_, cfg_.limit, cfg_.window_ms);
            break;
        case Backend::KvRatelimit:
            inner_ = std::make_unique<KvRatelimitLimiter>(kv_, cfg_.limit,
                                                          cfg_.window_ms);
            break;
        case Backend::Memory:
            break;  // never routed here; limiterd builds memory directly
    }
    return inner_ != nullptr;
}

Decision KvBackendLimiter::allow(const std::string& key) {
    if (!ensure_connected()) {
        return Decision{false, 0, 0, /*backend_ok=*/false};
    }
    return inner_->allow(key);
}
