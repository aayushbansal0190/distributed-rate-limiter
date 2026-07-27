#pragma once

#include <memory>

#include "clock.h"
#include "config.h"
#include "kv_client.h"
#include "kvstore_storage.h"
#include "limiter.h"

// Owns the whole kvstore-backed object graph for one connection-worth of
// limiting: the KvClient, the storage adapter (naive backend only), and the
// concrete limiter. Exists for one reason — RECONNECTION: KvClient closes
// its socket on any transport failure (the only safe recovery), so someone
// must notice "not connected" and re-dial before the next decision. Doing
// it here, lazily on the request path, means a kvstore restart heals
// automatically and a dead kvstore costs one bounded connect attempt per
// call — which the FailoverLimiter's breaker then suppresses.
class KvBackendLimiter : public IRateLimiter {
public:
    KvBackendLimiter(const LimiterConfig& cfg, Clock& clock)
        : cfg_(cfg), clock_(clock) {}

    Decision allow(const std::string& key) override;

private:
    bool ensure_connected();

    LimiterConfig cfg_;
    Clock& clock_;
    KvClient kv_;
    std::unique_ptr<KvstoreStorage> storage_;  // KvNaive only
    std::unique_ptr<IRateLimiter> inner_;
};
