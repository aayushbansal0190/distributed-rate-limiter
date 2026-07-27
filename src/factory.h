#pragma once

#include <memory>

#include "clock.h"
#include "config.h"
#include "limiter.h"
#include "storage.h"

// Config -> limiter, the one place that knows every concrete algorithm.
// Adding a fifth algorithm touches one new class and one line here — the
// service loop, storage, and every existing algorithm stay closed
// (Open/Closed is not the slogan, it's the diff).
//
// This factory builds STORAGE-BACKED limiters (Phase 1's four algorithms
// against whatever IStorage the caller injects — memory or kvstore-naive).
// The Phase 3 atomic backends bypass IStorage by design (their atomicity
// lives server-side), so they are constructed directly from a KvClient; see
// kv_limiters.h.
std::unique_ptr<IRateLimiter> make_limiter(const LimiterConfig& cfg,
                                           IStorage& storage, Clock& clock);
